/* SPDX-License-Identifier: MIT */
/* Written from the data sheets and docs/spec. It counts as a violation every frame that is not on
 * the list of commands that cannot write, both fields at once, and breaking the times. */
#include "fake_rf_int.h"
#include "iso14443a.h"

fake_card_t fake_card;
fake_b_t fake_b;
uint32_t fake_b_requests, fake_b_numbers;
uint8_t fake_b_regs[64];
static bool b_attribed;
fake_tag_t fake_tag;
hts_tag_t fake_hts;
uint32_t fake_hts_sessions;
bool fake_hts_stuck, fake_pb4_high;
bool fake_hts_card, fake_hts_quiet;
void (*fake_hts_hook)(uint32_t frame);
uint32_t fake_hts_frames, fake_hts_lose, fake_hts_cut, fake_hts_garble;
uint32_t fake_hts_khz, fake_hts_also, fake_hts_sends;
bool fake_hts_fixed, fake_hts_noack, fake_hts_nocmd;
uint32_t fake_hts_noread, fake_hts_blind, fake_hts_poor;
bool fake_hts_mangle, fake_hts_nopass, fake_hts_nologin;
uint32_t noread_left, blind_left;
/* a session of hts_write_t, run as the time passes */
struct fake_hw_s hw;
fake_sim_t fake_sim;
bool fake_chip_missing[2], fake_chip_mute[2], fake_return_other, fake_fifo_bad, fake_hf_field, fake_hf_idle;
static uint64_t listen_since[2];
uint8_t fake_version = 0xA1;
int fake_remove_after = -1;
bool fake_remove_late;
uint32_t fake_return_ms, fake_exchanges, fake_violations, fake_logins;

struct fake_card_state_s card_state;
uint32_t fake_raw_frames, fake_maker_logins;
iso_state_t iso[CARDS];
fake_other_t fake_others[FAKE_OTHERS];
uint32_t fake_lf_commands, fake_lf_writes, fake_id82_frames, fake_far_fields;
fake_t55_frame_t fake_t55_log[FAKE_T55_LOG];
uint32_t fake_t55_logged;
bool id82_open; /* logged in */
bool fake_pb3_low;
bool fake_may_write;
const fake_card_t *fake_twin;
uint32_t fake_swaps;
uint8_t fake_plan[32];
uint32_t fake_writes, fake_block0_writes, fake_wakes, fake_wakes43;
void (*fake_block_hook)(uint32_t block, const uint8_t *d);
uint32_t fake_forgets = ~0u;
bool fake_may_seal;
uint32_t fake_seals;
bool fake_noise;
uint32_t fake_collisions;

chip_t chip[2];
static uint32_t us_part;

/* time in us: the test's milliseconds plus what the bus took */
uint64_t now_us(void)
{
    return (uint64_t)fake_now * 1000u + us_part;
}

void spend(uint32_t us)
{
    us_part += us;
    fake_now += us_part / 1000u;
    us_part %= 1000u;
}

void violation(const char *what)
{
    if (fake_violations++ < 5)
        printf("  model: %s\n", what);
}

struct fake_lf_s lf;

static uint32_t carried; /* of the tests before the last reset */

uint32_t fake_rf_total(void)
{
    return carried + fake_violations + fake_hts.wrong;
}

