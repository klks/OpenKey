/* SPDX-License-Identifier: MIT */
/* app/src/hw/rf_hw.c acting as a tag, with a timer in toggle mode played by the test. */
#include <stdio.h>
#include <string.h>

#include "board_hw.h"
#include "em4100.h"
#include "hitags.h"
#include "hts_tag.h"
#include "iso14443a.h"
#include "fm17580.h"
#include "nsc.h"
#include "ntag.h"
#include "plat.h"
#include "rf_hw.h"
#include "sim_lf.h"
#include "t5577.h"

void TIM3_IRQHandler(void);

GPIO_TypeDef fake_gpio[4];
TIM_TypeDef fake_tim3, fake_tim4;
uint32_t fake_tim3_latched;
SPI_TypeDef fake_spi2;
RCC_TypeDef fake_rcc;
bool fake_tim3_enabled;
int fake_tim3_priority = -1;

static long checks, failures;
static bool first_level;  /* of PB4 as it became the timer's */
static bool nsc_level;   /* of PC9, the same */
static bool early_switch; /* a switch changed with the carrier on */

#define CHECK(cond, ...)                                    \
    do {                                                    \
        checks++;                                           \
        if (!(cond)) {                                      \
            if (failures++ < 20) {                          \
                printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                printf(__VA_ARGS__);                        \
                printf("\n");                               \
            }                                               \
        }                                                   \
    } while (0)

static uint32_t late_changes; /* of PB3 or PB4 with the own carrier running */

void pin_wrote(GPIO_TypeDef *p, uint32_t n, bool high)
{
    if (p == GPIOB && (n == 3 || n == 4) && (bool)(p->ODR >> n & 1u) != high && (TIM4->CR1 & TIM_CR1_CEN))
        late_changes++;
}

static uint32_t mode_of(const GPIO_TypeDef *p, uint32_t n)
{
    return p->MODER >> (2 * n) & 3u;
}

void pin_setup(GPIO_TypeDef *p, uint32_t n, pin_mode_t mode, pin_pull_t pull, uint32_t speed)
{
    (void)pull;
    (void)speed;
    if (p == GPIOB && n == 4 && mode == PIN_AF)
        first_level = (TIM3->CCMR1 >> TIM_CCMR1_OC1M_Pos & 7u) == 5u;
    if (p == GPIOC && n == 9 && mode == PIN_AF)
        nsc_level = (TIM3->CCMR2 >> TIM_CCMR2_OC4M_Pos & 7u) == 5u;
    p->MODER = (p->MODER & ~(3u << (2 * n))) | ((uint32_t)mode << (2 * n));
}

/* bit 0 PA15, 1 PC10, 2 PC11, 3 PC12, 4 PD2 */
static uint32_t switches(void)
{
    return (GPIOA->ODR >> 15 & 1u) | (GPIOC->ODR >> 10 & 7u) << 1 | (GPIOD->ODR >> 2 & 1u) << 4;
}

static void all_low(const char *what)
{
    CHECK(mode_of(GPIOB, 4) == PIN_OUT && !(GPIOB->ODR >> 4 & 1u), "%s: PB4", what);
    CHECK(!(TIM3->CR1 & TIM_CR1_CEN) && !TIM3->DIER && !TIM3->CCER && !fake_tim3_enabled, "%s: timer", what);
    CHECK(!switches() && !(GPIOB->ODR >> 3 & 1u), "%s: switches %u", what, (unsigned)switches());
    CHECK(mode_of(GPIOB, 8) == PIN_OUT && !(GPIOB->ODR >> 8 & 1u), "%s: carrier pin", what);
}

/* the counter reaches CCR1: the pin turns over, then the interrupt, `late` ticks after */
static uint64_t now, match;

static void edge(uint32_t late)
{
    match = now + (uint16_t)(TIM3->CCR1 - (uint16_t)now);
    now = match + late;
    TIM3->CNT = (uint16_t)now;
    TIM3->SR = TIM_SR_CC1IF;
    TIM3_IRQHandler();
}

static void run(const sim_wave_t *w, bool high, uint32_t khz, uint32_t want_switches)
{
    uint32_t frames, late;

    plat_sim_start(w, high, khz);
    CHECK(switches() == want_switches, "%u kHz: switches %u", (unsigned)khz, (unsigned)switches());
    CHECK(!(GPIOB->ODR >> 3 & 1u) && !(TIM4->CR1 & TIM_CR1_CEN), "own carrier");
    CHECK(mode_of(GPIOB, 4) == PIN_AF && (GPIOB->AFR[0] >> 16 & 15u) == 2, "PB4 not the timer's");
    CHECK(first_level == high, "first level");
    CHECK((TIM3->CCMR1 >> TIM_CCMR1_OC1M_Pos & 7u) == 3 && TIM3->CCER == TIM_CCER_CC1E && TIM3->PSC == 1 &&
              TIM3->ARR == 0xFFFF && (TIM3->CR1 & TIM_CR1_CEN) && TIM3->DIER == TIM_DIER_CC1IE && fake_tim3_enabled,
          "timer");
    CHECK(TIM3->CCR1 == sim_distance(w, 0), "first edge");

    /* several frames, the interrupt late by up to just under the next distance */
    now = match = 0;
    uint32_t seed = khz;
    for (uint32_t e = 0; e < 5u * w->n; e++) {
        uint32_t next = sim_distance(w, (e + 1) % w->n);
        seed = seed * 1103515245u + 12345u;
        uint64_t before = match;
        edge(e % 7 ? (seed >> 8) % (next - 1) : next - 1);
        CHECK(match - before == sim_distance(w, e % w->n), "edge %u at %u", (unsigned)e, (unsigned)(match - before));
        CHECK(TIM3->CCR1 == (uint16_t)(match + next), "edge %u: the next one moved", (unsigned)e);
    }
    plat_sim_counts(&frames, &late);
    CHECK(frames == 5 && !late, "%u frames, %u late", (unsigned)frames, (unsigned)late);

    /* too late: counted, and the change follows at once */
    edge(sim_distance(w, 1));
    plat_sim_counts(&frames, &late);
    CHECK(late == 1, "%u late", (unsigned)late);
    CHECK((uint16_t)(TIM3->CCR1 - TIM3->CNT) > 0 && (uint16_t)(TIM3->CCR1 - TIM3->CNT) < 200, "missed edge");

    plat_sim_stop();
    all_low("stop");
    plat_sim_counts(&frames, &late);
    CHECK(frames == 5 && late == 1, "counts after the stop");
}

