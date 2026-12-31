/* SPDX-License-Identifier: MIT */
#include "hitags.h"

#include <string.h>

#include "em4100.h"
#include "plat.h"

#define HALF_US    128u  /* 16 periods */
#define OFF_US     48u   /* an edge may be so far from its place */
#define ANSWER_US  1000u /* an answer begins at 1.66 ms; earlier edges are not one */
#define UNIT_US    256u  /* AC: a 1 is two of these, a 0 one of twice as long */
#define UNIT_OFF   64u
#define UID_START  3u
#define UID_END_US (HTS_ANSWER_AT + 70u * UNIT_US + 400u) /* no UID goes on after this */
#define LIKE_RISES 8u
#define MARK_BITS  6u
/* after a long frame PB5 stays high into the answer: its first ones are placed by the time */
#define AT_OFF_US  40u
#define MARK_LOST  4u    /* ones of the start mark that may be missing at the front */
#define FAR_FIRST  20u   /* half bits: the latest first rise at another carrier, 4 data bits in */
#define PAGE_64    64u
#define AUT        0x00800000u /* byte 1, bit 7 */

/* to the next frame: past the longest answer, and under 40 ms after the shortest */
static const uint16_t listen_us[HTS_STEPS] = {22000, 16000, 8000, 12000, 16000};
/* after a data frame elsewhere: past the programming time, be it in periods or in us */
#define FAR_DATA_LISTEN_US 8000u

uint8_t hts_crc(uint8_t crc, uint64_t v, uint32_t n)
{
    while (n--) {
        uint32_t top = (crc >> 7 ^ (uint32_t)(v >> n)) & 1u;
        crc = (uint8_t)(crc << 1 ^ (top ? 0x1Du : 0));
    }
    return crc;
}

static void begin_frame(lf_frame_t *f)
{
    memset(f, 0, sizeof *f);
}

/* v as n bits, into the frame and its CRC */
static void put(lf_frame_t *f, uint8_t *crc, uint32_t v, uint32_t n)
{
    lf_put_bits(f, v, n);
    *crc = hts_crc(*crc, v, n);
}

void hts_uid_frame(lf_frame_t *f)
{
    begin_frame(f);
    lf_put_bits(f, 0x19u, 5); /* 11001: advanced */
}

void hts_select_frame(uint32_t uid, lf_frame_t *f)
{
    uint8_t crc = HTS_CRC_START;

    begin_frame(f);
    put(f, &crc, 0, 5);
    put(f, &crc, uid, 32);
    lf_put_bits(f, crc, 8);
}

/* a page command: 4 bits, the page, CRC */
static void page_frame(uint32_t command, uint32_t page, lf_frame_t *f)
{
    uint8_t crc = HTS_CRC_START;

    begin_frame(f);
    put(f, &crc, command, 4);
    put(f, &crc, page, 8);
    lf_put_bits(f, crc, 8);
}

bool hts_read_frame(uint32_t page, lf_frame_t *f)
{
    if (page >= HTS_PAGES)
        return false;
    page_frame(0xCu, page, f);
    return true;
}

void hts_login_frame(lf_frame_t *f)
{
    page_frame(0x8u, PAGE_64, f);
}

bool hts_password_frame(uint32_t password, lf_frame_t *f)
{
    uint8_t crc = HTS_CRC_START;

    if (password != HTS_PASSWORD && password != HTS_PASSWORD_2)
        return false;
    begin_frame(f);
    put(f, &crc, password, 32);
    lf_put_bits(f, crc, 8);
    return true;
}

void hts_timing(uint32_t breaks, lf_timing_t *t)
{
    t->lead = t->gap = (uint16_t)(breaks * 8);
    t->zero = (uint16_t)((20 - breaks) * 8);
    t->one = (uint16_t)((28 - breaks) * 8);
}

/* us, but the breaks of 8 periods; before: carrier in front of the first frame */
static const struct {
    uint16_t khz, gap, zero, one, before;
} other[] = {
    {175, 46, 57, 114, 2500}, {250, 32, 40, 80, 1800}, {300, 27, 33, 67, 1500},
    {375, 21, 27, 53, 1250},  {500, 16, 20, 40, 900},
};

