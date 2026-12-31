/* SPDX-License-Identifier: MIT */
/* Wiring: docs/spec/board.md. Carrier: TIM4_CH3 on PB8. Edges: TIM3_CH2 on PB5, by interrupt.
 * Acting as a tag: TIM3_CH1 on PB4, compare by compare. Imitating NSC: TIM3_CH4 on PC9, the same.
 * Acting as a 13.56 MHz card: TIM3 at 1 MHz, compare 1 without a pin. */
#include "rf_hw.h"

#include <stddef.h>

#include "board_hw.h"
#include "id82.h"
#include "plat.h"
#include "t5577.h"

#define SPI_SPIN   10000u /* loops; a byte takes 1.5 us */
#define SPI_BR     2u     /* APB1 42 MHz / 8 = 5.25 MHz */
#define EDGES      1024u  /* 66 ms at the fastest rate */
#define FILTER     15u    /* 8 samples at 84 MHz / 32: 3 us */
#define LATE_TICKS 84u    /* 2 us: a missed edge follows this soon */
#define OC1_LOW    (4u << TIM_CCMR1_OC1M_Pos) /* forced inactive */
#define OC1_HIGH   (5u << TIM_CCMR1_OC1M_Pos) /* forced active */
#define OC1_TOGGLE (3u << TIM_CCMR1_OC1M_Pos)
#define OC4_LOW    (4u << TIM_CCMR2_OC4M_Pos)
#define OC4_HIGH   (5u << TIM_CCMR2_OC4M_Pos)
#define OC4_TOGGLE (3u << TIM_CCMR2_OC4M_Pos)
#define NSC_REPEATS 8u /* nsck.md 6.1: 9 passes to the FIFO's 8 frames */

static const struct {
    GPIO_TypeDef *cs_port, *npd_port;
    uint8_t cs, npd;
} reader_pins[2] = {{GPIOB, GPIOB, 10, 2}, {GPIOA, GPIOA, 2, 3}};

/* antenna tuning: PA15, PC10, PC11, PC12, PD2 */
static void tune(bool a15, bool c10, bool c11, bool c12, bool d2)
{
    pin_write(GPIOA, 15, a15);
    pin_write(GPIOC, 10, c10);
    pin_write(GPIOC, 11, c11);
    pin_write(GPIOC, 12, c12);
    pin_write(GPIOD, 2, d2);
}

static volatile uint16_t edge[EDGES];
static volatile uint32_t head, tail;
static volatile bool full;
static uint16_t last_capture;
static uint8_t wraps;       /* of TIM3 since it, at most 2 */
static uint32_t carrier_khz; /* 0: off */

/* a command under way: TIM3 times the segments, the carrier's compare makes the gaps */
static struct {
    lf_frame_t frame;
    lf_timing_t t;
    uint32_t i, n; /* segment, and how many */
    volatile bool busy;
} cmd;

/* a session with a K8678 (hitags.h): between frames TIM3 counts from the end of the last one,
 * or from the carrier coming on, and its compare 1 ends the time */
static struct {
    hts_run_t *volatile run; /* to measure; NULL: none */
    hts_write_t *volatile write; /* to look or to write; NULL: none */
    volatile bool held;      /* it may write: the field stays */
    uint32_t listen;         /* after the frame going out */
    uint8_t phase;           /* what compare 1 ends: HTS_WARM_1 ... */
} hts;
/* HTS_WARM_1, _2: the two halves of the warm time, more than the timer's range */
enum { HTS_WARM_1, HTS_WARM_2, HTS_OFF, HTS_BEFORE, HTS_LISTEN };
static bool loaded; /* PB4 high beside the own carrier */

/* a frame being sent */
static struct {
    const sim_wave_t *w;
    uint32_t i; /* distance under way */
    volatile uint32_t frames, late;
    volatile bool on;
} sim;

/* an NSC frame going out; counted in sim */
static struct {
    const uint8_t *d;
    uint32_t n, i, left; /* distances, the one under way, passes before again() */
    void (*again)(void);
    volatile bool on;
} nsc;

/* acting as a 13.56 MHz card */
static struct {
    void (*tick)(void);
    uint16_t every;
    volatile bool on;
} hf;