/* the update interrupts of a frame under way; the segments as the timer runs them, how many */
static uint32_t play(uint32_t *us)
{
    uint32_t n = 0;

    CHECK(TIM3->DIER == TIM_DIER_UIE && (TIM3->CR1 & TIM_CR1_CEN) && TIM3->PSC == 83 && fake_tim3_enabled, "frame");
    CHECK(TIM4->CCR3 == 0, "the first break");
    us[n++] = fake_tim3_latched + 1;
    while (plat_lf_busy() && n < 200) {
        uint32_t next = TIM3->ARR + 1u; /* preloaded: taken over now */
        TIM3->SR = TIM_SR_UIF;
        TIM3_IRQHandler();
        if (plat_lf_busy()) {
            CHECK(TIM4->CCR3 == (n & 1 ? (TIM4->ARR + 1u) / 2u : 0), "segment %u: carrier", (unsigned)n);
            us[n++] = next;
        }
    }
    CHECK(TIM4->CCR3 == (TIM4->ARR + 1u) / 2u, "the carrier stays on");
    return n;
}

static void is_frame(const uint32_t *us, uint32_t n, const lf_frame_t *f, const lf_timing_t *t)
{
    CHECK(n == lf_segments(f), "%u segments, %u", (unsigned)n, (unsigned)lf_segments(f));
    for (uint32_t i = 0; i < n; i++)
        CHECK(us[i] == lf_segment_us(f, t, i), "segment %u: %u us", (unsigned)i, (unsigned)us[i]);
}

static void t55_frames(void)
{
    static const lf_timing_t t = {T55_START_GAP_US, T55_GAP_US, T55_ZERO_US, T55_ONE_US};
    static uint32_t us[200];
    uint32_t password = 0;
    lf_frame_t f;

    plat_lf_on(125);
    CHECK(plat_lf_read(0, 3), "read refused");
    t55_read_frame(0, 3, &f);
    is_frame(us, play(us), &f, &t);
    static const uint32_t data[2] = {0x11223344u, 0x12345678u};
    CHECK(!plat_lf_write(2, 0x12345678u, &password), "written with the lock closed");
    CHECK(t55_lock_open(0x00148040u, data, 2), "lock");
    password = t55_passwords[0];
    CHECK(plat_lf_write(0, 0x00148040u, &password), "write refused");
    CHECK(t55_write_frame(0, 0x00148040u, &password, &f), "frame refused");
    is_frame(us, play(us), &f, &t);
    CHECK(TIM3->DIER == (TIM_DIER_CC2IE | TIM_DIER_UIE) && TIM3->ARR == 0xFFFF, "no alarm after a T5577 frame");
    plat_lf_off();
    all_low("T5577");
    t55_lock_close();
}

/* the interrupt of an edge at this count; wrapped: with the update flag */
static void captured(uint16_t at, bool wrapped)
{
    TIM3->CCR2 = at;
    GPIOB->IDR = 0;
    TIM3->SR = TIM_SR_CC2IF | (wrapped ? TIM_SR_UIF : 0);
    TIM3_IRQHandler();
}

static void wrapped(void)
{
    TIM3->SR = TIM_SR_UIF;
    TIM3_IRQHandler();
}

/* silences longer than the timer's 65.5 ms */
static void long_gaps(void)
{
    uint16_t e[16];

    plat_lf_on(125);
    captured(1000, false);
    wrapped();
    captured(1100, false); /* 65.6 ms */
    captured(65000, false);
    wrapped();
    captured(100, false); /* 636 us over the wrap */
    wrapped();
    wrapped();
    captured(200, false);
    captured(300, false);
    captured(200, true); /* the wrap, then the edge */
    captured(65000, false);
    captured(65500, true); /* the edge, then the wrap */
    captured(64, false);
    captured(65530, false);
    captured(10, true);
    captured(20, false);
    static const uint16_t want[] = {1000, 0x7FFF, 0x7FFF, 636, 0x7FFF, 100, 0x7FFF, 0x7FFF, 500, 100, 0x7FFF, 16, 10};
    uint32_t n = plat_lf_edges(e, 16);
    CHECK(n == sizeof want / sizeof want[0], "%u edges", (unsigned)n);
    for (uint32_t i = 0; i < n && i < sizeof want / sizeof want[0]; i++)
        CHECK(e[i] == want[i], "gap %u: %u", (unsigned)i, e[i]);
    plat_lf_off();
    all_low("gaps");
}