void hts_carrier_timing(uint32_t khz, uint32_t breaks, lf_timing_t *t)
{
    hts_timing(breaks, t); /* 125 */
    for (uint32_t i = 0; i < sizeof other / sizeof other[0]; i++) {
        if (other[i].khz == khz) { /* a whole bit stays */
            t->lead = t->gap = (uint16_t)(other[i].gap * breaks / HTS_BREAK);
            t->zero = (uint16_t)(other[i].zero + other[i].gap - t->gap);
            t->one = (uint16_t)(other[i].one + other[i].gap - t->gap);
        }
    }
}

uint16_t hts_carrier_wait(uint32_t khz)
{
    if (khz == 125)
        return HTS_WAIT;
    for (uint32_t i = 0; i < sizeof other / sizeof other[0]; i++) {
        if (other[i].khz == khz)
            return (uint16_t)((other[i].before * khz + 500u) / 1000u);
    }
    return 0;
}

/* The decoders count in us at 125 kHz, 8 to a period. Set for a measurement at another carrier.
 * Of an answer's time so much is the unit's own and stays; measured on K8678s of 175 to 500 kHz */
#define FIXED_US 26u
static uint32_t edge_khz = 125;

/* the rising edges of an answer, one after the other */
typedef struct {
    const volatile uint16_t *e;
    uint32_t n, i, t, last;
} rises_t;

static bool next_rise(rises_t *r, uint32_t *at)
{
    while (r->i < r->n) {
        uint16_t e = r->e[r->i++];
        r->t += e & ~LF_HIGH;
        uint32_t t = r->t > FIXED_US ? (r->t - FIXED_US) * edge_khz / 125u + FIXED_US : r->t;
        /* as PB5 lets go there may be two rises at once */
        if ((e & LF_HIGH) && t >= ANSWER_US && (edge_khz == 125 || t - r->last >= HALF_US / 2)) {
            *at = r->last = t;
            return true;
        }
    }
    return false;
}

/* no edge lost */
static bool whole(const volatile uint16_t *e, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if (!e[i])
            return false;
    return true;
}

static bool near(uint32_t d, uint32_t want, uint32_t off)
{
    return d + off >= want && d <= want + off;
}

/* the bit of the start mark whose 1 rises at this time, or -1 */
static int mark_one(uint32_t at, uint32_t start, uint32_t most)
{
    for (uint32_t k = 0; k <= most; k++)
        if (near(at, start + k * 2 * HALF_US, AT_OFF_US))
            return (int)k;
    return -1;
}

bool hts_decode_ac(const volatile uint16_t *e, uint32_t n, uint32_t *uid)
{
    rises_t r = {e, n, 0, 0, 0};
    uint32_t last, at, count;
    uint64_t bits;
    bool half; /* between the two pulses of a 1 */
    int k = -1;

    if (!whole(e, n))
        return false;
    while (k < 0) { /* placed by time, as below: rises of the mark may be missing */
        if (!next_rise(&r, &last) || last > HTS_ANSWER_AT + MARK_LOST * UNIT_US + AT_OFF_US)
            return false;
        k = mark_one(last, HTS_ANSWER_AT, MARK_LOST);
    }
    count = (uint32_t)k / 2; /* the ones not heard */
    bits = (1u << count) - 1;
    half = k & 1;
    /* from rise to rise: a unit counted from the first one would add up its error */
    while (next_rise(&r, &at)) {
        uint32_t d = at - last;
        last = at;
        if (d > 2 * UNIT_US + UNIT_OFF * 2) /* silence: what follows is not of this answer */
            break;
        bool one_unit = near(d, UNIT_US, UNIT_OFF);
        if (!one_unit && (half || !near(d, 2 * UNIT_US, UNIT_OFF)))
            return false;
        if (one_unit && !half) {
            half = true;
            continue;
        }
        bits = bits << 1 | one_unit;
        half = false;
        if (++count >= UID_START + 32)
            return false; /* it goes on */
    }
    bits = bits << 1 | half; /* the last bit has no edge after it */
    count++;
    if (count != UID_START + 32 || bits >> 32 != 7u)
        return false;
    *uid = (uint32_t)bits;
    return true;
}