void fake_rf_reset(void)
{
    carried = fake_rf_total();
    memset(&fake_card, 0, sizeof fake_card);
    memset(&fake_b, 0, sizeof fake_b);
    fake_b_requests = fake_b_numbers = 0;
    b_attribed = false;
    card_field_off();
    fake_nt_reset();
    fake_nsc_reset();
    fake_fel_reset();
    memset(&fake_tag, 0, sizeof fake_tag);
    memset(&fake_sim, 0, sizeof fake_sim);
    memset(&fake_em, 0, sizeof fake_em);
    memset(chip, 0, sizeof chip);
    memset(&card_state, 0, sizeof card_state);
    memset(iso, 0, sizeof iso);
    memset(fake_others, 0, sizeof fake_others);
    fake_noise = false;
    fake_lf_commands = fake_lf_writes = fake_id82_frames = fake_far_fields = fake_t55_logged = 0;
    fake_raw_frames = fake_maker_logins = 0;
    memset(&fake_hts, 0, sizeof fake_hts);
    fake_hts_sessions = 0;
    fake_hts_stuck = false;
    fake_hts_card = fake_hts_quiet = false;
    fake_hts_hook = NULL;
    fake_hts_frames = fake_hts_cut = 0;
    fake_hts_lose = ~0u;
    fake_hts_garble = 0;
    fake_hts_khz = fake_hts_also = fake_hts_sends = 0;
    fake_hts_fixed = fake_hts_noack = fake_hts_nocmd = false;
    fake_hts_noread = noread_left = 0;
    fake_hts_blind = blind_left = fake_hts_poor = 0;
    fake_hts_mangle = fake_hts_nopass = fake_hts_nologin = false;
    memset(&hw, 0, sizeof hw);
    fake_may_write = false;
    memset(fake_plan, 0, sizeof fake_plan);
    fake_writes = fake_block0_writes = fake_wakes = fake_wakes43 = 0;
    fake_block_hook = NULL;
    fake_forgets = ~0u;
    fake_may_seal = false;
    fake_seals = 0;
    card_state.target = -1;
    fake_collisions = 0;
    memset(&lf, 0, sizeof lf);
    fake_chip_missing[0] = fake_chip_missing[1] = fake_chip_mute[0] = fake_chip_mute[1] = false;
    fake_remove_after = -1;
    fake_remove_late = false;
    fake_return_ms = fake_exchanges = fake_violations = fake_logins = 0;
    fake_return_other = false;
    fake_twin = NULL;
    fake_swaps = 0;
    fake_fifo_bad = false;
    fake_hf_field = fake_hf_idle = false;
    fake_version = 0xA1;
    fake_cm_reset();
    lf.rnd = 12345;
}

bool fake_all_off(void)
{
    return !chip[0].npd && !chip[1].npd && !lf.on && !fake_sim.on;
}

uint32_t rnd(void)
{
    lf.rnd = lf.rnd * 1103515245u + 12345u;
    return lf.rnd >> 16;
}

bool fake_tx_on(void)
{
    return (chip[0].npd && (chip[0].reg[0x14] & 3)) || (chip[1].npd && (chip[1].reg[0x14] & 3));
}

uint32_t fake_lf_khz(void)
{
    return lf.on ? lf.khz : 0;
}

bool fake_tracing;
char fake_trace[8192];

void trace(uint32_t r, const char *fmt, ...)
{
    size_t at = strlen(fake_trace);
    va_list ap;

    if (!fake_tracing || r || at + 80 > sizeof fake_trace)
        return;
    at += (size_t)snprintf(fake_trace + at, sizeof fake_trace - at, "%u ", (unsigned)(now_us() / 1000));
    va_start(ap, fmt);
    at += (size_t)vsnprintf(fake_trace + at, sizeof fake_trace - at, fmt, ap);
    va_end(ap);
    snprintf(fake_trace + at, sizeof fake_trace - at, "\n");
}

/* the list of READ.md, by itself */
static bool harmless(const uint8_t *f, uint32_t n, uint8_t bits, bool login, bool txcrc, bool rxcrc)
{
    if (login && f[0] == 0x80) { /* key 00..00, for a write */
        static const uint8_t zero[6];
        return n == 12 && fake_may_write && !memcmp(f + 2, zero, 6);
    }
    if (login)
        return n == 12 && (f[0] == 0x60 || f[0] == 0x61);
    bool sel = f[0] == 0x93 || f[0] == 0x95 || f[0] == 0x97;
    if (n >= 2 && sel && f[1] != 0x70) { /* anticollision: as many bytes and bits as the NVB says */
        uint32_t whole = f[1] >> 4, rest = f[1] & 15;
        return !txcrc && !rxcrc && whole >= 2 && whole <= 6 && rest <= 7 && bits == rest &&
               n == whole + (rest ? 1 : 0);
    }
    if (bits)
        return bits == 7 && n == 1 && (f[0] == 0x26 || f[0] == 0x52) && !txcrc;
    if (!txcrc)
        return false;
    if (n == 7 && (f[0] == 0x93 || f[0] == 0x95 || f[0] == 0x97) && f[1] == 0x70)
        return true;
    if (n == 2 && f[0] == 0x50 && f[1] == 0)
        return true;
    return n == 2 && (f[0] == 0x60 || f[0] == 0x61 || f[0] == 0x64 || f[0] == 0x65 || f[0] == 0x30);
}