/* the carrier over what still sends */
static void carrier_over_sim(void)
{
    static const sim_wave_t w = {.n = 2, .shorter = 1000, .longer = 2000};
    static const uint8_t d[4] = {99, 99, 99, 99};

    plat_sim_start(&w, true, 125);
    plat_lf_on(125);
    CHECK(TIM3->DIER == (TIM_DIER_CC2IE | TIM_DIER_UIE) && mode_of(GPIOB, 4) == PIN_OUT, "carrier over a send");
    captured(500, false);
    uint16_t e[4];
    CHECK(plat_lf_edges(e, 4) == 1 && e[0] == 500, "the capture's interrupt");
    plat_lf_off();
    plat_nsc_sim_start(d, 4, true, NULL);
    plat_lf_on(125);
    CHECK(mode_of(GPIOC, 9) == PIN_OUT && !(GPIOC->ODR >> 9 & 1u), "carrier over NSC");
    captured(500, false);
    CHECK(plat_lf_edges(e, 4) == 1 && e[0] == 500, "the capture's interrupt, NSC");
    plat_lf_off();
    all_low("carrier over NSC");
}

/* joined carriers, ending in a gap (word 0) and in a carrier (word 1) */
static void em4305_frames(void)
{
    static uint32_t us[200];
    lf_frame_t f;

    plat_lf_on(125);
    for (uint32_t word = 0; word < 2; word++) {
        em4305_cmd_t c = {EM4305_READ, (uint8_t)word, 0, EM4305_LEAD_US};
        lf_timing_t t = em4305_timing(c.lead);
        CHECK(plat_lf_em4305(&c) && em4305_frame(&c, &f), "read %u refused", (unsigned)word);
        is_frame(us, play(us), &f, &t);
        CHECK(TIM3->DIER == (TIM_DIER_CC2IE | TIM_DIER_UIE) && TIM3->ARR == 0xFFFF, "no alarm after an EM4305 frame");
    }
    em4305_cmd_t w = {EM4305_WRITE, 4, EM4305_CONFIG_EM4100, EM4305_LEAD_US};
    CHECK(!plat_lf_em4305(&w), "written with the lock closed");
    plat_lf_off();
    all_low("EM4305");
}

static void alarm_now(void)
{
    TIM3->SR = TIM_SR_CC1IF;
    TIM3_IRQHandler();
}

static void hear(const uint16_t *e, uint32_t n)
{
    uint32_t at = 0;

    for (uint32_t i = 0; i < n && (TIM3->DIER & TIM_DIER_CC2IE); i++) {
        at += e[i] & ~LF_HIGH;
        TIM3->CCR2 = at;
        GPIOB->IDR = e[i] & LF_HIGH ? 1u << 5 : 0;
        TIM3->SR = TIM_SR_CC2IF;
        TIM3_IRQHandler();
    }
}

/* a whole session, the frames heard by the model and answered by it; flood: more edges than
 * the ring holds in the first window */
static uint32_t session_of(hts_tag_t *tag, hts_run_t *r, const hts_opt_t *o, bool flood)
{
    static uint16_t e[4096];
    static uint32_t us[200];

    const bool high = o->high;
    const uint32_t breaks = o->breaks;
    uint32_t frames = 0;
    hts_begin(r, o);
    hts_tag_field(tag);
    plat_lf_hts(r);
    CHECK(plat_lf_hts_busy() && (TIM4->CR1 & TIM_CR1_CEN) && TIM4->ARR == 671, "carrier");
    CHECK((GPIOB->ODR >> 3 & 1u) == high, "PB3");
    CHECK(TIM3->DIER == TIM_DIER_CC1IE && TIM3->CCR1 == 400 * 8 && TIM3->PSC == 83 && fake_tim3_enabled,
          "400 periods: %u", (unsigned)TIM3->CCR1);
    uint32_t at_us = 400 * 8;
    for (uint32_t frame = 0; frame < 140 && plat_lf_hts_busy(); frame++, frames++) {
        uint32_t on[64], off[64], bits = 0;
        alarm_now();
        if (!plat_lf_hts_busy())
            break;
        uint32_t n = play(us);
        for (uint32_t i = 1; i + 1 < n; i += 2, bits++) {
            on[bits] = us[i];
            off[bits] = us[i + 1];
        }
        CHECK(us[0] == breaks * 8, "no start gap: %u", (unsigned)us[0]);
        for (uint32_t i = 0; i < n; i++)
            at_us += us[i];
        tag->at_us = at_us;
        at_us += TIM3->CCR1;
        CHECK(TIM3->DIER == (TIM_DIER_CC1IE | TIM_DIER_CC2IE | TIM_DIER_UIE) && TIM3->ARR == 0xFFFF, "listening");
        uint16_t seen[4];
        CHECK(!plat_lf_edges(seen, 4), "a session drains its own ring");
        CHECK(TIM3->CCR1 >= 8000 && TIM3->CCR1 < 40000, "window %u", (unsigned)TIM3->CCR1);
        if (flood && !frame) {
            for (uint32_t i = 0; i < 4096; i++)
                e[i] = (uint16_t)(128 | (i & 1 ? 0 : LF_HIGH));
            hear(e, 4096);
            CHECK(TIM3->DIER == (TIM_DIER_CC1IE | TIM_DIER_UIE), "a full ring leaves the alarm on");
        } else {
            hear(e, hts_tag_frame(tag, on, off, bits, e, 4096));
        }
    }
    CHECK(!plat_lf_hts_busy() && !TIM3->DIER && !tag->wrong, "end: %u wrong", (unsigned)tag->wrong);
    CHECK(TIM4->CR1 & TIM_CR1_CEN, "the carrier stays on");
    plat_lf_off();
    all_low("session");
    return frames;
}

static void session(hts_tag_t *tag, hts_run_t *r, int page, bool login, bool high, uint32_t breaks, bool flood)
{
    hts_opt_t o = HTS_OPT_USUAL;
    o.page = (int8_t)page;
    o.login = login;
    o.high = high;
    o.breaks = (uint8_t)breaks;
    o.repeat = flood ? 1 : HTS_REPEAT;
    session_of(tag, r, &o, flood);
}