void rf_hw_init(void)
{
    RCC->APB1ENR |= RCC_APB1ENR_SPI2EN | RCC_APB1ENR_TIM3EN | RCC_APB1ENR_TIM4EN;
    (void)RCC->APB1ENR;

    GPIOB->AFR[1] = (GPIOB->AFR[1] & ~0xFFF00000u) | 0x55500000u; /* PB13..15 AF5 */
    pin_setup(GPIOB, 13, PIN_AF, PULL_NONE, 2);
    pin_setup(GPIOB, 14, PIN_AF, PULL_UP, 0); /* a missing chip reads FF */
    pin_setup(GPIOB, 15, PIN_AF, PULL_NONE, 2);
    SPI2->CR1 = SPI_CR1_MSTR | SPI_CR1_SSM | SPI_CR1_SSI | (SPI_BR << SPI_CR1_BR_Pos);
    SPI2->CR1 |= SPI_CR1_SPE;

    pin_write(GPIOB, 4, false);
    pin_setup(GPIOB, 4, PIN_OUT, PULL_NONE, 0);
    pin_setup(GPIOB, 5, PIN_IN, PULL_NONE, 0);

    NVIC_SetPriority(OTG_FS_IRQn, 1); /* the capture goes first */
    NVIC_SetPriority(TIM3_IRQn, 0);
}

/* ---- readers ---- */

void plat_rf_npd(uint32_t reader, bool high)
{
    pin_write(reader_pins[reader].npd_port, reader_pins[reader].npd, high);
}

void plat_rf_spi(uint32_t reader, const uint8_t *tx, uint8_t *rx, uint32_t n)
{
    pin_write(reader_pins[reader].cs_port, reader_pins[reader].cs, false);
    for (uint32_t i = 0; i < n; i++) {
        for (uint32_t s = 0; s < SPI_SPIN && !(SPI2->SR & SPI_SR_TXE); s++) {
        }
        SPI2->DR = tx[i];
        for (uint32_t s = 0; s < SPI_SPIN && !(SPI2->SR & SPI_SR_RXNE); s++) {
        }
        rx[i] = (uint8_t)SPI2->DR;
    }
    for (uint32_t s = 0; s < SPI_SPIN && (SPI2->SR & SPI_SR_BSY); s++) {
    }
    pin_write(reader_pins[reader].cs_port, reader_pins[reader].cs, true);
}

/* ---- 125 kHz ---- */

static void push(uint16_t e)
{
    uint32_t next = (head + 1) % EDGES;

    if (next == tail) { /* stop until the loop has caught up */
        full = true;
        TIM3->DIER &= ~TIM_DIER_CC2IE;
        return;
    }
    edge[head] = e;
    head = next;
}

/* TIM3 as the capture of both edges on PB5, its count from 0 */
static void capture_start(void)
{
    head = tail = 0;
    full = false;
    last_capture = 0;
    wraps = 0;
    TIM3->CR1 = 0;
    TIM3->DIER = 0;
    TIM3->PSC = 83; /* 1 us */
    TIM3->ARR = 0xFFFF;
    TIM3->CCMR1 = TIM_CCMR1_CC2S_0 | (FILTER << TIM_CCMR1_IC2F_Pos);
    TIM3->CCER = TIM_CCER_CC2E | TIM_CCER_CC2P | TIM_CCER_CC2NP; /* both edges */
    TIM3->EGR = TIM_EGR_UG;
    TIM3->SR = 0;
    TIM3->DIER = TIM_DIER_CC2IE | TIM_DIER_UIE; /* the update counts long gaps */
    TIM3->CR1 = TIM_CR1_CEN;
}

/* compare 1 at this count */
static void alarm_at(uint32_t us)
{
    TIM3->CCR1 = us;
    TIM3->SR = ~TIM_SR_CC1IF;
    TIM3->DIER |= TIM_DIER_CC1IE;
}

