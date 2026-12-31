/* SPDX-License-Identifier: MIT */
/* The checks and measurements: readers, carriers, single blocks, keys. */
#include "reading_int.h"

#include <string.h>

#include "cardmode.h"
#include "freq_hw.h"
#include "keyfind.h"
#include "lf_fdxb.h"
#include "lf_hid.h"
#include "nsc.h"
#include "ntag.h"
#include "plat.h"
#include "t5577.h"
#include "write.h"

#define MEASURE_MS    1000u
#define HTS_OFF_MS    21u   /* 20 whole ms: a K8678 restarts, 5 ms did not do */
#define HTS_LIMIT_MS  500u  /* a session with one page takes under 0.4 s */
#define HTS_PAGE_MS   50u   /* more for each of several, asked twice */
#define LEVELS        10u   /* at PC1, 1 ms apart */
#define NSC_LIMIT_MS  2000u /* all of `nsc raw`, past its time without field */
#define NSC_RAW_MS    300u

enum { MEASURE_EM, MEASURE_HID, MEASURE_FDXB };

static union {
    lf_em_t em;
    read_tag_t tag;
} measured;
static uint32_t levels, em_lead; /* of "lf em4305": start gap, us */
static bool em_raw;
static read_chip_t chips[FM_READERS];
static read_lf_t lf;
static read_nsc_t nsc;
static uint32_t nsc_off_ms;
static one_card_t nsc_one;

static void check_done(void)
{
    rd_all_off();
    rd.step = S_IDLE;
}

/* what "lf hid" and "lf fdxb" count of one edge */
static void measure_tag_edge(uint16_t e)
{
    read_tag_t *m = &measured.tag;
    uint32_t us = e & ~LF_HIGH, least, border, most;

    if (rd.measure == MEASURE_FDXB) {
        m->found |= fdxb_edge(&rd_lfm.fdx, us, &m->data, &m->app);
        least = FDXB_LEAST_US, border = FDXB_BORDER_US, most = FDXB_MOST_US;
    } else {
        m->found |= hid_edge(&rd_lfm.at.hid, e, &m->data);
        if (!e)
            rd.rising_seen = false;
        rd.since_rising += us;
        if (!(e & LF_HIGH))
            return;
        us = rd.rising_seen ? rd.since_rising : 0; /* rising to rising */
        rd.rising_seen = true;
        rd.since_rising = 0;
        least = HID_LEAST_US, border = HID_BORDER_US, most = HID_MOST_US;
    }
    if (us >= least && us <= most) {
        m->n[us >= border]++;
        m->sum[us >= border] += us;
    }
}

/* one second of edges; for EM4100 the antenna level at the start */
static void measure_em_step(uint32_t now)
{
    lf_drain_t d;
    uint16_t e;

    if (rd.step == E_OFF) {
        if (now - rd.lf_off_at >= LF_GAP_MS) {
            if (rd.measure == MEASURE_EM) {
                freq_hw_adc(true);
                rd_em_adc = true;
                rd_carrier_on(measured.em.khz);
            } else if (rd.measure == MEASURE_HID) {
                rd_carrier_on(measured.tag.low ? 125 | LF_PB3_LOW : 125);
            } else {
                rd_carrier_on(LF_FDXB_KHZ);
            }
            rd.t = now;
            rd.step = E_SETTLE;
        }
    } else if (rd.step == E_SETTLE) {
        lf_drain_all();
        if (now - rd.t >= LF_SETTLE_MS) {
            levels = 0;
            rd.t = rd.retry_at = now;
            rd.step = E_COUNT;
        }
    } else {
        lf_drain_begin(&d);
        while (lf_next_edge(&d, &e)) {
            if (rd.measure == MEASURE_EM)
                lf_em_edge(&measured.em, &rd_lfm.at.em, e);
            else
                measure_tag_edge(e);
        }
        if (rd.measure == MEASURE_EM && levels < LEVELS && now != rd.retry_at) {
            rd.retry_at = now;
            measured.em.level += freq_hw_level();
            levels++;
        }
        if (now - rd.t >= MEASURE_MS) {
            if (rd.measure == MEASURE_EM) {
                measured.em.level /= levels ? levels : 1;
            } else {
                bool hid = rd.measure == MEASURE_HID;
                measured.tag.frames = hid ? rd_lfm.at.hid.frames : rd_lfm.fdx.frames;
                measured.tag.bad = hid ? rd_lfm.at.hid.bad : rd_lfm.fdx.bad;
            }
            check_done();
        }
    }
}