static void hts_sessions(void)
{
    hts_tag_t tag;
    hts_run_t r;

    for (uint32_t breaks = HTS_BREAK_LEAST; breaks <= HTS_BREAK_MOST; breaks++) {
        hts_tag_new(&tag);
        session(&tag, &r, 4, true, breaks & 1, breaks, false);
        CHECK(r.end == HTS_DONE && r.uid == tag.page[0] && r.config == tag.page[1] && r.data == tag.page[4] &&
                  r.config_right && r.data_right,
              "break %u: end %u", (unsigned)breaks, r.end);
        CHECK(tag.frames == 5, "%u frames", (unsigned)tag.frames);
    }
    hts_tag_new(&tag);
    tag.deaf_us = 15000; /* the receiver not yet there: the second request is the first heard */
    session(&tag, &r, 4, true, false, HTS_BREAK, false);
    CHECK(r.end == HTS_DONE && r.before == 1 && tag.frames == 6 && r.data == tag.page[4], "deaf: end %u, %u before", r.end,
          r.before);
    hts_tag_new(&tag);
    tag.deaf_us = 1000000;
    session(&tag, &r, 4, true, false, HTS_BREAK, false);
    CHECK(r.end == HTS_FAILED && r.before == HTS_REPEAT - 1 && tag.frames == HTS_REPEAT && !r.heard[HTS_SELECT].sent,
          "never heard");

    /* several pages on the real timing */
    hts_opt_t o = HTS_OPT_USUAL;
    o.page = 0;
    o.last = 63;
    o.login = true;
    hts_tag_new(&tag);
    CHECK(session_of(&tag, &r, &o, false) == 68 && r.end == HTS_DONE && r.at == 64 && r.words[4] == tag.page[4] &&
              r.words[43] == tag.page[43] && r.right[7] == 0xFF,
          "pages: end %u, %u done", r.end, r.at);

    hts_tag_new(&tag);
    session(&tag, &r, -1, false, false, HTS_BREAK, true);
    CHECK(r.end == HTS_FAILED && r.heard[HTS_UID].edges > 100 && !r.heard[HTS_SELECT].sent, "flood");

    /* switched off in the middle: nothing is sent afterwards */
    hts_begin(&r, &HTS_OPT_USUAL);
    plat_lf_hts(&r);
    alarm_now();
    plat_lf_off();
    CHECK(!plat_lf_hts_busy() && !plat_lf_busy(), "off");
    all_low("off in a session");
    plat_lf_on(125);
    alarm_now();
    CHECK(!plat_lf_busy() && TIM3->DIER == (TIM_DIER_CC2IE | TIM_DIER_UIE), "a session came back");
    plat_lf_off();
}

static bool pin_high(uint32_t n)
{
    return GPIOB->ODR >> n & 1u;
}

/* the times before the first frame, and the session that sends none */
static void hts_options(void)
{
    static uint16_t e[64];
    const uint32_t half = 336;
    hts_run_t r;

    for (uint32_t i = 0; i < 16; i++) {
        hts_opt_t o = HTS_OPT_USUAL;
        o.load = i & 1;
        o.high = i >> 1 & 1;
        o.warm = i >> 2 & 1;
        o.none = i >> 3 & 1;
        o.wait = (uint16_t)(i & 1 ? HTS_WAIT_MOST : HTS_WAIT_LEAST);
        hts_begin(&r, &o);
        late_changes = 0;
        plat_lf_hts(&r);
        CHECK(pin_high(4) == o.load && pin_high(3) == o.high && mode_of(GPIOB, 4) == PIN_OUT, "%u: pins", (unsigned)i);
        CHECK(TIM4->CR1 & TIM_CR1_CEN && TIM4->CCR3 == half, "carrier");
        uint32_t at = 0;
        if (o.warm) {
            /* 100 ms in two halves, 5 ms off, on again */
            CHECK(TIM3->DIER == TIM_DIER_CC1IE && TIM3->CCR1 == 50000, "warm: %u", (unsigned)TIM3->CCR1);
            alarm_now();
            CHECK(TIM3->CCR1 == (100000 & 0xFFFF) && TIM4->CCR3 == half, "warm, second half");
            alarm_now();
            at = 105000;
            CHECK(TIM4->CCR3 == 0 && TIM3->CCR1 == (at & 0xFFFF) && TIM3->DIER == TIM_DIER_CC1IE, "off for 5 ms");
            CHECK(pin_high(4) == o.load && pin_high(3) == o.high && !plat_lf_busy(), "pins while off");
            alarm_now();
            CHECK(TIM4->CCR3 == half, "on again");
        }
        if (o.none) {
            CHECK(TIM3->DIER == (TIM_DIER_CC1IE | TIM_DIER_CC2IE | TIM_DIER_UIE) && TIM3->CCR1 == 40000, "listening 40 ms: %u",
                  (unsigned)TIM3->CCR1);
            for (uint32_t k = 0; k < 40; k++)
                e[k] = (uint16_t)((k ? 256 : 1234) | (k & 1 ? 0 : LF_HIGH));
            hear(e, 40);
            alarm_now();
            CHECK(!plat_lf_hts_busy() && !plat_lf_busy() && r.heard[0].sent && r.heard[0].edges == 40 &&
                      r.heard[0].first == 1234 && r.heard[0].raw[0] == 256,
                  "%u: heard %u, first %u", (unsigned)i, r.heard[0].edges, r.heard[0].first);
        } else {
            CHECK(TIM3->DIER == TIM_DIER_CC1IE && TIM3->CCR1 == ((at + o.wait * 8u) & 0xFFFF), "wait %u: %u", o.wait,
                  (unsigned)TIM3->CCR1);
            alarm_now();
            CHECK(plat_lf_busy(), "first frame");
        }
        plat_lf_off();
        all_low("options");
        CHECK(!late_changes, "%u: PB3 or PB4 changed under the carrier", (unsigned)i);
    }
}

