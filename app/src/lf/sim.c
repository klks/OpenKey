/* SPDX-License-Identifier: MIT */
#include "sim.h"

#include <stddef.h>
#include <string.h>

#include "app.h"
#include "capture.h"
#include "capture_save.h"
#include "card_fel.h"
#include "card_mfc.h"
#include "card_nt.h"
#include "cardmode.h"
#include "cards.h"
#include "fm17580.h"
#include "lf_em.h"
#include "lf_id.h"
#include "memcard.h"
#include "nsc.h"
#include "ntag.h"
#include "pcraw.h"
#include "plat.h"
#include "reading.h"
#include "sim_lf.h"
#include "sim_save.h"
#include "text.h"

static struct {
    sim_state_t state;
    bool inverted;
    uint32_t chosen, chosen_for; /* carrier, 0: the card's; of which card */
    uint32_t card, edits;        /* what is being sent */
    uint32_t started, ms, frames, late;
    uint32_t round_at;
    uint16_t round_ms; /* longest main-loop round while sending */
    uint32_t taken, changed; /* cm_settle() last time; blocks or pages a reader has changed */
} s;

static sim_wave_t wave;

#define HF_READER CM_READER /* on the back, as for reading */

/* the reader chip before 13.56 MHz starts */
enum { HF_READY, HF_IN_RESET, HF_BOOTING };

static struct {
    uint8_t frame[NSC_FRAME], d[NSC_WAVE_MOST];
    uint32_t n;   /* distances of PC9 */
    uint8_t boot; /* HF_*; s.started is when it was entered */
    bool on;      /* a 13.56 MHz run: the reader goes off at the end */
    bool iso;     /* of ISO 14443-A */
    bool fel;     /* of FeliCa; neither: NSC */
    bool card;    /* sending by card mode */
    bool capture; /* the card side records the reader's logins (docs/KEYS.md) */
    iso_id_t id;  /* the card shown to the reader */
} hf;

static void nsc_again(void)
{
    fm_send_nsc(HF_READER, hf.frame);
}

static bool iso_a(const card_t *c)
{
    return c->kind == CARD_CLASSIC || c->kind == CARD_OTHER || c->kind == CARD_UNTYPED || c->kind == CARD_ULTRALIGHT;
}

bool sim_iso_a(void)
{
    return iso_a(memcard());
}

bool sim_felica(void)
{
    return memcard()->kind == CARD_FELICA;
}

bool sim_blocks(void)
{
    return sim_felica() && fel_blocks_read(memcard());
}

bool sim_pages(void)
{
    return memcard()->kind == CARD_ULTRALIGHT && nt_pages_read(memcard());
}

bool sim_sectors(void)
{
    return card_mfc_any(memcard());
}

bool sim_written(void)
{
    return sim_sectors() || (sim_pages() && card_nt_takes(memcard())) || card_fel_takes(memcard());
}

const char *sim_card_refused(void)
{
    switch (memcard()->kind) {
    case CARD_EM4100:
    case CARD_FDXB:
    case CARD_HID:
    case CARD_SID:
    case CARD_GID:
    case CARD_NSC:
        return NULL;
    case CARD_CLASSIC:
    case CARD_OTHER:
    case CARD_UNTYPED:
    case CARD_ULTRALIGHT: {
        uint32_t n = memcard()->id.uid_len;
        if (cm_known() == CM_NO)
            return T("Needs a reader chip with card mode.");
        return n == 4 || n == 7 || n == 10 ? NULL : T("This UID cannot be simulated.");
    }
    case CARD_FELICA:
        return cm_known() == CM_NO ? T("Needs a reader chip with card mode.") : NULL;
    case CARD_NONE:
        return T("Read a card first, or make a new one with EDIT.");
    default:
        return T("This tag cannot be simulated.");
    }
}

static bool carrier_known(uint32_t khz)
{
    for (uint32_t i = 0; i < LF_CARRIERS; i++) {
        if (lf_carriers[i] == khz)
            return true;
    }
    return false;
}