/* reader 1: selection, RATS where the SAK offers it, then the signal. Nothing is written. */
static void measure_nsc_step(uint32_t now)
{
    if (now - rd.t >= nsc_off_ms + NSC_LIMIT_MS) {
        rd.ok = false;
        check_done();
        return;
    }
    switch (rd.step) {
    case NSC_OFF:
        if (now - rd.t >= nsc_off_ms) {
            nsc_listen_begin(now, NSC_RAW_MS);
            rd.step = NSC_HEAR;
        }
        break;
    case NSC_HEAR: { /* the signal first, before anything is said to the card */
        nsc_result_t r = nsc_listen_step(now, nsc.nsc_id);
        if (r != NSC_BUSY) {
            nsc.heard = r == NSC_CARD;
            if (nsc.listen) {
                nsc.chip = r != NSC_NO_CHIP;
                check_done();
                break;
            }
            one_begin(&nsc_one, 0);
            rd.step = NSC_LOOK;
        }
        break;
    }
    default: { /* NSC_LOOK */
        one_t r = one_step(&nsc_one, now);
        if (r == ONE_BUSY)
            break;
        if (r != ONE_NO_CHIP) {
            nsc.chip = true;
            nsc.iso = r != ONE_NONE && nsc_one.id.uid_len;
            nsc.id = nsc_one.id;
            nsc.no_halt = nsc_one.no_halt;
            nsc.several = r == ONE_SEVERAL;
            nsc.why = nsc_one.why;
            nsc.other = nsc_one.other;
            nsc.looks = nsc_one.looks;
            nsc.none = nsc_one.none;
            nsc.collisions = nsc_one.collisions;
            nsc.asked = nsc.iso && !nsc.several && (nsc.id.sak & 0x20);
            nsc.rats = nsc_one.rats;
        }
        check_done();
    }
    }
}