bool hts_ac_answered(const volatile uint16_t *e, uint32_t n)
{
    rises_t r = {e, n, 0, 0, 0};
    uint32_t last = 0, at, run = 0, after = 0;
    bool unit = false, found = false;

    while (next_rise(&r, &at)) {
        uint32_t d = at - last;
        bool one = near(d, UNIT_US, UNIT_OFF);
        last = at;
        if (run && (one || near(d, 2 * UNIT_US, UNIT_OFF))) {
            run++;
            unit |= one; /* EM4100 at 64 periods never has it */
        } else {
            run = 1;
            unit = false;
        }
        found |= run >= LIKE_RISES && unit;
        after += at > UID_END_US;
    }
    return found && after < 3; /* a tag that always sends goes on */
}

/* the half bit at which this rise stands, or -1. At another carrier it may be any up to
 * FAR_FIRST, the odd ones being the middle of a data 0 */
static int place(uint32_t at, uint32_t start, bool far)
{
    if (!far) {
        int k = mark_one(at, start, MARK_LOST);
        return k < 0 ? -1 : 2 * k;
    }
    if (at + AT_OFF_US < start)
        return -1;
    uint32_t p = (at + HALF_US / 2 - start) / HALF_US;
    if (p > FAR_FIRST || (p & 1 && p < 2 * MARK_BITS) || !near(at, start + p * HALF_US, AT_OFF_US))
        return -1;
    return (int)p;
}

bool hts_decode_manchester(const volatile uint16_t *e, uint32_t n, uint32_t start, uint32_t bits, uint64_t *out)
{
    rises_t r = {e, n, 0, 0, 0};
    uint32_t first, last, at, pos, all = MARK_BITS + bits, heard = 1;
    int p = -1;
    /* at another carrier PB5 may stay high past the mark and let short lows pass unheard: a 0 is
     * still known by its rise, what has none is taken as 1, and the CRC is what tells */
    bool far = edge_khz != 125;
    uint32_t latest = start + (far ? FAR_FIRST : 2 * MARK_LOST) * HALF_US + AT_OFF_US;
    uint32_t gap = (far ? 8 : 4) * HALF_US + OFF_US;

    if (bits < 1 || bits > 40 || !whole(e, n))
        return false;
    while (p < 0) { /* rises that are no start of a mark one are passed over */
        if (!next_rise(&r, &first) || first > latest)
            return false;
        p = place(first, start, far);
    }
    pos = (uint32_t)p; /* in half bits */
    last = first;
    /* a 0 rises in its middle, a 1 at its start if a 1 was before; at 125 the ones not heard
     * count as heard */
    uint64_t zero = 0, rose = far ? 0 : (2ull << pos / 2) - 1;
    if (pos & 1)
        zero |= 1ull << pos / 2;
    else
        rose |= 1ull << pos / 2;
    while (next_rise(&r, &at)) {
        if (at - last > gap) {
            if (!far || heard > 1)
                break;
            /* one rise, then nothing: PB5 had not let go yet. Start again from this one */
            p = place(at, start, far);
            if (p < 0)
                return false;
            pos = (uint32_t)p;
            first = last = at;
            zero = pos & 1 ? 1ull << pos / 2 : 0;
            rose = pos & 1 ? 0 : 1ull << pos / 2;
            continue;
        }
        /* placed from the first rise, so that shifts do not add up; at another carrier, where that
         * rise may be bent by PB5 letting go, from the one before */
        uint32_t from = far ? last : first, base = far ? pos : (uint32_t)p;
        uint32_t halves = (at - from + HALF_US / 2) / HALF_US, to = base + halves;
        last = at;
        if (to < pos + 2 || to >= 2 * all || !near(at - from, halves * HALF_US, OFF_US))
            return false;
        pos = to;
        heard++;
        if (pos & 1)
            zero |= 1ull << pos / 2;
        else
            rose |= 1ull << pos / 2;
    }
    uint64_t ones = ~zero & ((1ull << all) - 1);
    uint64_t due = ones & (ones << 1 | 1u);
    if ((far ? rose & ~due : rose ^ due) || (ones & ((1u << MARK_BITS) - 1)) != (1u << MARK_BITS) - 1)
        return false;
    *out = 0;
    for (uint32_t i = MARK_BITS; i < all; i++)
        *out = *out << 1 | (ones >> i & 1);
    return true;
}