/* the next segment has begun; even ones are gaps, PB8 low */
static void command_step(void)
{
    TIM3->SR = ~TIM_SR_UIF;
    uint32_t i = ++cmd.i;
    TIM4->CCR3 = i < cmd.n && !(i & 1) ? 0 : (TIM4->ARR + 1u) / 2u; /* taken over at the carrier's next period */
    if (i + 1 < cmd.n) {
        TIM3->ARR = lf_segment_us(&cmd.frame, &cmd.t, i + 1) - 1u; /* preloaded: for the segment after */
    } else if (i == cmd.n) {
        cmd.busy = false;
        capture_start(); /* time zero: the end of the command */
        if (hts.run || hts.write)
            alarm_at(hts.listen);
    }
}

/* sends cmd.frame */
static void command_start(void)
{
    NVIC_DisableIRQ(TIM3_IRQn);
    TIM3->DIER = 0;
    TIM3->CR1 = 0;
    TIM3->CCER = 0;
    head = tail = 0;
    full = false;
    cmd.i = 0;
    cmd.busy = true;
    TIM3->PSC = 83;
    cmd.n = lf_segments(&cmd.frame);
    TIM3->ARR = lf_segment_us(&cmd.frame, &cmd.t, 0) - 1u;
    TIM3->CR1 = TIM_CR1_ARPE;
    TIM3->EGR = TIM_EGR_UG;
    TIM3->ARR = lf_segment_us(&cmd.frame, &cmd.t, 1) - 1u;
    TIM3->SR = 0;
    TIM3->DIER = TIM_DIER_UIE;

    /* begin just after a period of the carrier: every later change falls at the same place in one */
    TIM4->SR = ~TIM_SR_UIF;
    for (uint32_t n = 0; n < SPI_SPIN && !(TIM4->SR & TIM_SR_UIF); n++) {
    }
    TIM4->CCR3 = 0;
    TIM3->CR1 = TIM_CR1_ARPE | TIM_CR1_CEN;
    NVIC_ClearPendingIRQ(TIM3_IRQn);
    NVIC_EnableIRQ(TIM3_IRQn);
}

static bool command_free(void)
{
    return carrier_khz == 125 && !cmd.busy && !hts.run && !hts.write;
}

bool plat_lf_id82(id82_op_t op)
{
    if (!command_free() || !id82_frame(op, &cmd.frame))
        return false;
    cmd.t = (lf_timing_t){ID82_BREAK_US, ID82_BREAK_US, ID82_ZERO_US, ID82_ONE_US};
    /* TIM3 counts us from the carrier coming on */
    for (uint32_t n = 0; op <= ID82_LOGIN_1 && n < 100u * ID82_WARM_US && TIM3->CNT < ID82_WARM_US; n++) {
    }
    command_start();
    return true;
}

bool plat_lf_em4305(const em4305_cmd_t *c)
{
    if (!command_free() || !em4305_frame(c, &cmd.frame))
        return false;
    cmd.t = em4305_timing(c->lead);
    command_start();
    return true;
}

static void t55_start(void)
{
    cmd.t = (lf_timing_t){T55_START_GAP_US, T55_GAP_US, T55_ZERO_US, T55_ONE_US};
    command_start();
}

bool plat_lf_read(uint32_t page, uint32_t block)
{
    if (!command_free() || !t55_read_frame(page, block, &cmd.frame))
        return false;
    t55_start();
    return true;
}

bool plat_lf_write(uint32_t block, uint32_t data, const uint32_t *password)
{
    if (!command_free() || !t55_write_frame(block, data, password, &cmd.frame))
        return false;
    t55_start();
    return true;
}

bool plat_lf_busy(void)
{
    return cmd.busy;
}

/* from the interrupt: the next frame of the session, or its end */
static void hts_send(void)
{
    hts_run_t *r = hts.run;
    hts_write_t *w = hts.write;

    if (w) {
        if (!hts_write_next(w, &cmd.frame, &hts.listen)) {
            /* every such session ends with the field off. Only the timers from here: the pins
             * are the main loop's, with plat_lf_off() */
            TIM4->CCR3 = 0;
            TIM3->DIER = 0;
            hts.write = NULL;
            hts.held = false;
            return;
        }
        hts_carrier_timing(w->khz, HTS_BREAK, &cmd.t);
    } else {
        if (!hts_next(r, &cmd.frame, &hts.listen)) {
            TIM3->DIER = 0;
            hts.run = NULL;
            return;
        }
        hts_carrier_timing(r->opt.khz, r->opt.breaks, &cmd.t);
    }
    command_start();
}