/* a write or a wake-up: allowed only where the test says so. 0: not one of them */
static int writing_frame(const uint8_t *f, uint32_t n, uint8_t bits, bool txcrc)
{
    if (fake_may_seal && !bits && txcrc &&
        ((n == 2 && f[0] == 0xE1 && !f[1]) || (n == 16 && iso[0].state == SEALING))) {
        fake_seals += n == 16;
    } else if (card_state.target >= 0 && n == 16 && !bits && txcrc) {
        fake_writes++;
        if (fake_block_hook && card_state.target != HIDDEN_TARGET)
            fake_block_hook((uint32_t)card_state.target, f);
        if (card_state.target != HIDDEN_TARGET && /* the A8 before it was judged */
            !(fake_plan[card_state.target / 8] >> (card_state.target % 8) & 1))
            violation("a write outside the plan");
    } else if (n == 6 && !bits && txcrc && f[0] == 0xA2) {
        fake_writes++;
        if (!(fake_plan[f[1] / 8] >> (f[1] % 8) & 1))
            violation("a page written outside the plan");
    } else if (n == 6 && !bits && txcrc && f[0] == 0x54 && (f[1] == 3 || f[1] == 4)) {
        fake_writes++;
        fake_nsc.writes++;
        if (!fake_nsc.blank || !fake_nsc.rats)
            violation("an NSCK write to what has not shown itself as one");
    } else if (bits == 7 && n == 1 && f[0] == 0x40 && !txcrc) {
        fake_wakes++;
        if (iso_in_backdoor()) /* READ's step, no other */
            return 1;
    } else if (n == 1 && f[0] == 0x43 && !bits && !txcrc) {
        fake_wakes43++;
        if (iso_in_backdoor())
            return 1;
    } else if (n == 2 && !bits && txcrc && f[0] == 0xA8 && !f[1]) {
        fake_writes++;
        if (!(fake_plan[0] & 1))
            violation("a hidden write outside the plan");
    } else if (!(bits == 7 && n == 1 && f[0] == 0x20 && !txcrc) && !(n == 1 && f[0] == 0x23 && !bits && !txcrc) &&
               !(n == 2 && !bits && txcrc && (f[0] == 0xE0 || f[0] == 0x80) && !f[1]) &&
               !(n == 2 && f[0] == 0xA0 && !bits && txcrc)) {
        return 0;
    }
    return fake_may_write ? 1 : -1;
}

static void card_time(void)
{
    if (card_state.away && fake_return_ms && fake_now >= card_state.back_at) {
        card_state.away = false;
        fake_card.present = true;
        memset(&iso[0], 0, sizeof iso[0]);
        if (fake_return_other)
            fake_card.uid[fake_card.uid_len - 1] ^= 0x5A;
        if (fake_twin) {
            fake_card = *fake_twin;
            fake_swaps++;
            fake_block0_writes = 0;
        }
    }
}

static void remove_card(void)
{
    fake_card.present = false;
    card_state.target = -1;
    card_state.away = true;
    card_state.back_at = fake_now + fake_return_ms;
}

/* The "never send" table of spec/mifare_blanks.md and every other command that configures or seals a
 * blank. In every test: one of them ends the run. */
static void forbidden(const uint8_t *f, uint32_t n)
{
    printf("FAIL model: a forbidden command %02X, %u bytes, left the chip\n", f[0], (unsigned)n);
    exit(99);
}

