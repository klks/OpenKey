/* SPDX-License-Identifier: MIT */
/* The 125 kHz side of fake_rf.c: what a tag sends, listening, acting as a tag. */
#include "fake_rf_int.h"

/* ---- 125 kHz ---- */

/* half bit i of the repeated frame: true = high */
static bool tag_level(uint32_t i)
{
    uint64_t frame = 0x1FF;
    uint32_t column = 0;

    for (uint32_t k = 0; k < 10; k++) {
        uint32_t v = ((lf.khz == fake_tag.id2_khz ? fake_tag.id2 : fake_tag.id)[k / 2] >> (k & 1 ? 0 : 4)) & 15;
        frame = frame << 5 | v << 1 | ((v ^ v >> 1 ^ v >> 2 ^ v >> 3) & 1);
        column ^= v;
    }
    frame = frame << 5 | column << 1;
    if (fake_tag.bad_parity)
        frame ^= 1ull << 30;
    bool one = frame >> (63 - (i / 2) % 64) & 1;

    if (fake_tag.weak_every && lf.khz == fake_tag.weak_khz && (i / 128) % fake_tag.weak_every == 0 &&
        (i / 2) % 64 == 20)
        one = !one;

    if (fake_tag.t55 || fake_tag.em4305) {
        uint32_t at = i % (lf.n * 64 + lf.mark);
        if (at >= lf.n * 64) /* H L H H H L H H */
            return (0xBBu >> (7 - (at - lf.n * 64)) & 1) != fake_tag.inverted;
        one = lf.words[at / 64] >> (31 - (at / 2) % 32) & 1;
        i = at; /* which half of a bit: from the start of its pass */
    } else
    if (fake_tag.other == 1)
        one = (i / 2) % 100 == 50; /* a few ones: not quite all 2 half bits */
    else if (fake_tag.other == 2)
        one = ((i / 2) * 2654435761u >> 27) & 1; /* any data */
    return (i & 1 ? !one : one) != fake_tag.inverted;
}

enum { MANCHESTER, FSK, BIPHASE };

static uint32_t coding(void)
{
    if (fake_tag.em4305)
        return em4305_biphase() ? BIPHASE : MANCHESTER;
    if (!fake_tag.t55)
        return fake_tag.other == 3 ? FSK : fake_tag.other == 4 ? BIPHASE : MANCHESTER;
    uint32_t m = fake_tag.page0[0] >> 12 & 31;
    return m == 7 ? FSK : m == 0x18 ? BIPHASE : MANCHESTER;
}

static uint32_t coded_bit(uint32_t i)
{
    i %= lf.n * 32;
    return lf.words[i / 32] >> (31 - i % 32) & 1;
}

void coded_start(void)
{
    lf.bit = lf.n ? fake_tag.start_half % (lf.n * 32) : 0;
    lf.spare = 50;
    lf.part = 0;
    lf.ns = 0;
}

/* how long until the next change, in periods of the carrier */
static uint32_t coded_step(void)
{
    if (coding() == BIPHASE) { /* a change at every bit, a 0 has one more in the middle */
        uint32_t one = coded_bit(lf.bit);
        uint32_t half = fake_tag.em4305 ? fake_tag.periods / 2u : 16; /* a T5577 here is at 32 */
        if (!one && !lf.part) {
            lf.part = 1;
            return half;
        }
        lf.part = 0;
        lf.bit++;
        return one ? 2 * half : half;
    }
    /* FSK2a, 50 periods a bit: waves of 8 and 10, what is left goes to the next bit */
    if (!lf.part) {
        while (lf.spare < (coded_bit(lf.bit) ? 10u : 8u)) {
            lf.bit++;
            lf.spare += 50;
        }
        lf.wave = coded_bit(lf.bit) ? 10 : 8;
        lf.spare -= lf.wave;
    }
    lf.part ^= 1;
    return lf.wave / 2;
}