/* compare 1 so long after the last one */
static void alarm_after(uint32_t us)
{
    alarm_at((uint16_t)(TIM3->CCR1 + us));
}

/* a time of the session is over */
static void hts_alarm(void)
{
    hts_run_t *r = hts.run;

    TIM3->DIER = 0;
    TIM3->SR = ~TIM_SR_CC1IF;
    switch (hts.phase) {
    case HTS_WARM_1:
        hts.phase = HTS_WARM_2;
        alarm_after(HTS_WARM_US / 2);
        break;
    case HTS_WARM_2:
        TIM4->CCR3 = 0; /* off as in a break: switches, PB3 and PB4 stay */
        hts.phase = HTS_OFF;
        alarm_after(HTS_GAP_US);
        break;
    case HTS_OFF:
        TIM4->CCR3 = (TIM4->ARR + 1u) / 2u;
        if (r->opt.none) {
            capture_start(); /* time zero: the carrier on again */
            hts.phase = HTS_LISTEN;
            alarm_at(HTS_NONE_US);
        } else {
            hts.phase = HTS_BEFORE;
            alarm_after(r->opt.wait * 1000u / r->opt.khz);
        }
        break;
    case HTS_BEFORE:
        hts.phase = HTS_LISTEN;
        hts_send();
        break;
    default: /* the ring was started anew at time zero and nobody drains it */
        if (hts.write)
            hts_write_answer(hts.write, edge, head);
        else
            hts_answer(r, edge, head);
        hts_send();
    }
}

/* the pin has just changed by itself: when it changes next */
static void sim_edge(void)
{
    if (!(TIM3->SR & TIM_SR_CC1IF))
        return;
    TIM3->SR = ~TIM_SR_CC1IF;
    uint16_t at = (uint16_t)TIM3->CCR1;
    if (++sim.i >= sim.w->n) {
        sim.i = 0;
        sim.frames++;
    }
    uint32_t d = sim_distance(sim.w, sim.i);
    TIM3->CCR1 = (uint16_t)(at + d); /* from the edge, not from now */
    if ((uint16_t)(TIM3->CNT - at) >= d && !(TIM3->SR & TIM_SR_CC1IF)) {
        sim.late++; /* passed already: at once, or the timer goes round first */
        TIM3->CCR1 = (uint16_t)(TIM3->CNT + LATE_TICKS);
    }
}

/* as sim_edge(), but 99 ticks apart: kept short */
static void nsc_edge(void)
{
    TIM3->SR = ~TIM_SR_CC4IF;
    uint16_t at = (uint16_t)TIM3->CCR4;
    uint32_t d = nsc.d[nsc.i];

    TIM3->CCR4 = (uint16_t)(at + d);
    if ((uint16_t)(TIM3->CNT - at) >= d && !(TIM3->SR & TIM_SR_CC4IF)) {
        sim.late++;
        TIM3->CCR4 = (uint16_t)(TIM3->CNT + LATE_TICKS);
    }
    if (++nsc.i < nsc.n)
        return;
    nsc.i = 0;
    sim.frames++;
    if (nsc.left) {
        nsc.left--;
        return;
    }
    TIM3->CR1 = 0;
    nsc.again();
    nsc.left = NSC_REPEATS;
    TIM3->CR1 = TIM_CR1_CEN;
}

/* the next compare from the last one; one that passed already comes at once */
static void hf_tick(void)
{
    uint16_t next = (uint16_t)(TIM3->CCR1 + hf.every), ahead = (uint16_t)(next - TIM3->CNT);

    TIM3->SR = ~TIM_SR_CC1IF;
    TIM3->CCR1 = !ahead || ahead > hf.every ? (uint16_t)(TIM3->CNT + 2u) : next;
    hf.tick();
}