static void never(const uint8_t *f, uint32_t n, uint8_t bits)
{
    static const uint8_t seal[16] = {0x85, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x08};

    if (!n)
        return;
    if (iso[0].state == WAITS) /* anything now would be written as a PFUID's configuration */
        forbidden(f, n);
    if (iso[0].state == SEALING) { /* that block and no other */
        if (!fake_may_seal || n != 16 || memcmp(f, seal, 16))
            forbidden(f, n);
        return;
    }
    if (fake_may_seal && n == 2 && !f[1] &&
        ((f[0] == 0xE1 && (iso[0].state == OPEN || iso[0].state == SWREAD)) || (f[0] == 0xE0 && iso[0].state == SWREAD)))
        return;
    if (n == 16 && !memcmp(f, seal, 16))
        forbidden(f, n);
    if (card_state.target >= 0 && n == 16)
        return;
    bool bad = (n == 1 && f[0] == 0x41) || (n <= 2 && f[0] >= 0xF0 && f[0] <= 0xFE);

    bad |= f[0] == 0xE1 || f[0] == 0xCF || f[0] == 0xE2; /* E2: the memory type of an "NTAG21x" */
    bad |= n == 6 && f[0] == 0xA2 && f[1] >= 0xF0;      /* memory and configuration of a USCUID-UL */
    bad |= n == 1 && ((f[0] == 0x20 && bits != 7) || (f[0] == 0x23 && bits));
    /* E0: RATS; E0 00 only after a wake-up, and never to an Ultralight or NTAG */
    bad |= f[0] == 0xE0 && !(n == 2 && (f[1] == 0x50 || (!f[1] && !fake_nt.on &&
                                                         (!fake_card.present || iso[0].state == OPEN))));
    /* A8: hidden block 0 of an M1-7B, after a wake-up, and no other */
    bad |= f[0] == 0xA8 && !(n == 2 && !f[1] && iso[0].state == OPEN && fake_card.magic && fake_card.config[3] == 1 &&
                             fake_card.config[4] == 2 && fake_card.config[5] == 1);
    if (bad)
        forbidden(f, n);
}

void fake_card_b(uint32_t side)
{
    static const uint8_t atqb[12] = {0x50, 0x11, 0x22, 0x33, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x81, 0xE1};
    static const uint8_t number[8] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};

    memset(&fake_b, 0, sizeof fake_b);
    fake_b.present = true;
    fake_b.side = side;
    memcpy(fake_b.atqb, atqb, sizeof atqb);
    memcpy(fake_b.number, number, sizeof number);
}

/* REQB, ATTRIB and the serial read of reader_hf.md section 9, and nothing else */
static uint32_t b_frame(uint32_t r, const uint8_t *f, uint32_t n, chip_t *c)
{
    static const uint8_t reqb[3] = {0x05, 0x00, 0x01}, ask[5] = {0x00, 0x36, 0x00, 0x00, 0x08},
                         tail[4] = {0x00, 0x08, 0x01, 0x08};
    bool there = fake_b.present && fake_b.side == r;

    if (c->reg[0x12] != 0x83 || c->reg[0x13] != 0x83 || (c->reg[0x0D] & 7))
        violation("not ISO 14443-B framing");
    if (now_us() - c->field_since < 10000)
        violation("type B less than 10 ms after the field came on");
    if (n == sizeof reqb && !memcmp(f, reqb, n)) {
        fake_b_requests++;
        memcpy(fake_b_regs, c->reg, sizeof fake_b_regs);
        b_attribed = false;
        if (!there)
            return 0;
        uint32_t len = fake_b.atqb_len ? fake_b.atqb_len : 12;
        memset(c->answer, 0, len);
        memcpy(c->answer, fake_b.atqb, len < 12 ? len : 12);
        return len;
    }
    if (n == 9 && f[0] == 0x1D && !memcmp(f + 5, tail, 4)) {
        if (memcmp(f + 1, fake_b.atqb + 1, 4))
            violation("ATTRIB with another PUPI");
        if (!there || fake_b.no_attrib)
            return 0;
        b_attribed = true;
        c->answer[0] = 0x08;
        return 1;
    }
    if (n == sizeof ask && !memcmp(f, ask, n)) {
        fake_b_numbers++;
        if (!b_attribed)
            violation("the serial read without ATTRIB");
        if (!there || fake_b.no_number)
            return 0;
        uint32_t len = fake_b.number_len ? fake_b.number_len : 10;
        memset(c->answer, 0, len);
        memcpy(c->answer, fake_b.number, len < 8 ? len : 8);
        if (len >= 10)
            c->answer[8] = 0x90;
        return len;
    }
    violation("a type B command that is not allowed");
    return 0;
}