uint32_t sim_carrier(void)
{
    const card_t *c = memcard();

    if (c->kind == CARD_NSC || iso_a(c) || sim_felica())
        return SIM_HF_KHZ;
    if (c->kind == CARD_FDXB)
        return SIM_FDXB_KHZ;
    if (c->kind == CARD_HID || card_is_id(c))
        return 125;
    if (s.chosen && s.chosen_for == memcard_generation())
        return s.chosen;
    return carrier_known(c->khz) ? c->khz : 125;
}

const char *sim_set_carrier(uint32_t khz)
{
    const char *why = sim_card_refused();

    if (why)
        return why;
    if (memcard()->kind == CARD_NSC)
        return khz == SIM_HF_KHZ ? NULL : T("NSC is 13.56 MHz only");
    if (iso_a(memcard()))
        return khz == SIM_HF_KHZ ? NULL : T("ISO 14443-A is 13.56 MHz only");
    if (sim_felica())
        return khz == SIM_HF_KHZ ? NULL : T("FeliCa is 13.56 MHz only");
    if (memcard()->kind == CARD_FDXB)
        return khz == SIM_FDXB_KHZ ? NULL : T("FDX-B is 134.2 kHz only");
    if (memcard()->kind == CARD_HID)
        return khz == 125 ? NULL : T("HID is 125 kHz only");
    if (card_is_id(memcard()))
        return khz == 125 ? NULL : T("SID and GID are 125 kHz only");
    if (!carrier_known(khz))
        return "125, 175, 250, 300, 375 or 500";
    s.chosen = khz;
    s.chosen_for = memcard_generation();
    return NULL;
}

void sim_next_carrier(bool up)
{
    uint32_t i = 0, now = sim_carrier();

    if (memcard()->kind != CARD_EM4100)
        return;
    while (i + 1 < LF_CARRIERS && lf_carriers[i] != now)
        i++;
    sim_set_carrier(lf_carriers[(i + (up ? 1u : LF_CARRIERS - 1u)) % LF_CARRIERS]);
}

void sim_own_carrier(void)
{
    s.chosen = 0;
}

static const char *not_now(void)
{
    if (app_running(RUN_ALONE & ~RUN_CARDS) || (cards_busy() && cards_op() != CARDS_COPY && cards_op() != CARDS_LOOK))
        return T("busy");
    return NULL;
}

const char *sim_start(bool inverted)
{
    const card_t *c = memcard();
    const char *why = sim_card_refused();
    uint32_t khz = sim_carrier();

    if (!why)
        why = not_now();
    if (why)
        return why;
    hf.iso = iso_a(c);
    hf.fel = sim_felica();
    hf.on = hf.iso || hf.fel || c->kind == CARD_NSC;
    hf.boot = hf.on ? HF_IN_RESET : HF_READY;
    hf.card = hf.capture = false;
    if (hf.iso)
        hf.id = c->id;
    if (c->kind == CARD_NSC) {
        nsc_frame(c->em_id, hf.frame);
        hf.n = nsc_wave(hf.frame, hf.d);
    } else if (hf.iso || hf.fel) {
        /* nothing to make before the chip is up */
    } else if (c->kind == CARD_FDXB)
        sim_fdxb(&wave, card_fdxb_data(c), c->fdx_app);
    else if (c->kind == CARD_HID)
        sim_hid(&wave, c->hid);
    else if (card_is_id(c) ? !sim_id(&wave, c->t55 + T55_PAGE0 + 1, lfid_words(c), c->periods, c->kind == CARD_SID, khz)
                            : !sim_em4100(&wave, c->em_id, c->periods, khz))
        return T("Too fast for this carrier.");
    reading_stop(); /* ends a write that is waiting */
    cm_stop();
    for (uint32_t r = 0; r < FM_READERS; r++)
        fm_power(r, false);
    s.state = SIM_SENDING;
    s.inverted = inverted;
    s.card = memcard_generation();
    s.edits = memcard_edits();
    s.started = s.round_at = plat_millis();
    s.ms = s.frames = s.late = s.taken = s.changed = 0;
    s.round_ms = 0;
    sim_save_begin();
    if (hf.on)
        return NULL; /* sim_step() goes on */
    /* a reader wants an EM4100 the other way round than PB5 shows it */
    plat_sim_start(&wave, (c->kind != CARD_EM4100 && !card_is_id(c)) != inverted, khz);
    return NULL;
}