/* stopped after so many interrupts, each segment and each time; false once the session is over
 * before that */
static bool abort_after(const hts_opt_t *o, uint32_t interrupts)
{
    static uint16_t e[4096];
    static uint32_t us[200];
    uint32_t n = 0, i;
    hts_tag_t tag;
    hts_run_t r;

    hts_tag_new(&tag);
    hts_begin(&r, o);
    late_changes = 0;
    plat_lf_hts(&r);
    for (i = 0; i < interrupts && plat_lf_hts_busy(); i++) {
        if (plat_lf_busy()) {
            uint32_t next = TIM3->ARR + 1u;
            TIM3->SR = TIM_SR_UIF;
            TIM3_IRQHandler();
            if (plat_lf_busy())
                us[n++] = next;
            continue;
        }
        if (n) { /* the answer to the frame that went out */
            uint32_t on[64], off[64], bits = 0;
            for (uint32_t k = 1; k + 1 < n; k += 2, bits++) {
                on[bits] = us[k];
                off[bits] = us[k + 1];
            }
            tag.deaf_us = tag.frames ? 0 : 1000000; /* the first request is not heard */
            hear(e, hts_tag_frame(&tag, on, off, bits, e, 4096));
            n = 0;
        }
        alarm_now();
        if (plat_lf_busy()) {
            us[0] = fake_tim3_latched + 1;
            n = 1;
        }
    }
    bool stopped = plat_lf_hts_busy();
    if (!stopped)
        CHECK(o->none || r.end == HTS_DONE, "end %u", r.end);
    plat_lf_off();
    CHECK(!plat_lf_hts_busy() && !plat_lf_busy() && !(TIM4->CR1 & TIM_CR1_CEN), "after %u: still busy", (unsigned)i);
    all_low("abort");
    alarm_now(); /* what was pending does nothing */
    TIM3->SR = TIM_SR_UIF;
    TIM3_IRQHandler();
    all_low("after an abort");
    CHECK(!late_changes, "after %u: PB3 or PB4 changed under the carrier", (unsigned)i);
    return stopped;
}

static void hts_aborts(void)
{
    hts_opt_t o = HTS_OPT_USUAL;
    uint32_t k;

    o.page = 4;
    o.login = o.load = o.warm = o.high = true;
    for (k = 0; k < 2000 && abort_after(&o, k); k++) {
    }
    CHECK(k > 250 && k < 2000, "%u interrupts", (unsigned)k);
    o = HTS_OPT_USUAL;
    o.load = o.warm = o.none = true;
    for (k = 0; k < 20 && abort_after(&o, k); k++) {
    }
    CHECK(k == 4, "none: %u interrupts", (unsigned)k);
}

static uint32_t write_khz = 125;

/* a session of hts_write_t on the real player; at interrupt `meddle`, all that could switch the
 * carrier is tried. Returns the interrupts it took */
static uint32_t write_session(hts_tag_t *tag, hts_write_t *w, bool write, uint32_t meddle)
{
    static uint16_t e[4096];
    static uint32_t us[200];
    static sim_wave_t wave;
    static const uint8_t id[EM4100_ID] = {1, 2, 3, 4, 5};
    uint32_t n = 0, i, at_us = 0;

    CHECK(sim_em4100(&wave, id, 64, 125), "wave");
    hts_tag_field(tag);
    hts_write_begin(w, write, false);
    w->khz = (uint16_t)write_khz;
    late_changes = 0;
    plat_lf_hts_write(w);
    CHECK(plat_lf_hts_busy() && plat_lf_held() == write && TIM4->CCR3 == (TIM4->ARR + 1u) / 2u &&
              !(GPIOB->ODR >> 3 & 1u),
          "start");
    CHECK(TIM3->DIER == TIM_DIER_CC1IE && TIM3->CCR1 == hts_carrier_wait(write_khz) * 1000u / write_khz, "wait");
    for (i = 0; i < 3000 && plat_lf_hts_busy(); i++) {
        if (i == meddle) {
            uint32_t arr = TIM3->ARR, dier = TIM3->DIER, ccr1 = TIM3->CCR1;
            plat_lf_off();
            if (!write)
                break;
            plat_lf_on(134);
            plat_sim_start(&wave, true, 125);
            plat_lf_hts_write(w);
            plat_sim_stop();
            CHECK(!plat_lf_read(0, 0), "a T5577 read in a session");
            CHECK(plat_lf_held() && plat_lf_hts_busy() && (TIM4->CR1 & TIM_CR1_CEN) && TIM4->ARR == 671 &&
                      TIM3->ARR == arr && TIM3->DIER == dier && TIM3->CCR1 == ccr1 && fake_tim3_enabled &&
                      mode_of(GPIOB, 4) == PIN_OUT,
                  "at %u: not held", (unsigned)i);
        }
        if (plat_lf_busy()) {
            uint32_t next = TIM3->ARR + 1u;
            TIM3->SR = TIM_SR_UIF;
            TIM3_IRQHandler();
            if (plat_lf_busy())
                us[n++] = next;
            continue;
        }
        if (n) {
            uint32_t on[64], off[64], bits = 0;
            for (uint32_t k = 1; k + 1 < n; k += 2, bits++) {
                on[bits] = us[k];
                off[bits] = us[k + 1];
            }
            /* the model counts in periods of 8 us, and answers as much sooner as the carrier is faster */
            for (uint32_t k = 0; write_khz != 125 && k < bits; k++) {
                bool one_bit = (on[k] + off[k]) * write_khz > 23000u;
                off[k] = 64;
                on[k] = (one_bit ? 28u : 20u) * 8u - 64u;
            }
            uint32_t edges = hts_tag_frame(tag, on, off, bits, e, 4096);
            for (uint32_t k = 0, was = 0, sum = 0; write_khz != 125 && k < edges; k++) {
                sum += e[k] & ~LF_HIGH;
                uint32_t at = sum > 26u ? (sum - 26u) * 125u / write_khz + 26u : sum;
                e[k] = (uint16_t)((at - was) | (e[k] & LF_HIGH));
                was = at;
            }
            hear(e, edges);
            /* after the data of a page the field has to last */
            if (tag->programmed && w->step == HTW_DATA)
                CHECK(TIM3->CCR1 >= 6000 && TIM4->CCR3 == (TIM4->ARR + 1u) / 2u, "data: %u us", (unsigned)TIM3->CCR1);
            n = 0;
        }
        alarm_now();
        if (plat_lf_busy()) {
            us[0] = fake_tim3_latched + 1;
            n = 1;
        }
    }
    (void)at_us;
    if (!write && i == meddle) {
        all_low("a look aborted");
    } else {
        /* over: the carrier is off by the interrupt, the pins are the loop's */
        CHECK(!plat_lf_hts_busy() && !plat_lf_held() && TIM4->CCR3 == 0 && !TIM3->DIER, "end %u", w->end);
        plat_lf_off();
        all_low("writing session");
    }
    CHECK(!late_changes, "PB3 or PB4");
    return i;
}