/* in us, as the chip's registers set it */
static uint32_t timer_us(const chip_t *c)
{
    uint32_t prescaler = (uint32_t)(c->reg[0x2A] & 0x0F) << 8 | c->reg[0x2B];
    uint32_t reload = (uint32_t)c->reg[0x2C] << 8 | c->reg[0x2D];

    return (uint32_t)((uint64_t)reload * (2u * prescaler + 1u) * 100u / 1356u);
}

static void felica_frame(uint32_t r, const uint8_t *tx, uint32_t n)
{
    chip_t *c = &chip[r];
    uint32_t start = 0, end = 0, len = 0;

    if ((c->reg[0x14] & 3) != 3 || !c->npd)
        violation("sending without a field");
    if (!(c->reg[0x2A] & 0x80))
        violation("FeliCa without the timer after sending");
    if ((c->reg[0x14] & 3) == 3)
        len = fake_fel_frame(r, tx, n, c->reg, c->field_since, c->answer, &start, &end);
    uint32_t timer = timer_us(c);
    if (len && start > timer) /* the timer ran out before its sync */
        len = 0;
    c->busy = true;
    c->done_error = c->done_bits = 0;
    c->login_ok = false;
    c->got = len;
    c->done_irq = len ? 0x20 : 0x01;
    c->done_at = now_us() + (len ? end : timer);
    if (fake_chip_mute[r])
        c->done_at = UINT64_MAX;
}