void hts_begin(hts_run_t *r, const hts_opt_t *opt)
{
    memset(r, 0, sizeof *r);
    r->opt = *opt;
}

/* 01 after a data frame; elsewhere than at 125 the programming time may be in periods or in us */
static bool data_ack(const volatile uint16_t *e, uint32_t n)
{
    uint64_t v;

    if (hts_decode_manchester(e, n, HTS_DATA_AT, 2, &v) && v == 1)
        return true;
    return edge_khz != 125 &&
           hts_decode_manchester(e, n, (HTS_DATA_AT - FIXED_US) * edge_khz / 125u + FIXED_US, 2, &v) && v == 1;
}

bool hts_next(hts_run_t *r, lf_frame_t *f, uint32_t *listen)
{
    if (r->end != HTS_GOING || r->opt.none)
        return false;
    bool built = true;
    switch (r->step) {
    case HTS_UID:
        hts_uid_frame(f);
        break;
    case HTS_SELECT:
        hts_select_frame(r->uid, f);
        break;
    case HTS_LOGIN:
        hts_login_frame(f);
        break;
    case HTS_PASS:
        built = hts_password_frame(HTS_PASSWORD, f);
        break;
    default:
        built = hts_read_frame((uint32_t)r->opt.page + r->at, f);
    }
    if (!built) { /* f still holds the last one */
        r->end = HTS_FAILED;
        return false;
    }
    r->heard[r->step].sent = true;
    *listen = r->step == HTS_PASS && r->opt.khz != 125 ? FAR_DATA_LISTEN_US : listen_us[r->step] * 125u / r->opt.khz;
    return true;
}

/* 32 bits and their CRC */
static bool word(const volatile uint16_t *e, uint32_t n, uint32_t *w, bool *right)
{
    uint64_t v;

    if (!hts_decode_manchester(e, n, HTS_ANSWER_AT, 40, &v))
        return false;
    *w = (uint32_t)(v >> 8);
    *right = hts_crc(HTS_CRC_START, *w, 32) == (uint8_t)v;
    return true;
}

/* one of several pages: a failure is asked once more, then the next all the same */
static void page_done(hts_run_t *r, bool decoded)
{
    uint32_t i = r->at;

    if (!(decoded && r->data_right) && !r->again) {
        r->again = true;
        return;
    }
    if (decoded) {
        r->words[i] = r->data;
        r->got[i / 8] |= (uint8_t)(1u << i % 8);
        if (r->data_right)
            r->right[i / 8] |= (uint8_t)(1u << i % 8);
    }
    r->again = false;
    if (r->opt.page + ++r->at > r->opt.last)
        r->end = HTS_DONE;
}

static void answered(hts_run_t *r, const volatile uint16_t *e, uint32_t n)
{
    hts_heard_t *h = &r->heard[r->step];
    uint64_t ack;

    if (r->end != HTS_GOING)
        return;

    h->edges = (uint16_t)n;
    h->first = n ? e[0] & ~LF_HIGH : 0;
    for (uint32_t i = 0; i < HTS_RAW && i + 1 < n; i++)
        h->raw[i] = e[i + 1];

    if (r->opt.none) {
        h->sent = true;
        r->end = HTS_DONE;
        return;
    }
    edge_khz = r->opt.khz;
    switch (r->step) {
    case HTS_UID:
        h->good = hts_decode_ac(e, n, &r->uid);
        if (h->good) {
            r->step = HTS_SELECT;
        } else if (r->before + 1u < r->opt.repeat) { /* the same request again */
            r->tried[r->before].edges = h->edges;
            r->tried[r->before++].first = h->first;
            return;
        }
        break;
    case HTS_SELECT:
        h->good = word(e, n, &r->config, &r->config_right);
        if (!h->good || r->opt.page < 0 || !r->config_right) { /* without the CRC, AUT is not known */
            r->end = h->good && r->config_right ? HTS_DONE : HTS_FAILED;
        } else if (!(r->config & AUT)) {
            r->step = HTS_PAGE;
        } else if (r->opt.login) {
            r->step = HTS_LOGIN;
        } else {
            r->end = HTS_NEEDS_LOGIN;
        }
        break;
    case HTS_LOGIN:
    case HTS_PASS:
        /* 01; the password is a data frame */
        h->good = r->step == HTS_PASS ? data_ack(e, n)
                                      : hts_decode_manchester(e, n, HTS_ANSWER_AT, 2, &ack) && ack == 1;
        /* elsewhere PB5 may hide the password's "01": the pages are read all the same */
        if (r->step == HTS_PASS && !h->good && r->opt.khz != 125) {
            r->step = HTS_PAGE;
            return;
        }
        r->step = r->step == HTS_LOGIN ? HTS_PASS : HTS_PAGE;
        break;
    default:
        h->good = word(e, n, &r->data, &r->data_right);
        if (r->opt.last >= 0) {
            page_done(r, h->good);
            return;
        }
        /* elsewhere the first read after a password often comes while PB5 is still high */
        if (r->opt.khz != 125 && !(h->good && r->data_right) && !r->again) {
            r->again = true;
            return;
        }
        r->end = h->good ? HTS_DONE : HTS_FAILED;
    }
    if (!h->good)
        r->end = HTS_FAILED;
}