/* Capture keys (docs/KEYS.md): act as an ISO 14443-A card and record a reader's logins. The card
 * in memory if it is a 4-byte Classic, else a plain 1K, so a reader tries a Mifare login. */
const char *sim_capture_start(void)
{
    const card_t *c = memcard();
    const char *why = not_now();

    if (why)
        return why;
    if (cm_known() == CM_UNKNOWN)
        cm_detect(); /* a bare start finds out itself; the page's cm_want() may not have run */
    if (cm_known() != CM_YES)
        return T("Needs a reader chip with card mode.");
    if (c->kind == CARD_CLASSIC && c->id.uid_len == 4) {
        hf.id = c->id;
    } else {
        static const uint8_t du[4] = {0xDE, 0xAD, 0xBE, 0xEF};
        memset(&hf.id, 0, sizeof hf.id);
        hf.id.uid_len = 4;
        memcpy(hf.id.uid, du, 4);
        hf.id.atqa[0] = 0x04;
        hf.id.sak = 0x08; /* Classic 1K */
    }
    capture_begin(hf.id.uid, plat_millis());
    hf.iso = hf.on = hf.capture = true;
    hf.fel = false;
    hf.boot = HF_IN_RESET;
    reading_stop();
    cm_stop();
    for (uint32_t r = 0; r < FM_READERS; r++)
        fm_power(r, false);
    s.state = SIM_SENDING;
    s.inverted = false;
    s.card = memcard_generation();
    s.edits = memcard_edits();
    s.started = s.round_at = plat_millis();
    s.ms = s.frames = s.late = s.changed = 0;
    s.round_ms = 0;
    return NULL;
}

/* what the reader wrote goes into the card in memory */
static void take_writes(void)
{
    uint32_t n = cm_settle();

    if (n == s.taken)
        return;
    cm_counts_t k;
    cm_counts(&k);
    s.changed = k.changed;
    s.taken = n;
    memcard_edited();
    s.edits = memcard_edits();
    sim_save_written();
}

static bool writable(void)
{
    return hf.card && (hf.iso || hf.fel) && !hf.capture && memcard_generation() == s.card &&
           (memcard()->kind == CARD_CLASSIC || memcard()->kind == CARD_ULTRALIGHT || memcard()->kind == CARD_FELICA);
}

static void end(sim_state_t state)
{
    if (s.state == SIM_SENDING) {
        s.ms = plat_millis() - s.started;
        sim_counts(&s.frames, &s.late);
        plat_sim_stop();
        if (writable())
            take_writes();
        if (hf.on)
            fm_power(HF_READER, false); /* after PC9 or the interrupt */
        if (hf.capture) { /* the radio is off: close the store, keep what it holds */
            capture_end();
            if (capture_count())
                capture_save_start();
        }
        hf.boot = HF_READY;
        hf.on = hf.card = hf.capture = false;
        sim_save_end();
    }
    s.state = state;
}

void sim_stop(void)
{
    end(SIM_IDLE);
    cm_stop();
}

void sim_init(void)
{
    s.state = SIM_IDLE;
    s.inverted = false;
    s.chosen = s.ms = s.frames = s.late = s.changed = 0;
    s.round_ms = 0;
    hf.boot = HF_READY;
    hf.on = hf.card = hf.capture = false;
    cm_init();
    sim_save_init();
    plat_sim_stop();
}