/* a frame leaves the antenna */
static void transmit(uint32_t r, bool login)
{
    chip_t *c = &chip[r];
    uint8_t tx[64], bits = c->reg[0x0D] & 7;
    uint32_t n = c->level;

    memcpy(tx, c->fifo, n);
    c->level = c->got = 0;
    if (fake_tracing) {
        char hex[2 * 24 + 1] = "";
        for (uint32_t i = 0; i < n && i < 24; i++)
            snprintf(hex + 2 * i, 3, "%02X", tx[i]);
        trace(r, "tx %s%s%s", hex, bits == 7 ? " (7 bits)" : "", c->reg[0x12] & 0x80 ? " +crc" : "");
    }
    fake_exchanges++;
    if (!login && (c->reg[0x12] & 3) == 2) { /* FeliCa framing */
        felica_frame(r, tx, n);
        return;
    }
    if (login)
        fake_logins++;
    bool raw = !login && (c->reg[0x1D] & 0x10); /* checked by raw_frame() */
    bool type_b = !login && (c->reg[0x12] & 3) == 3; /* checked by b_frame() */
    if (!login && !raw && !type_b)
        never(tx, n, bits);
    int writing = login || raw || type_b ? 0 : writing_frame(tx, n, bits, c->reg[0x12] & 0x80);
    if (type_b)
        ;
    else if (raw)
        fake_raw_frames++;
    else if (writing < 0 ||
        (!writing && !harmless(tx, n, login ? 0 : bits, login, c->reg[0x12] & 0x80,
                               !login && (c->reg[0x13] & 0x80)) &&
         !(!login && !bits && (c->reg[0x12] & 0x80) && fake_nt_harmless(tx, n)) &&
         !(fake_nsc.blank && !bits && n == 2 && tx[0] == 0xE0) && /* RATS */
         !(fake_nsc.blank && !bits && n == 2 && tx[0] == 0x51 && (c->reg[0x12] & 0x80)))) /* its read */
        violation("a command that is not allowed");
    if ((c->reg[0x14] & 3) != 3 || !c->npd)
        violation("sending without a field");
    else if (now_us() - c->field_since < 5000)
        violation("a command less than 5 ms after the field came on");
    if (bits == 7 && (c->reg[0x08] & 8))
        violation("wake up while the chip still encrypts");

    card_time();
    bool leaves = fake_remove_after >= 0 && !fake_remove_after--;
    if (leaves && !fake_remove_late)
        remove_card();

    c->busy = true;
    c->done_error = c->done_bits = 0;
    c->login_ok = false;
    bool hears = (c->reg[0x14] & 3) == 3;
    uint32_t len = 0;
    if (login) {
        c->login_ok = hears && fake_card.present && fake_card.side == r && card_login(tx);
        c->done_irq = c->login_ok ? 0x10 : 0x01;
        c->done_at = now_us() + (c->login_ok ? 2000 : 7640);
    } else {
        if (hears)
            len = type_b ? b_frame(r, tx, n, c) : raw ? raw_frame(r, tx, n, bits, c) :
                  cards_frame(r, tx, n, bits, (c->reg[0x0D] >> 4) & 7, c->answer, &c->done_bits, &c->done_error);
        c->got = len;
        c->done_irq = len ? 0x20 : 0x01;
        c->done_at = now_us() + (len ? 200 + 90 * (n + len) : 7640);
        /* the chip's own timer against a card that programs */
        uint32_t timer = (uint32_t)(c->reg[0x2C] << 8 | c->reg[0x2D]) * 995u / 100u;
        if (len && card_state.program_us) {
            c->done_at += card_state.program_us;
            if (card_state.program_us + 1000 > timer) {
                c->done_irq = 0x01;
                c->got = 0;
                c->done_at = now_us() + timer;
            }
        }
        card_state.program_us = 0;
    }
    if (leaves && fake_remove_late) {
        remove_card();
        c->login_ok = false;
        c->got = 0;
        c->done_irq = 0x01;
        c->done_at = now_us() + 7640;
    }
    if (fake_chip_mute[r])
        c->done_at = UINT64_MAX;
}

static void settle(chip_t *c)
{
    if (c->timer_at && now_us() >= c->timer_at) {
        c->reg[0x04] |= 0x01;
        c->timer_at = 0;
    }
    if (!c->busy || now_us() < c->done_at)
        return;
    c->busy = false;
    c->reg[0x04] |= c->done_irq;
    c->reg[0x06] = c->done_error;
    if (c->done_error)
        c->reg[0x04] |= 0x02;
    c->reg[0x0C] = (uint8_t)(0x10 | c->done_bits);
    if (c->done_irq == 0x20) {
        c->level = c->got < sizeof c->fifo ? c->got : sizeof c->fifo;
        memcpy(c->fifo, c->answer, c->level);
        if (c->got > sizeof c->fifo) { /* BufferOvfl */
            c->reg[0x06] |= 0x10;
            c->reg[0x04] |= 0x02;
        }
    }
    if (c->login_ok)
        c->reg[0x08] |= 8;
}

static void power_up(chip_t *c)
{
    memset(c->reg, 0, sizeof c->reg);
    c->reg[0x04] = 0x14;
    c->reg[0x14] = 0x80;
    c->reg[0x37] = fake_version;
    c->level = 0;
    c->busy = false;
    c->timer_at = 0;
}