void hts_answer(hts_run_t *r, const volatile uint16_t *e, uint32_t n)
{
    answered(r, e, n);
    edge_khz = 125;
}

/* ---- writing: behind a lock ---- */

#define CMD_WRITE 0x8u
#define PAGE_EM   4u  /* and 5 */
#define PAGE_PROOF 43u
#define FAR_READS  3u /* of a page, elsewhere than at 125 */

/* after a write command and after its data */
#define CMD_LISTEN_US  8000u
#define DATA_LISTEN_US 12000u

static struct {
    bool open;
    uint32_t uid, config, proof, word[2], khz;
} lock;

static struct {
    hts_trace_t t[HTS_TRACE];
    uint32_t n; /* all there were */
    uint8_t session;
} trace;

void hts_trace_clear(void)
{
    memset(&trace, 0, sizeof trace);
}

const hts_trace_t *hts_trace(uint32_t i)
{
    uint32_t kept = trace.n < HTS_TRACE ? trace.n : HTS_TRACE;

    return i < kept ? &trace.t[(trace.n - kept + i) % HTS_TRACE] : NULL;
}

bool hts_config_blank(uint32_t config)
{
    return (config >> 24 & 3u) == 2u;
}

bool hts_config_locked(uint32_t config)
{
    return config >> 8 & 0x80u;
}

bool hts_config_sends(uint32_t config)
{
    /* byte 0: not more pages, not FSK; byte 1: Manchester, 64, pages 4 and 5 */
    return hts_config_blank(config) && !(config >> 24 & 0x24u) && (config >> 16 & 0x7Cu) == 0x24u;
}

/* header, parities and stop bit, as em4100_frame() makes them of the digits in it */
static bool em4100_valid(uint64_t frame)
{
    uint8_t id[EM4100_ID] = {0};

    for (uint32_t i = 0; i < 2 * EM4100_ID; i++)
        id[i / 2] = (uint8_t)(id[i / 2] << 4 | (frame >> (51 - 5 * i) & 0xFu));
    return em4100_frame(id) == frame;
}

bool hts_lock_open(uint32_t uid, uint32_t config, uint32_t proof, uint32_t page4, uint32_t page5, uint32_t khz)
{
    hts_lock_close();
    /* no page is read at a blind carrier: no proof, and the one configuration */
    bool known = hts_blind(khz) ? !proof && config == HTS_CONFIG_K8678 : proof == HTS_PROOF_K8678 || proof == HTS_PROOF_ID8211;
    if (!hts_carrier_wait(khz) || !hts_config_sends(config) || hts_config_locked(config) || !known ||
        !em4100_valid((uint64_t)page4 << 32 | page5))
        return false;
    lock.uid = uid;
    lock.config = config;
    lock.proof = proof;
    lock.khz = khz;
    lock.word[0] = page4;
    lock.word[1] = page5;
    lock.open = true;
    return true;
}

void hts_lock_close(void)
{
    memset(&lock, 0, sizeof lock);
}