void rd_check_step(uint32_t now)
{
    if (rd.step == F_RUN) {
        rd_felica_check_step(now);
        return;
    }
    if (rd.step >= NSC_OFF) {
        measure_nsc_step(now);
        return;
    }
    if (rd.step >= E_OFF) {
        measure_em_step(now);
        return;
    }
    switch (rd.step) {
    case T_LOW:
        if (now - rd.t >= FM_RESET_MS) {
            fm_power(rd.reader, true);
            rd.t = now;
            rd.step = T_BOOT;
        }
        break;
    case T_BOOT: {
        if (now - rd.t < FM_BOOT_MS)
            break;
        read_chip_t *c = &chips[rd.reader];
        for (uint32_t i = 0; i < sizeof c->version; i++)
            c->version[i] = fm_version(rd.reader);
        c->fifo = fm_fifo_test(rd.reader);
        if (!c->fifo && now - rd.t < FM_BOOT_LIMIT_MS)
            break;
        if (c->fifo && rd.reader == CM_READER)
            c->card_mode = cm_probe() ? CM_YES : CM_NO;
        fm_power(rd.reader, false);
        if (++rd.reader >= FM_READERS) {
            check_done();
        } else {
            rd.t = now;
            rd.step = T_LOW;
        }
        break;
    }
    case B_OFF:
        if (now - rd.lf_off_at >= LF_GAP_MS) {
            rd_carrier_on(125);
            rd.t = now;
            rd.step = B_SETTLE;
        }
        break;
    case B_SETTLE:
        lf_drain_all();
        if (now - rd.t >= LF_SETTLE_MS)
            rd.step = B_ASK;
        break;
    case B_ASK:
        t55_rx_id(&rd_t55);
        memset(&rd_one, 0, sizeof rd_one);
        if (!plat_lf_read(1, 1)) {
            check_done();
            break;
        }
        rd.t = now;
        rd.step = B_ANSWER;
        break;
    case B_ANSWER: {
        /* the production word is found by itself; another block needs its place: page 1 block 1 first */
        uint32_t word;
        bool rd_got = rd_answered(&word), ask_for = rd_ask.page == 1 && rd_ask.block == 1;
        if (rd_got) {
            if (!rd_ask.word) {
                rd_ask.ref = rd_t55.ref;
                if (!ask_for) {
                    rd_ask.word = 1;
                    t55_rx_block(&rd_t55, &rd_ask.ref);
                    if (plat_lf_read(rd_ask.page, rd_ask.block)) {
                        rd_one.edge_us = 0;
                        if (rd_ask.raw)
                            memset(&rd_lfm.hts.heard[0], 0, sizeof rd_lfm.hts.heard[0]);
                        rd.t = now;
                        break;
                    }
                    check_done();
                    break;
                }
            }
            rd_one.answered = true;
            rd_one.word = word;
            rd_one.periods = rd_ask.ref.half / 4u;
            rd_one.inverted = rd_ask.ref.inverted;
            rd_one.terminator = rd_ask.ref.terminator;
            rd_one.bit_us = rd_ask.ref.at;
            check_done();
        } else if (rd_window_over(now)) {
            if (!rd_ask.word && rd_t55.has_said) { /* words that repeat, but no production data */
                rd_one.heard = true;
                rd_one.word = rd_t55.said;
                rd_one.periods = rd_t55.said_half / 4u;
                rd_one.inverted = rd_t55.said_inverted;
                rd_one.terminator = rd_t55.said_terminator;
            }
            check_done();
        }
        break;
    }
    case Q_OFF:
        if (now - rd.lf_off_at >= LF_GAP_MS) {
            rd_carrier_on(125);
            rd.t = now;
            rd.step = Q_SETTLE;
        }
        break;
    case Q_SETTLE:
        lf_drain_all();
        if (now - rd.t >= LF_SETTLE_MS) {
            em4305_begin(&rd_lfm.em4305.job, 0xFFFFu & ~(1u << 2), true, 0, em_lead);
            rd_lfm.em4305.job.raw = em_raw ? rd_lfm.em4305.raw : NULL;
            rd.step = Q_ASK;
        }
        break;
    case Q_ASK:
        if (em4305_step(&rd_lfm.em4305.job, now))
            check_done();
        break;
    case K_RUN:
        if (!keys_job_step(now))
            check_done();
        break;
    case H_OFF:
        if (now - rd.lf_off_at >= HTS_OFF_MS) {
            for (uint32_t r = 0; r < FM_READERS; r++)
                fm_power(r, false);
            plat_lf_hts(&rd_lfm.hts); /* carrier on and all the rest by interrupt */
            rd.lf_on = true;
            rd.t = now;
            rd.step = H_WAIT;
        }
        break;
    case H_WAIT:
        if (!plat_lf_hts_busy()) {
            check_done();
        } else if (now - rd.t >= HTS_LIMIT_MS + (rd_lfm.hts.opt.last >= 0 ? HTS_PAGE_MS * (uint32_t)(rd_lfm.hts.opt.last - rd_lfm.hts.opt.page + 1) : 0)) {
            rd.ok = false;
            check_done();
        }
        break;
    case M_OFF:
        if (now - rd.lf_off_at >= LF_GAP_MS) {
            rd_carrier_on(125);
            rd.t = now;
            rd.step = M_SETTLE;
        }
        break;
    case M_SETTLE:
        lf_drain_all();
        if (now - rd.t >= LF_SETTLE_MS) {
            rd.t = now;
            rd.rising_seen = false;
            rd.step = M_COUNT;
        }
        break;
    default: {
        lf_drain_t d;
        uint16_t e;
        lf_drain_begin(&d);
        while (lf_next_edge(&d, &e)) {
            if (!e) {
                lf.lost++;
                rd.rising_seen = false;
                continue;
            }
            lf.edges++;
            rd.since_rising += e & ~LF_HIGH;
            if (!(e & LF_HIGH))
                continue;
            if (rd.rising_seen) {
                uint32_t b = rd.since_rising / LF_BIN_US;
                if (b >= LF_BINS)
                    lf.longer++;
                else if (lf.bin[b] < 0xFFFF)
                    lf.bin[b]++;
            }
            rd.rising_seen = true;
            rd.since_rising = 0;
        }
        if (now - rd.t >= MEASURE_MS)
            check_done();
    }
    }
}

/* a measurement cuts into nothing */
static bool taken(void)
{
    return reading_active() || write_busy() || plat_lf_held();
}

bool reading_em4305(uint32_t now, uint32_t lead, bool raw)
{
    if (taken())
        return false;
    reading_stop();
    em_lead = lead;
    em_raw = raw;
    rd.ok = true;
    rd.t = now;
    rd.step = Q_OFF;
    return true;
}

const em4305_job_t *reading_em4305_job(void)
{
    return rd.ok ? &rd_lfm.em4305.job : NULL;
}

void reading_lend_lf(void)
{
    rd.ok = false;
}