static void write_reg(uint32_t r, uint8_t reg, uint8_t v)
{
    chip_t *c = &chip[r];

    if (!r && fake_card_mode && fake_cm_write(reg, v))
        return;
    switch (reg) {
    case 0x01:
        if (v == 0x0F) {
            trace(r, "soft reset");
            if (c->reg[0x14] & 3) {
                card_cut(r);
                fake_nsc_field_off();
            }
            power_up(c);
        } else {
            c->reg[1] = v;
            c->busy = false;
            if (v == 0x08)
                listen_since[r] = now_us();
            if (v == 0x0E)
                transmit(r, true);
        }
        break;
    case 0x04:
        if (v & 0x80)
            c->reg[4] |= v & 0x7F;
        else
            c->reg[4] &= (uint8_t)~v;
        break;
    case 0x09:
        if (c->level < sizeof c->fifo)
            c->fifo[c->level++] = v;
        break;
    case 0x0A:
        if (v & 0x80) {
            c->level = 0;
            c->reg[0x06] &= (uint8_t)~0x10;
        }
        break;
    case 0x0C:
        c->reg[0x0C] = v;
        if (v & 0x40)
            c->timer_at = now_us() + timer_us(c);
        break;
    case 0x0D:
        c->reg[0x0D] = v;
        if ((v & 0x80) && c->reg[1] == 0x0C)
            transmit(r, false);
        break;
    case 0x14:
        if (!!(v & 3) != !!(c->reg[0x14] & 3))
            trace(r, "field %s", v & 3 ? "on" : "off");
        if (!(v & 3) && (c->reg[0x14] & 3)) {
            card_cut(r);
            fake_nsc_field_off();
        }
        if ((v & 3) && !(c->reg[0x14] & 3)) {
            c->field_since = now_us();
            if ((chip[1 - r].npd && (chip[1 - r].reg[0x14] & 3)) || lf.on)
                violation("two fields at once");
            memset(iso, 0, sizeof iso);
            card_field_off();
        }
        c->reg[0x14] = v;
        break;
    default:
        c->reg[reg] = v;
    }
}

static uint8_t read_reg(uint32_t r, uint8_t reg)
{
    chip_t *c = &chip[r];
    uint8_t v;

    if (!r && fake_card_mode && fake_cm_read(reg, &v))
        return v;
    if (reg == 0x0F) {
        fake_cm_ready_reads++;
        return 0x00; /* an FM17580: extended register 19 reads 00, never ready */
    }
    settle(c);
    /* receiving: a foreign reader's bytes, or the receiver giving up */
    if (c->reg[1] == 0x08) {
        if (fake_hf_field && r == 0 && !c->level && now_us() - listen_since[r] >= 30000)
            c->fifo[c->level++] = 0x26;
        else if (fake_hf_idle && now_us() - listen_since[r] >= 20000)
            c->reg[1] = 0;
    }
    if (reg == 0x09) {
        uint8_t v = c->level ? c->fifo[0] ^ (fake_fifo_bad ? 1 : 0) : 0;
        if (c->level)
            memmove(c->fifo, c->fifo + 1, --c->level);
        return v;
    }
    return reg == 0x0A ? (uint8_t)c->level : c->reg[reg];
}

void plat_rf_npd(uint32_t r, bool high)
{
    chip_t *c = &chip[r];

    if (high != c->npd)
        trace(r, "chip %s", high ? "on" : "power-down");
    if (high && !c->npd) {
        power_up(c);
        if (lf.on)
            violation("a reader woken while the carrier is on");
    }
    if (!high && c->npd) {
        card_cut(r);
        memset(iso, 0, sizeof iso);
        card_field_off();
        if (c->reg[0x14] & 3)
            fake_nsc_field_off();
    }
    c->npd = high;
}

void plat_rf_spi(uint32_t r, const uint8_t *tx, uint8_t *rx, uint32_t n)
{
    bool there = chip[r].npd && !fake_chip_missing[r];

    spend(2 + 2 * n);
    memset(rx, 0xFF, n);
    if (!there)
        return;
    if (tx[0] & 0x80) {
        for (uint32_t i = 1; i < n; i++)
            rx[i] = read_reg(r, (uint8_t)((tx[i - 1] >> 1) & 0x3F));
    } else {
        for (uint32_t i = 1; i < n; i++)
            write_reg(r, (uint8_t)(tx[0] >> 1), tx[i]);
    }
}