/* when the level changes next, and to what */
void next_edge(void)
{
    if (fake_tag.noise_only) {
        static const uint16_t hump[4] = {80, 208, 344, 488};
        uint32_t us = 20 + rnd() % 700;
        if (lf.khz != 125) { /* the known noise of spec "Nothing there", shorter at a higher carrier */
            uint32_t k = rnd() % 3500;
            us = k < 100 ? 2000 + rnd() % 6000 : k < 900 ? 24 + rnd() % 1976 : hump[rnd() % 4] - 30 + rnd() % 61;
            us = us * 125u / lf.khz + 4;
        }
        lf.next_at = lf.last_at + us;
        lf.level = !lf.level;
        return;
    }
    if (lf.pulse) { /* the other edge of a stray pulse */
        lf.next_at = lf.last_at + lf.pulse;
        lf.level = !lf.level;
        lf.pulse = 0;
        return;
    }
    if (coding() != MANCHESTER) {
        lf.ns += coded_step() * (lf.khz == 134 ? 7452u : 1000000u / lf.khz);
        lf.level = !lf.level;
        uint64_t at = lf.zero + lf.ns / 1000u + 40;
        if (!lf.level)
            at += fake_tag.late_us;
        if (fake_tag.jitter_us)
            at += rnd() % (2 * fake_tag.jitter_us + 1) - (uint64_t)fake_tag.jitter_us;
        lf.next_at = at > lf.last_at + 3 ? at : lf.last_at + 4;
        if ((fake_tag.until_us && lf.next_at > lf.on_at + fake_tag.until_us) ||
            (fake_tag.gone_at && lf.next_at >= (uint64_t)fake_tag.gone_at * 1000u))
            lf.next_at = UINT64_MAX;
        return;
    }
    if (fake_tag.scatter && rnd() % fake_tag.scatter == 0) {
        /* a short pulse within this half bit, shorter at a higher carrier */
        uint32_t width = (24u + rnd() % 80u) * 125u / lf.khz + 4;
        uint64_t at = lf.last_at + width;
        if (at + 2 * width < lf.zero + (uint64_t)(lf.pos + 1 - fake_tag.start_half) * lf.half / 1000u) {
            lf.next_at = at;
            lf.level = !lf.level;
            lf.pulse = width;
            return;
        }
    }
    while (tag_level(lf.pos + 1) == tag_level(lf.pos))
        lf.pos++;
    lf.pos++;
    lf.level = tag_level(lf.pos);
    uint64_t at = lf.zero + (uint64_t)(lf.pos - fake_tag.start_half) * lf.half / 1000u + 40;
    if (!lf.level)
        at += fake_tag.late_us;
    if (fake_tag.jitter_us)
        at += rnd() % (2 * fake_tag.jitter_us + 1) - (uint64_t)fake_tag.jitter_us;
    lf.next_at = at > lf.last_at + 3 ? at : lf.last_at + 4;
    if ((fake_tag.until_us && lf.next_at > lf.on_at + fake_tag.until_us) ||
        (fake_tag.gone_at && lf.next_at >= (uint64_t)fake_tag.gone_at * 1000u))
        lf.next_at = UINT64_MAX;
}

/* what a T5577 sends by itself: blocks 1 to the last of its settings, or block 0 */
void regular(void)
{
    uint32_t last = fake_tag.page0[0] >> 5 & 7;

    if (fake_tag.em4305) {
        fake_em.logged = false;
        em4305_regular();
        return;
    }
    if (!fake_tag.t55 && fake_tag.other >= 3) {
        lf.n = fake_tag.other; /* 3 or 4 words */
        memcpy(lf.words, fake_tag.page0 + 1, lf.n * sizeof lf.words[0]);
        lf.mark = 0;
        return;
    }
    lf.n = last ? last : 1;
    lf.mark = fake_tag.page0[0] & 8 ? 8 : 0;
    for (uint32_t i = 0; i < lf.n; i++)
        lf.words[i] = fake_tag.page0[last ? i + 1 : 0];
}

static void cut(void)
{
    if (hw.running && hw.pending && hw.data && now_us() < hw.due)
        fake_hts_cut++;
}

void plat_lf_kill(void)
{
    hts_advance();
    cut();
    hw.held = false;
    plat_lf_off();
}