/* the tag in work is the one the lock was opened for */
static bool may_write(const hts_write_t *w)
{
    return lock.open && w->write && w->page < 2 && w->uid == lock.uid && w->config == lock.config &&
           w->proof == lock.proof && w->khz == lock.khz && (w->login || !hts_blind(w->khz));
}

/* the only two write frames there are */
static bool write_frame(const hts_write_t *w, lf_frame_t *f)
{
    if (!may_write(w))
        return false;
    page_frame(CMD_WRITE, PAGE_EM + w->page, f);
    return true;
}

static bool data_frame(const hts_write_t *w, lf_frame_t *f)
{
    uint8_t crc = HTS_CRC_START;

    if (!may_write(w))
        return false;
    begin_frame(f);
    put(f, &crc, lock.word[w->page], 32);
    lf_put_bits(f, crc, 8);
    return true;
}

void hts_write_begin(hts_write_t *w, bool write, bool second)
{
    memset(w, 0, sizeof *w);
    w->write = write;
    w->second = second;
    w->khz = 125;
    trace.session += write;
}

bool hts_write_next(hts_write_t *w, lf_frame_t *f, uint32_t *listen)
{
    if (w->end != HTW_GOING)
        return false;
    switch (w->step) {
    case HTW_UID:
        hts_uid_frame(f);
        *listen = listen_us[HTS_UID];
        break;
    case HTW_SELECT:
        hts_select_frame(w->uid, f);
        *listen = listen_us[HTS_SELECT];
        break;
    case HTW_LOGIN:
        hts_login_frame(f);
        *listen = listen_us[HTS_LOGIN];
        break;
    case HTW_PASS:
        if (!hts_password_frame(w->second ? HTS_PASSWORD_2 : HTS_PASSWORD, f))
            w->end = HTW_OTHER;
        *listen = listen_us[HTS_PASS];
        break;
    case HTW_PROOF:
        if (!hts_read_frame(PAGE_PROOF, f))
            w->end = HTW_OTHER;
        *listen = listen_us[HTS_PAGE];
        break;
    case HTW_OLD:
    case HTW_BACK:
        if (!hts_read_frame(PAGE_EM + w->page, f))
            w->end = HTW_OTHER;
        *listen = listen_us[HTS_PAGE];
        break;
    case HTW_CMD:
        *listen = CMD_LISTEN_US;
        if (!write_frame(w, f))
            w->end = HTW_OTHER;
        break;
    default:
        *listen = DATA_LISTEN_US;
        if (!data_frame(w, f))
            w->end = HTW_OTHER;
        else
            w->sent = true;
    }
    /* elsewhere the answers come as much sooner as the carrier is faster; after data it stays long */
    if (w->khz != 125)
        *listen = w->step == HTW_PASS || w->step == HTW_DATA ? FAR_DATA_LISTEN_US : *listen * 125u / w->khz;
    return w->end == HTW_GOING;
}

/* this page is as it has to be */
static void page_right(hts_write_t *w)
{
    if (w->page++)
        w->end = HTW_DONE;
    else
        w->step = HTW_OLD;
}