/* the chip up: card mode if it has it, else PC9 for NSC */
static void hf_begin(uint32_t now)
{
    bool card = cm_known() != CM_NO && cm_setup();

    if (hf.iso) {
        card_t *served = sim_pages() || sim_sectors() ? memcard_writable() : NULL;
        if (!card || !(hf.capture ? cm_capture_start(&hf.id) : cm_card_start(&hf.id, served))) {
            end(SIM_NO_CARD_MODE);
            return;
        }
    } else if (hf.fel) {
        if (!card) {
            end(SIM_NO_CARD_MODE);
            return;
        }
        cm_felica_start(memcard_writable());
    } else if (card) {
        cm_nsc_start(hf.frame);
    } else {
        fm_config_nsc(HF_READER);
        fm_send_nsc(HF_READER, hf.frame);
        plat_nsc_sim_start(hf.d, hf.n, !s.inverted, nsc_again);
    }
    hf.card = card;
    s.started = s.round_at = now; /* the session begins with sending */
    s.round_ms = 0;
}

/* reset, boot, version and FIFO as READ does, a step a round */
static void hf_boot_step(uint32_t now)
{
    if (hf.boot == HF_IN_RESET) {
        if (now - s.started >= FM_RESET_MS) {
            fm_power(HF_READER, true);
            s.started = now;
            hf.boot = HF_BOOTING;
        }
        return;
    }
    fm_boot_t b = fm_boot_step(HF_READER, now, s.started, NULL);
    if (b == FM_UP) {
        hf.boot = HF_READY;
        hf_begin(now);
    } else if (b == FM_ABSENT) {
        end(SIM_NO_CHIP);
    }
}

void sim_probe(void)
{
    const card_t *c = memcard();

    if (c->kind == CARD_NSC || iso_a(c) || sim_felica())
        cm_want();
}

void sim_step(uint32_t now)
{
    bool other = memcard_generation() != s.card || memcard_edits() != s.edits;

    sim_save_step(now, s.state == SIM_SENDING);
    cm_step(now, !app_running(RUN_ACTION | RUN_JOB | RUN_RADIO) && !pcraw_busy() && !pcraw_held());
    if (s.state != SIM_SENDING) {
        if (other) {
            s.state = SIM_IDLE;
            s.changed = 0;
        }
        return;
    }
    uint32_t round = now - s.round_at;
    s.round_at = now;
    if (round > s.round_ms)
        s.round_ms = (uint16_t)(round > UINT16_MAX ? UINT16_MAX : round);
    if (other || app_running(RUN_ACTION | RUN_UPDATE)) /* setup and format stop it */
        end(SIM_IDLE);
    else if (now - s.started >= SIM_LIMIT_MS)
        end(SIM_ENDED);
    else if (hf.boot)
        hf_boot_step(now);
    else if (writable())
        take_writes();
}

bool sim_busy(void)
{
    return s.state == SIM_SENDING;
}

bool sim_card_mode(void)
{
    return s.state == SIM_SENDING && hf.card;
}

sim_state_t sim_state(void)
{
    return s.state;
}

bool sim_inverted(void)
{
    return s.inverted;
}

uint32_t sim_changed(void)
{
    return s.changed;
}

uint32_t sim_seconds(void)
{
    return (s.state == SIM_SENDING ? plat_millis() - s.started : s.ms) / 1000u;
}

uint32_t sim_rate(void)
{
    uint32_t ms = s.state == SIM_SENDING ? plat_millis() - s.started : s.ms, frames, late;

    sim_counts(&frames, &late);
    return ms ? (uint32_t)((uint64_t)frames * 1000u / ms) : 0;
}

uint32_t sim_round_ms(void)
{
    return s.round_ms;
}

void sim_counts(uint32_t *frames, uint32_t *late)
{
    if (s.state == SIM_SENDING && hf.boot) {
        *frames = *late = 0;
    } else if (s.state == SIM_SENDING && hf.card) {
        cm_counts_t k;
        cm_counts(&k);
        *frames = hf.iso || hf.fel ? k.answers : 3u * k.bursts;
        *late = 0;
    } else if (s.state == SIM_SENDING) {
        plat_sim_counts(frames, late);
    } else {
        *frames = s.frames;
        *late = s.late;
    }
}