static void hts_writes(void)
{
    static const uint8_t id[EM4100_ID] = {0x12, 0x34, 0x56, 0x78, 0x90};
    const uint64_t frame = em4100_frame(id);
    hts_tag_t tag;
    hts_write_t w;
    uint32_t all;

    hts_tag_new(&tag);
    write_session(&tag, &w, false, ~0u);
    CHECK(w.end == HTW_DONE && w.proof == HTS_PROOF_K8678 && !tag.programmed && !tag.wrong, "look: %u", w.end);
    for (uint32_t k = 0; k < 40; k += 3) {
        hts_tag_new(&tag);
        write_session(&tag, &w, false, k);
    }

    CHECK(hts_lock_open(tag.page[0], tag.page[1], tag.page[43], (uint32_t)(frame >> 32), (uint32_t)frame, 125), "lock");
    hts_tag_new(&tag);
    tag.may_write = true;
    all = write_session(&tag, &w, true, ~0u);
    CHECK(w.end == HTW_DONE && tag.programmed == 2 && !tag.wrong && tag.page[4] == (uint32_t)(frame >> 32) &&
              tag.page[5] == (uint32_t)frame,
          "written: end %u, %u pages, %u wrong", w.end, (unsigned)tag.programmed, (unsigned)tag.wrong);
    for (uint32_t k = 0; k < all; k++) {
        hts_tag_new(&tag);
        tag.may_write = true;
        write_session(&tag, &w, true, k);
        CHECK(w.end == HTW_DONE && tag.programmed == 2 && !tag.wrong, "meddled at %u: end %u", (unsigned)k, w.end);
    }

    /* killed: off at once */
    hts_tag_new(&tag);
    hts_write_begin(&w, true, false);
    plat_lf_hts_write(&w);
    alarm_now();
    plat_lf_kill();
    CHECK(!plat_lf_held() && !plat_lf_hts_busy(), "killed");
    all_low("killed");

    static const uint16_t far[] = {175, 250, 300, 375, 500};
    for (uint32_t k = 0; k < 5; k++) {
        write_khz = far[k];
        hts_tag_new(&tag);
        tag.may_write = true;
        uint32_t proof = hts_blind(far[k]) ? 0 : tag.page[43]; /* blind: none is read */
        CHECK(hts_lock_open(tag.page[0], tag.page[1], proof, (uint32_t)(frame >> 32), (uint32_t)frame, far[k]),
              "lock");
        write_session(&tag, &w, true, ~0u);
        CHECK(w.end == HTW_DONE && tag.programmed == 2 && !tag.wrong, "%u kHz: end %u, %u pages, %u wrong", far[k],
              w.end, (unsigned)tag.programmed, (unsigned)tag.wrong);
    }
    write_khz = 125;
    hts_lock_close();
}

/* ---- imitating NSC (nsck.md 6.1) ---- */

/* what nsc.c also needs, never called here */
void plat_nsc_capture(uint16_t *at, uint32_t n) { (void)at, (void)n; }
uint32_t plat_nsc_captured(void) { return 0; }
void plat_nsc_stop(void) {}
void fm_power(uint32_t r, bool on) { (void)r, (void)on; }
fm_boot_t fm_boot_step(uint32_t r, uint32_t now, uint32_t on_ms, uint8_t *version) { (void)r, (void)now, (void)on_ms, (void)version; return FM_ABSENT; }
void fm_config_212(uint32_t r) { (void)r; }
void iso_find_begin(iso_find_t *f, uint32_t r, bool all) { (void)f, (void)r, (void)all; }
iso_found_t iso_find_step(iso_find_t *f) { (void)f; return ISO_NONE; }
void iso_halt(uint32_t r) { (void)r; }
void iso_rats(uint32_t r, iso_rats_t *a) { (void)r, (void)a; }
int nt_field_step(nt_field_t *f, uint32_t now_ms, uint32_t r, const iso_id_t *id)
{
    (void)f, (void)now_ms, (void)r, (void)id;
    return 0;
}