bool reading_check_readers(uint32_t now)
{
    if (taken())
        return false;
    reading_stop();
    memset(chips, 0, sizeof chips);
    rd.ok = true;
    rd.reader = 0;
    rd.t = now;
    rd.step = T_LOW;
    return true;
}

bool reading_measure_lf(uint32_t now)
{
    if (taken())
        return false;
    reading_stop();
    memset(&lf, 0, sizeof lf);
    rd.ok = true;
    rd.since_rising = 0;
    rd.t = now;
    rd.step = M_OFF;
    return true;
}

bool reading_measure_em(uint32_t now, uint32_t khz)
{
    uint32_t i = 0;

    while (i < LF_CARRIERS && lf_carriers[i] != khz)
        i++;
    if (i == LF_CARRIERS || taken())
        return false;
    reading_stop();
    lf_em_begin(&measured.em, &rd_lfm.at.em, khz);
    rd.measure = MEASURE_EM;
    rd.ok = true;
    rd.t = now;
    rd.step = E_OFF;
    return true;
}

static bool measure_tag(uint32_t now, uint8_t what, bool pb3_low)
{
    if (taken())
        return false;
    reading_stop();
    memset(&measured, 0, sizeof measured);
    measured.tag.fdxb = what == MEASURE_FDXB;
    measured.tag.low = pb3_low;
    if (what == MEASURE_FDXB)
        fdxb_init(&rd_lfm.fdx);
    else
        hid_init(&rd_lfm.at.hid);
    rd.measure = what;
    rd.rising_seen = false;
    rd.since_rising = 0;
    rd.ok = true;
    rd.t = now;
    rd.step = E_OFF;
    return true;
}

bool reading_measure_hid(uint32_t now, bool pb3_low)
{
    return measure_tag(now, MEASURE_HID, pb3_low);
}

bool reading_measure_fdxb(uint32_t now)
{
    return measure_tag(now, MEASURE_FDXB, false);
}

const read_tag_t *reading_tag(void)
{
    return rd.ok ? &measured.tag : NULL;
}

const lf_em_t *reading_em(void)
{
    return rd.ok ? &measured.em : NULL;
}

bool reading_measure_nsc(uint32_t now, uint32_t off_ms, bool listen)
{
    if (taken())
        return false;
    reading_stop();
    memset(&nsc, 0, sizeof nsc);
    nsc.listen = listen;
    nsc_off_ms = off_ms;
    rd.ok = true;
    rd.t = now;
    rd.step = NSC_OFF;
    return true;
}

const read_nsc_t *reading_nsc(void)
{
    return rd.ok ? &nsc : NULL;
}

bool reading_checking(void)
{
    return rd.step >= T_LOW;
}

const read_chip_t *reading_chips(void)
{
    return rd.ok ? chips : NULL;
}

bool reading_lf_block(uint32_t now, uint32_t page, uint32_t block, bool raw)
{
    t55_frame_t frame;

    if (taken() || !t55_read_frame(page, block, &frame))
        return false;
    reading_stop();
    memset(&rd_one, 0, sizeof rd_one);
    rd_ask.page = (uint8_t)page;
    rd_ask.block = (uint8_t)block;
    rd_ask.word = 0;
    rd_ask.raw = raw;
    if (raw)
        memset(&rd_lfm.hts.heard[0], 0, sizeof rd_lfm.hts.heard[0]);
    rd.ok = true;
    rd.t = now;
    rd.step = B_OFF;
    return true;
}

const read_block_t *reading_block(void)
{
    return rd.ok ? &rd_one : NULL;
}

const hts_heard_t *reading_block_raw(void)
{
    return rd.ok && rd_ask.raw ? &rd_lfm.hts.heard[0] : NULL;
}

bool reading_hts(uint32_t now, const hts_opt_t *opt)
{
    if (taken())
        return false;
    reading_stop();
    hts_begin(&rd_lfm.hts, opt);
    rd.ok = true;
    rd.t = now;
    rd.step = H_OFF;
    return true;
}

const hts_run_t *reading_hts_run(void)
{
    return rd.ok ? &rd_lfm.hts : NULL;
}

const read_lf_t *reading_lf(void)
{
    return rd.ok ? &lf : NULL;
}

bool reading_keys(uint32_t now)
{
    if (taken())
        return false;
    reading_stop();
    rd.ok = true;
    rd.t = now;
    rd.step = K_RUN;
    return true;
}

bool reading_keys_on(void)
{
    return rd.step == K_RUN;
}