void TIM3_IRQHandler(void)
{
    if (hf.on) {
        hf_tick();
        return;
    }
    if (nsc.on) {
        nsc_edge();
        return;
    }
    if (sim.on) {
        sim_edge();
        return;
    }
    uint32_t sr = TIM3->SR;

    if (cmd.busy) {
        if (sr & TIM_SR_UIF)
            command_step();
        return;
    }
    /* an edge read with the flag is after the wrap if it is early in the count */
    bool wrapped = sr & TIM_SR_UIF, after = false;
    if (wrapped) {
        TIM3->SR = ~TIM_SR_UIF;
        after = (sr & TIM_SR_CC2IF) && (uint16_t)TIM3->CCR2 >= 0x8000u; /* the edge came first */
        if (!after && wraps < 2)
            wraps++;
    }
    if ((hts.run || hts.write) && (sr & TIM_SR_CC1IF) && (TIM3->DIER & TIM_DIER_CC1IE)) {
        hts_alarm();
        return;
    }
    if (!(sr & TIM_SR_CC2IF) || !(TIM3->DIER & TIM_DIER_CC2IE))
        return;
    uint16_t at = (uint16_t)TIM3->CCR2; /* clears the flag */
    bool high = pin_read(GPIOB, 5);
    uint32_t us = wraps > 1 || (wraps && at >= last_capture) ? 0x7FFF : (uint16_t)(at - last_capture);
    last_capture = at;
    wraps = after;
    if (sr & TIM_SR_CC2OF) {
        TIM3->SR = ~TIM_SR_CC2OF;
        push(0);
    }
    if (us > 0x7FFF)
        us = 0x7FFF;
    push((uint16_t)((us ? us : 1) | (high ? LF_HIGH : 0)));
}

/* lf_125k.md section 1. Switches: bit 0 PA15, 1 PC10, 2 PC11, 3 PC12, 4 PD2 */
static const struct {
    uint16_t khz, reload, compare;
    uint8_t switches;
    bool pb3, pb4;
} carriers[] = {
    {125, 671, 336, 31, true, false}, {LF_FDXB_KHZ, 625, 313, 27, true, true},
    {175, 479, 240, 17, true, false}, {250, 335, 168, 2, true, false},
    {300, 279, 140, 28, true, false}, {375, 223, 112, 4, true, false},
    {500, 167, 84, 8, false, false},
};

void plat_lf_on(uint32_t khz)
{
    if (hts.held)
        return;
    if (sim.on || nsc.on || hf.on)
        plat_lf_off(); /* or their interrupt would never be served */
    bool pb3_low = khz & LF_PB3_LOW;
    uint32_t c = 0;

    loaded = khz & LF_PB4_HIGH;
    khz &= ~(LF_PB3_LOW | LF_PB4_HIGH);
    while (c + 1 < sizeof carriers / sizeof carriers[0] && carriers[c].khz != khz)
        c++;
    if (carriers[c].khz != khz)
        c = 0;
    uint32_t s = carriers[c].switches;

    /* switches and PB3 first, then the carrier */
    tune(s & 1, s & 2, s & 4, s & 8, s & 16);
    pin_write(GPIOB, 4, carriers[c].pb4 || loaded);
    pin_write(GPIOB, 3, carriers[c].pb3 && !pb3_low);

    TIM4->CR1 = 0;
    TIM4->PSC = 0;
    TIM4->ARR = carriers[c].reload;
    TIM4->CCR3 = carriers[c].compare;
    TIM4->CCMR2 = TIM_CCMR2_OC3M_2 | TIM_CCMR2_OC3M_1 | TIM_CCMR2_OC3PE; /* PWM mode 1 */
    TIM4->CCER = TIM_CCER_CC3E;
    TIM4->EGR = TIM_EGR_UG;
    TIM4->CR1 = TIM_CR1_CEN;
    GPIOB->AFR[1] = (GPIOB->AFR[1] & ~0xFu) | 2u;
    pin_setup(GPIOB, 8, PIN_AF, PULL_NONE, 0);

    GPIOB->AFR[0] = (GPIOB->AFR[0] & ~(0xFu << 20)) | (2u << 20);
    pin_setup(GPIOB, 5, PIN_AF, PULL_NONE, 0);
    cmd.busy = false;
    hts.run = NULL;
    hts.write = NULL;
    carrier_khz = khz;
    capture_start();
    NVIC_ClearPendingIRQ(TIM3_IRQn);
    NVIC_EnableIRQ(TIM3_IRQn);
}