static void write_answered(hts_write_t *w, const volatile uint16_t *e, uint32_t n)
{
    uint32_t value = 0;
    bool right = false, got = false, ack = false;
    uint64_t v;

    if (w->end != HTW_GOING)
        return;
    switch (w->step) {
    case HTW_UID:
        if (!hts_decode_ac(e, n, &value)) {
            w->answered |= hts_ac_answered(e, n);
            if (++w->before >= (w->khz == 125 ? HTS_WRITE_REPEAT : HTS_REPEAT_MOST))
                w->end = HTW_NO_TAG;
            return;
        }
        w->good = true;
        w->uid = value;
        if (w->write && !(lock.open && value == lock.uid && w->khz == lock.khz))
            w->end = HTW_OTHER;
        w->step = HTW_SELECT;
        return;
    case HTW_LOGIN:
    case HTW_CMD:
        ack = hts_decode_manchester(e, n, HTS_ANSWER_AT, 2, &v) && v == 1;
        break;
    case HTW_PASS:
    case HTW_DATA:
        ack = data_ack(e, n);
        break;
    default:
        got = word(e, n, &value, &right) && right;
    }
    w->good = w->step == HTW_BACK ? got && value == lock.word[w->page] : got || ack;
    switch (w->step) {
    case HTW_SELECT:
        if (!got) {
            w->end = HTW_SILENT;
            break;
        }
        w->config = value;
        if (w->write && value != lock.config)
            w->end = HTW_OTHER;
        else if (!hts_config_blank(value) || (hts_blind(w->khz) && value != HTS_CONFIG_K8678))
            w->end = HTW_NOT_BLANK;
        else
            w->step = value & AUT ? HTW_LOGIN : HTW_PROOF;
        break;
    case HTW_LOGIN:
        w->login = ack;
        if (ack && !w->write && hts_blind(w->khz))
            w->end = HTW_DONE;
        else if (ack)
            w->step = HTW_PASS;
        else
            w->end = HTW_SILENT;
        break;
    case HTW_PASS:
        /* elsewhere PB5 may hide the "01": page 43, which only a login gives, is the proof */
        w->unheard = !ack;
        if (hts_blind(w->khz))
            w->step = HTW_CMD;
        else if (ack || w->khz != 125)
            w->step = HTW_PROOF;
        else
            w->end = HTW_PASSWORD;
        break;
    case HTW_PROOF:
        if (!got) {
            /* as with a page: the first read after the password is the one PB5 spoils */
            /* a look that heard no "01" and reads nothing: the password, as far as can be told */
            if (w->khz == 125 || ++w->reads >= FAR_READS)
                w->end = w->unheard && !w->write ? HTW_PASSWORD : HTW_SILENT;
            break;
        }
        w->reads = 0;
        w->proof = value;
        if (!w->write && w->khz == 125)
            w->end = HTW_DONE;
        else if (!w->write)
            w->step = HTW_OLD;
        else if (value != lock.proof)
            w->end = HTW_OTHER;
        else
            w->step = HTW_OLD;
        break;
    case HTW_OLD:
        if (!got) {
            /* elsewhere asked again in the same field */
            if (w->khz == 125 || ++w->reads >= FAR_READS)
                w->end = HTW_SILENT;
            return;
        }
        w->reads = 0;
        if (!w->write) {
            w->old[w->page] = value;
            if (w->page++)
                w->end = HTW_DONE;
        } else if (value == lock.word[w->page])
            page_right(w);
        else
            w->step = HTW_CMD;
        break;
    case HTW_CMD:
    case HTW_DATA:
        /* elsewhere PB5 may hide the "01": the frames go on, and the read back tells. A tag that
         * did not take the command takes no data either */
        if (w->step == HTW_DATA && hts_blind(w->khz)) { /* no read back here */
            if (w->page++)
                w->end = HTW_DONE;
            else
                w->step = HTW_CMD;
        } else if (ack || w->khz != 125)
            w->step++;
        else
            w->end = HTW_REFUSED;
        break;
    default:
        if (got && value == lock.word[w->page]) {
            w->reads = 0;
            page_right(w);
        } else if (w->khz == 125 || ++w->reads >= FAR_READS) {
            w->end = HTW_REFUSED;
        }
    }
}

void hts_write_answer(hts_write_t *w, const volatile uint16_t *e, uint32_t n)
{
    uint32_t step = w->step, page = w->page;

    if (w->end != HTW_GOING)
        return;
    edge_khz = w->khz;
    w->good = false;
    write_answered(w, e, n);
    edge_khz = 125;
    /* a UID request that is not answered is asked again: not worth a place */
    if (w->write && (step >= HTW_OLD || (!w->good && (step != HTW_UID || w->end != HTW_GOING)))) {
        hts_trace_t *t = &trace.t[trace.n++ % HTS_TRACE];
        *t = (hts_trace_t){.session = trace.session, .step = (uint8_t)step, .page = (uint8_t)(PAGE_EM + page),
                           .good = w->good, .edges = (uint16_t)n, .first = n ? e[0] & ~LF_HIGH : 0};
        for (uint32_t i = 0; i < HTS_TRACE_RAW && i + 1 < n; i++)
            t->raw[i] = e[i + 1];
    }
}