void plat_lf_on(uint32_t khz)
{
    hts_advance();
    if (hw.held)
        violation("carrier switched over a writing session");
    if (fake_hts_card)
        hts_as_card();
    if (chip[0].npd || chip[1].npd)
        violation("carrier on with a reader awake");
    if (fake_sim.on)
        violation("carrier on while acting as a tag");
    if (lf.off_at && now_us() - lf.off_at < 5000)
        violation("carrier off for less than 5 ms");
    if (lf.on)
        violation("carrier switched on twice");
    fake_pb3_low = khz & LF_PB3_LOW;
    khz &= ~LF_PB3_LOW;
    if (fake_pb3_low && khz != 125)
        violation("PB3 low at another carrier");
    if (khz != 125 && khz != 134 && khz != 175 && khz != 250 && khz != 300 && khz != 375 && khz != 500)
        violation("a carrier that is not used");
    fake_far_fields += khz > 134;
    lf.on = true;
    lf.khz = khz;
    lf.busy_until = 0;
    lf.on_at = lf.zero = lf.last_at = now_us();
    regular();
    lf.half = (uint64_t)fake_tag.periods * 500000u / khz; /* in ns */
    lf.pos = fake_tag.start_half;
    lf.pulse = 0;
    lf.level = false;
    coded_start();
    bool missed = khz == 125 && fake_tag.miss125 && fake_tag.miss125--;
    if (fake_tag.present && !missed && ((khz == 125 && fake_tag.at125) || (khz == 134 && fake_tag.at134) || (khz == 175 && fake_tag.at175) ||
                             (khz == 250 && fake_tag.at250) || (khz == 300 && fake_tag.at300) ||
                             (khz == 375 && fake_tag.at375) || (khz == 500 && fake_tag.at500) || khz == fake_tag.id2_khz) &&
        !(fake_tag.gone_at && now_us() >= (uint64_t)fake_tag.gone_at * 1000u) &&
        !(fake_tag.em4305 && !lf.n)) {
        next_edge();
        while (fake_tag.from_us && lf.next_at < lf.on_at + fake_tag.from_us) { /* not there yet */
            lf.last_at = lf.next_at;
            next_edge();
        }
    } else {
        lf.next_at = fake_tag.noise_only ? lf.on_at + 100 : UINT64_MAX;
    }
}

void plat_lf_off(void)
{
    hts_advance();
    if (hw.held)
        return; /* as rf_hw.c */
    if (lf.on && now_us() < lf.safe_at)
        violation("field off in a write frame or its programming");
    lf.safe_at = 0;
    hw.running = false;
    programmed();
    lf.program.waiting = false;
    lf.on = false;
    id82_open = false;
    fake_sim.on = false;
    fake_sim.nsc = NULL;
    fake_cm_off();
    lf.off_at = now_us();
}

void plat_sim_start(const sim_wave_t *w, bool high, uint32_t khz)
{
    hts_advance();
    if (hw.held)
        violation("acting as a tag over a writing session");
    plat_lf_off();
    if (chip[0].npd || chip[1].npd)
        violation("acting as a tag with a reader awake");
    fake_sim.on = true;
    fake_sim.high = high;
    fake_sim.khz = khz;
    fake_sim.wave = *w;
    fake_sim.starts++;
    fake_sim.since_us = now_us();
}

void plat_nsc_sim_start(const uint8_t *d, uint32_t n, bool high, void (*again)(void))
{
    plat_lf_off();
    if (!chip[0].npd || chip[1].npd || chip[0].reg[0x12] != 0x12 || chip[0].reg[0x01] != 0x04 || chip[0].level != 64)
        violation("imitating NSC without the reader set for it");
    fake_sim.on = true;
    fake_sim.high = high;
    fake_sim.khz = 0;
    fake_sim.nsc = d;
    fake_sim.nsc_n = n;
    fake_sim.again = again;
    fake_sim.starts++;
    fake_sim.since_us = now_us();
}

void plat_sim_stop(void)
{
    plat_lf_off();
}

void plat_sim_counts(uint32_t *frames, uint32_t *late)
{
    uint64_t ticks = 0;

    if (fake_sim.nsc) {
        for (uint32_t i = 0; i < fake_sim.nsc_n; i++)
            ticks += fake_sim.nsc[i];
        *frames = (uint32_t)((now_us() - fake_sim.since_us) * SIM_TICKS_US / ticks);
        *late = fake_sim.late;
        return;
    }

    for (uint32_t i = 0; i < fake_sim.wave.n; i++)
        ticks += sim_distance(&fake_sim.wave, i);
    *frames = ticks ? (uint32_t)((now_us() - fake_sim.since_us) * SIM_TICKS_US / ticks) : 0;
    *late = fake_sim.late;
}