void plat_lf_off(void)
{
    if (hts.held)
        return;
    NVIC_DisableIRQ(TIM3_IRQn);
    cmd.busy = false; /* a command under way ends here */
    hts.run = NULL;
    hts.write = NULL;
    carrier_khz = 0;
    TIM3->DIER = 0;
    TIM3->CR1 = 0;
    sim.on = false;
    hf.on = false;
    if (nsc.on) {
        nsc.on = false;
        TIM3->CCMR2 = OC4_LOW;
        pin_write(GPIOC, 9, false);
        pin_setup(GPIOC, 9, PIN_OUT, PULL_NONE, 0);
        TIM3->CCMR2 = 0;
    }
    if (!loaded)
        pin_write(GPIOB, 4, false);
    pin_setup(GPIOB, 4, PIN_OUT, PULL_NONE, 0);
    TIM3->CCER = 0;
    pin_setup(GPIOB, 5, PIN_IN, PULL_NONE, 0);

    /* the carrier before the switches */
    pin_write(GPIOB, 8, false);
    pin_setup(GPIOB, 8, PIN_OUT, PULL_NONE, 0);
    TIM4->CR1 = 0;
    pin_write(GPIOB, 3, false);
    pin_write(GPIOB, 4, false); /* a load stays until the carrier is off */
    loaded = false;
    tune(false, false, false, false, false);
}

void plat_lf_hts(hts_run_t *r)
{
    const hts_opt_t *o = &r->opt;

    if (hts.held)
        return;
    plat_lf_on(o->khz | (o->high ? 0 : LF_PB3_LOW) | (o->load ? LF_PB4_HIGH : 0));
    NVIC_DisableIRQ(TIM3_IRQn);
    hts.run = r;
    /* the count began with the carrier */
    if (o->warm) {
        TIM3->DIER = 0;
        hts.phase = HTS_WARM_1;
        alarm_at(HTS_WARM_US / 2);
    } else if (o->none) {
        hts.phase = HTS_LISTEN;
        alarm_at(HTS_NONE_US); /* the capture goes on */
    } else {
        TIM3->DIER = 0; /* what comes before the first frame is not an answer */
        hts.phase = HTS_BEFORE;
        alarm_at(o->wait * 1000u / o->khz);
    }
    NVIC_ClearPendingIRQ(TIM3_IRQn);
    NVIC_EnableIRQ(TIM3_IRQn);
}

bool plat_lf_hts_busy(void)
{
    return hts.run != NULL || hts.write != NULL;
}

void plat_lf_hts_write(hts_write_t *w)
{
    if (hts.held)
        return;
    plat_lf_on(w->khz | LF_PB3_LOW);
    NVIC_DisableIRQ(TIM3_IRQn);
    TIM3->DIER = 0;
    hts.write = w;
    hts.held = w->write;
    hts.phase = HTS_BEFORE;
    alarm_at(hts_carrier_wait(w->khz) * 1000u / w->khz);
    NVIC_ClearPendingIRQ(TIM3_IRQn);
    NVIC_EnableIRQ(TIM3_IRQn);
}

bool plat_lf_held(void)
{
    return hts.held;
}

void plat_lf_kill(void)
{
    NVIC_DisableIRQ(TIM3_IRQn);
    hts.held = false;
    plat_lf_off();
}

/* lf_imitate.md section 2: kHz and switches */
static const struct {
    uint16_t khz;
    uint8_t switches;
} sends[] = {{125, 31}, {SIM_FDXB_KHZ, 27}, {175, 17}, {250, 2}, {300, 12}, {375, 4}, {500, 8}};