#define TOGGLES 2600u /* more than two loads of the FIFO */

static uint32_t agains, running_agains;

static void nsc_refill(void)
{
    agains++;
    running_agains += TIM3->CR1 & TIM_CR1_CEN;
}

/* PC9 turns over at CCR4; the interrupt `late` ticks after */
static void nsc_toggle(uint32_t late)
{
    match = now + (uint16_t)(TIM3->CCR4 - (uint16_t)now);
    now = match + late;
    TIM3->CNT = (uint16_t)now;
    TIM3->SR = TIM_SR_CC4IF;
    TIM3_IRQHandler();
}

static void nsc_off(const char *what)
{
    CHECK(mode_of(GPIOC, 9) == PIN_OUT && !(GPIOC->ODR >> 9 & 1u) && !TIM3->CCMR2, "%s: PC9", what);
    CHECK(!(TIM3->CR1 & TIM_CR1_CEN) && !TIM3->DIER && !TIM3->CCER && !fake_tim3_enabled, "%s: timer", what);
}

static void nsc_sends(void)
{
    /* nsck.md section 6: ID, long and short distances of a frame */
    static const struct {
        uint8_t id[NSC_ID];
        uint32_t longs, shorts;
    } cases[] = {
        {{0x58, 0, 0, 0, 0}, 22, 84},
        {{0x12, 0x34, 0x56, 0x78, 0x90}, 38, 52},
        {{0x00, 0xA5, 0xF0, 0x0F, 0xC3}, 26, 76},
        {{0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 18, 92},
        {{0, 0, 0, 0, 0}, 16, 96},
    };
    static uint16_t at[TOGGLES];
    uint8_t frame[NSC_FRAME], heard[NSC_FRAME], d[NSC_WAVE_MOST];
    uint32_t frames, late;

    for (uint32_t k = 0; k < sizeof cases / sizeof cases[0]; k++) {
        nsc_frame(cases[k].id, frame);
        uint32_t n = nsc_wave(frame, d), longs = 0, shorts = 0, total = 0;
        for (uint32_t i = 0; i < n; i++) {
            longs += d[i] == 2 * NSC_Q;
            shorts += d[i] == NSC_Q;
            total += d[i];
        }
        CHECK(longs == cases[k].longs && shorts == cases[k].shorts && total == 128 * NSC_Q, "case %u: %u long, %u short",
              (unsigned)(k + 1), (unsigned)longs, (unsigned)shorts);

        bool high = k != 1;
        plat_lf_on(125);
        agains = running_agains = 0;
        plat_nsc_sim_start(d, n, high, nsc_refill);
        CHECK(!(TIM4->CR1 & TIM_CR1_CEN) && !switches(), "case %u: own carrier", (unsigned)(k + 1));
        CHECK(mode_of(GPIOC, 9) == PIN_AF && (GPIOC->AFR[1] >> 4 & 15u) == 2 && nsc_level == high, "PC9");
        CHECK((TIM3->CCMR2 >> TIM_CCMR2_OC4M_Pos & 7u) == 3 && !(TIM3->CCMR2 & (1u << 11)) &&
                  TIM3->CCER == TIM_CCER_CC4E && TIM3->PSC == 1 && TIM3->ARR == 0xFFFF && TIM3->CCR4 == 10 &&
                  (TIM3->CR1 & TIM_CR1_CEN) && TIM3->DIER == TIM_DIER_CC4IE && fake_tim3_enabled,
              "case %u: timer", (unsigned)(k + 1));
        now = match = 0;
        uint32_t wrong = 0;
        for (uint32_t e = 0; e < TOGGLES; e++) {
            uint64_t before = match;
            nsc_toggle(e % 7 ? e % 11 : NSC_Q - 1);
            wrong += e && match - before != d[(e - 1) % n];
            at[e] = (uint16_t)(2 * match); /* as PA8 counts, 84 MHz */
        }
        CHECK(!wrong, "case %u: %u distances wrong", (unsigned)(k + 1), (unsigned)wrong);
        /* from anywhere, across the seam and the refill */
        for (uint32_t from = 0; from + 300 <= TOGGLES; from += 97) {
            memset(heard, 0, sizeof heard);
            CHECK(nsc_decode(at + from, 300, heard) && !memcmp(heard, frame, NSC_FRAME), "case %u: decode at %u",
                  (unsigned)(k + 1), (unsigned)from);
        }
        plat_sim_counts(&frames, &late);
        CHECK(frames == TOGGLES / n && !late, "case %u: %u frames, %u late", (unsigned)(k + 1), (unsigned)frames,
              (unsigned)late);
        CHECK(agains == frames / 9 && !running_agains, "case %u: %u refills", (unsigned)(k + 1), (unsigned)agains);

        nsc_toggle(2 * NSC_Q + 1);
        plat_sim_counts(&frames, &late);
        CHECK(late == 1 && (uint16_t)(TIM3->CCR4 - TIM3->CNT) > 0 && (uint16_t)(TIM3->CCR4 - TIM3->CNT) < 200,
              "missed change");

        plat_sim_stop();
        nsc_off("stop");
        CHECK(!(GPIOA->MODER >> 16 & 3u) && !(GPIOA->AFR[1] & 15u), "PA8 touched");
    }
    plat_nsc_sim_start(d, 1, true, nsc_refill);
    plat_lf_off();
    nsc_off("plat_lf_off");
}

/* ---- acting as a 13.56 MHz card: compare 1 at 1 MHz, a tick each ---- */

static uint32_t hf_ticks;

static void hf_count(void)
{
    hf_ticks++;
}

static void hf_compare(uint16_t cnt)
{
    TIM3->CNT = cnt;
    TIM3->SR = TIM_SR_CC1IF;
    TIM3_IRQHandler();
}

static void hf_tick_runs(void)
{
    plat_lf_on(125);
    hf_ticks = 0;
    plat_hf_tick_start(20, hf_count);
    CHECK(!(TIM4->CR1 & TIM_CR1_CEN) && !switches(), "own carrier");
    CHECK(TIM3->PSC == 83 && TIM3->ARR == 0xFFFF && TIM3->CCR1 == 20 && !TIM3->CCER && !TIM3->CCMR1 &&
              TIM3->DIER == TIM_DIER_CC1IE && (TIM3->CR1 & TIM_CR1_CEN) && fake_tim3_enabled,
          "timer");
    hf_compare(21);
    CHECK(hf_ticks == 1 && TIM3->CCR1 == 40, "next %u", (unsigned)TIM3->CCR1);
    hf_compare(45);
    CHECK(hf_ticks == 2 && TIM3->CCR1 == 60, "from the compare, not from now: %u", (unsigned)TIM3->CCR1);
    hf_compare(75);
    CHECK(hf_ticks == 3 && TIM3->CCR1 == 80, "a late interrupt keeps the grid: %u", (unsigned)TIM3->CCR1);
    hf_compare(105); /* 100 passed already */
    CHECK(hf_ticks == 4 && TIM3->CCR1 == 107, "late: %u", (unsigned)TIM3->CCR1);
    TIM3->CCR1 = 0xFFF0;
    hf_compare(0xFFF1);
    CHECK(TIM3->CCR1 == 0x0004, "across the wrap: %u", (unsigned)TIM3->CCR1);
    TIM3->CNT = 1234;
    CHECK(plat_hf_us() == 1234, "us");
    plat_sim_stop();
    CHECK(!(TIM3->CR1 & TIM_CR1_CEN) && !TIM3->DIER && !fake_tim3_enabled, "stop");
    hf_compare(4);
    CHECK(hf_ticks == 5 && TIM3->CCR1 == 0x0004, "a tick after the stop");

    plat_hf_tick_start(20, hf_count);
    plat_lf_on(125); /* the carrier ends it first */
    hf_compare(4);
    CHECK(hf_ticks == 5 && TIM3->PSC == 83 && (TIM4->CR1 & TIM_CR1_CEN), "carrier after");
    plat_lf_off();
    all_low("after the card");
}

int main(void)
{
    static const uint8_t id[EM4100_ID] = {0x12, 0x34, 0x56, 0x78, 0x90};
    static const struct {
        uint32_t khz, switches;
    } all[] = {{125, 31}, {175, 17}, {250, 2}, {300, 12}, {375, 4}, {500, 8}};
    sim_wave_t w;

    rf_hw_init();
    CHECK(fake_tim3_priority == 0, "priority %d", fake_tim3_priority);
    for (uint32_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        CHECK(sim_em4100(&w, id, 64, all[i].khz), "refused");
        run(&w, i % 2 == 0, all[i].khz, all[i].switches);
    }
    sim_fdxb(&w, 123456789012ull | 999ull << 38 | 1ull << 63, 0);
    run(&w, true, SIM_FDXB_KHZ, 27);
    run(&w, false, SIM_FDXB_KHZ, 27);

    /* HID: a change every 32 or 40 us */
    sim_hid(&w, 0x02006EC0C86ull);
    CHECK(sim_distance(&w, 0) == 1344, "32 us");
    run(&w, true, 125, 31);
    run(&w, false, 125, 31);

    /* the own carrier: PB3 high below 500 kHz, PB4 high at 134.2 only */
    static const struct {
        uint32_t khz, reload, compare, switches;
        bool pb3, pb4;
    } own[] = {
        {125, 671, 336, 31, true, false},  {134, 625, 313, 27, true, true},   {175, 479, 240, 17, true, false},
        {250, 335, 168, 2, true, false},   {300, 279, 140, 28, true, false},  {375, 223, 112, 4, true, false},
        {500, 167, 84, 8, false, false},   {125 | LF_PB3_LOW, 671, 336, 31, false, false},
    };
    for (uint32_t i = 0; i < sizeof own / sizeof own[0]; i++) {
        /* after the one that sets both pins */
        plat_lf_on(134);
        plat_lf_off();
        plat_lf_on(own[i].khz);
        CHECK(TIM4->ARR == own[i].reload && TIM4->CCR3 == own[i].compare && switches() == own[i].switches &&
                  (TIM4->CR1 & TIM_CR1_CEN),
              "%u: carrier", (unsigned)own[i].khz);
        CHECK((GPIOB->ODR >> 3 & 1u) == own[i].pb3, "%u: PB3", (unsigned)own[i].khz);
        CHECK((GPIOB->ODR >> 4 & 1u) == own[i].pb4 && mode_of(GPIOB, 4) == PIN_OUT, "%u: PB4", (unsigned)own[i].khz);
        plat_lf_off();
        all_low("own carrier");
    }

    /* from the reader's carrier, and switched off by what ends the carrier */
    plat_lf_on(125);
    plat_sim_start(&w, true, SIM_FDXB_KHZ);
    CHECK(!(TIM4->CR1 & TIM_CR1_CEN) && mode_of(GPIOB, 8) == PIN_OUT, "carrier left on");
    plat_lf_off();
    all_low("plat_lf_off");

    t55_frames();
    long_gaps();
    carrier_over_sim();
    nsc_sends();
    em4305_frames();
    hts_sessions();
    hts_options();
    hts_aborts();
    hts_writes();
    hf_tick_runs();

    printf("  simulate, the timer: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}