void plat_sim_start(const sim_wave_t *w, bool high, uint32_t khz)
{
    uint32_t c = 0;

    while (c + 1 < sizeof sends / sizeof sends[0] && sends[c].khz != khz)
        c++;
    uint32_t s = sends[c].switches;

    if (hts.held)
        return;
    plat_lf_off(); /* own carrier off before the switches change */
    tune(s & 1, s & 2, s & 4, s & 8, s & 16);
    sim.w = w;
    sim.i = 0;
    sim.frames = sim.late = 0;
    sim.on = true;

    TIM3->PSC = 1; /* 42 MHz */
    TIM3->ARR = 0xFFFF;
    TIM3->CCMR1 = high ? OC1_HIGH : OC1_LOW;
    TIM3->EGR = TIM_EGR_UG;
    TIM3->CCR1 = sim_distance(w, 0);
    TIM3->CCER = TIM_CCER_CC1E;
    GPIOB->AFR[0] = (GPIOB->AFR[0] & ~(0xFu << 16)) | (2u << 16);
    pin_setup(GPIOB, 4, PIN_AF, PULL_NONE, 0);
    TIM3->CCMR1 = OC1_TOGGLE; /* keeps the level */
    TIM3->SR = 0;
    TIM3->DIER = TIM_DIER_CC1IE;
    NVIC_ClearPendingIRQ(TIM3_IRQn);
    NVIC_EnableIRQ(TIM3_IRQn);
    TIM3->CR1 = TIM_CR1_CEN;
}

void plat_nsc_sim_start(const uint8_t *d, uint32_t n, bool high, void (*again)(void))
{
    if (hts.held)
        return;
    plat_lf_off();
    nsc.d = d;
    nsc.n = n;
    nsc.i = 0;
    nsc.left = NSC_REPEATS;
    nsc.again = again;
    sim.frames = sim.late = 0;
    nsc.on = true;

    TIM3->PSC = 1; /* 42 MHz */
    TIM3->ARR = 0xFFFF;
    TIM3->CCMR2 = high ? OC4_HIGH : OC4_LOW;
    TIM3->EGR = TIM_EGR_UG;
    TIM3->CCR4 = 10;
    TIM3->CCER = TIM_CCER_CC4E;
    GPIOC->AFR[1] = (GPIOC->AFR[1] & ~(0xFu << 4)) | (2u << 4);
    pin_setup(GPIOC, 9, PIN_AF, PULL_UP, 0);
    TIM3->CCMR2 = OC4_TOGGLE; /* keeps the level; no preload */
    TIM3->SR = 0;
    TIM3->DIER = TIM_DIER_CC4IE;
    NVIC_ClearPendingIRQ(TIM3_IRQn);
    NVIC_EnableIRQ(TIM3_IRQn);
    TIM3->CR1 = TIM_CR1_CEN;
}

void plat_hf_tick_start(uint32_t us, void (*tick)(void))
{
    if (hts.held)
        return;
    plat_lf_off();
    hf.tick = tick;
    hf.every = (uint16_t)us;
    hf.on = true;

    TIM3->PSC = 83; /* 1 MHz */
    TIM3->ARR = 0xFFFF;
    TIM3->CCMR1 = 0;
    TIM3->CCER = 0;
    TIM3->EGR = TIM_EGR_UG;
    TIM3->CCR1 = us;
    TIM3->SR = 0;
    TIM3->DIER = TIM_DIER_CC1IE;
    NVIC_ClearPendingIRQ(TIM3_IRQn);
    NVIC_EnableIRQ(TIM3_IRQn);
    TIM3->CR1 = TIM_CR1_CEN;
}

uint16_t plat_hf_us(void)
{
    return (uint16_t)TIM3->CNT;
}

void plat_sim_stop(void)
{
    plat_lf_off();
}

void plat_sim_counts(uint32_t *frames, uint32_t *late)
{
    *frames = sim.frames;
    *late = sim.late;
}

uint32_t plat_lf_edges(uint16_t *to, uint32_t most)
{
    uint32_t n = 0;

    if (cmd.busy || hts.run || hts.write) /* a session drains the ring itself */
        return 0;
    while (n < most && tail != head) {
        to[n++] = edge[tail];
        tail = (tail + 1) % EDGES;
    }
    if (full && n < most) {
        /* drained: what comes now does not follow on */
        to[n++] = 0;
        full = false;
        TIM3->SR = ~(TIM_SR_CC2IF | TIM_SR_CC2OF);
        TIM3->DIER |= TIM_DIER_CC2IE;
    }
    return n;
}
