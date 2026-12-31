/* SPDX-License-Identifier: MIT */
/* Card mode of reader 1 (docs/SIMULATE.md): finding it, the ISO 14443-A card side, NSC by Transmit, and the job. */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "capture.h"
#include "capture_save.h"
#include "card.h"
#include "card_a.h"
#include "cardmode.h"
#include "cmd.h"
#include "fake.h"
#include "fake_cm.h"
#include "ff.h"
#include "fake_freq_hw.h"
#include "fake_nsc.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_test_hw.h"
#include "iso14443a.h"
#include "memcard.h"
#include "nsc.h"
#include "plat.h"
#include "reading.h"
#include "sectors.h"
#include "sim.h"
#include "volume.h"
#include "ui.h"

int cardmode_suite(void);
uint64_t now_us(void); /* fake_rf.c */

static long checks, failures;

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

/* ---- the card side alone ---- */

static uint32_t frame_of(card_a_t *a, const uint8_t *rx, uint32_t n, uint8_t *tx)
{
    return card_a_frame(a, rx, n, tx);
}

#define FRAME(a, tx, ...) frame_of(a, (const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}), tx)

static iso_id_t id_of(const uint8_t *uid, uint32_t n, uint8_t atqa0, uint8_t sak)
{
    iso_id_t id = {.uid_len = (uint8_t)n, .atqa = {atqa0, 0x00}, .sak = sak};

    memcpy(id.uid, uid, n);
    return id;
}

/* CRC_A of the SAK, as docs/spec/card_mode.md section 3 */
static void test_sak(void)
{
    static const uint8_t v[][3] = {{0x08, 0xB6, 0xDD}, {0x18, 0x37, 0xCD}, {0x20, 0xFC, 0x70},
                                   {0x28, 0xB4, 0xFC}, {0x00, 0xFE, 0x51}};
    static const uint8_t uid[4] = {0xDE, 0xAD, 0xBE, 0xEF};
    card_a_t a;
    uint8_t tx[CARD_A_TX];

    for (uint32_t i = 0; i < 5; i++) {
        iso_id_t id = id_of(uid, 4, 0x04, v[i][0]);
        CHECK(card_a_begin(&a, &id), "begin");
        CHECK(FRAME(&a, tx, 0x26) == 2 && tx[0] == 0x04 && !tx[1], "ATQA");
        CHECK(FRAME(&a, tx, 0x93, 0x20) == 5 && !memcmp(tx, (const uint8_t[]){0xDE, 0xAD, 0xBE, 0xEF, 0x22}, 5), "UID");
        CHECK(a.crc, "the select has a CRC");
        CHECK(FRAME(&a, tx, 0x93, 0x70, 0xDE, 0xAD, 0xBE, 0xEF, 0x22) == 3 && !memcmp(tx, v[i], 3), "SAK %02X: %02X %02X",
              v[i][0], tx[1], tx[2]);
        CHECK(a.state == CARD_A_ACTIVE && a.selects == 1 && a.crc, "selected");
    }
}

static void test_card_a(void)
{
    static const uint8_t u4[4] = {0x01, 0x02, 0x03, 0x04};
    static const uint8_t u7[7] = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    static const uint8_t u10[10] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A};
    card_a_t a;
    uint8_t tx[CARD_A_TX];

    for (uint32_t n = 0; n <= ISO_UID_MAX; n++) {
        iso_id_t id = id_of(u10, n, 0x04, 0x08);
        CHECK(card_a_begin(&a, &id) == (n == 4 || n == 7 || n == 10), "%u bytes", (unsigned)n);
    }

    /* 4 bytes: nothing before REQA or WUPA; unknown frames when idle stay silent */
    iso_id_t id = id_of(u4, 4, 0x04, 0x08);
    card_a_begin(&a, &id);
    CHECK(!FRAME(&a, tx, 0x93, 0x20) && a.state == CARD_A_IDLE, "anticollision while idle");
    CHECK(!FRAME(&a, tx, 0x30, 0x00) && a.state == CARD_A_IDLE, "read while idle");
    CHECK(!FRAME(&a, tx, 0x26, 0x00) && a.state == CARD_A_IDLE, "two bytes are no REQA");
    CHECK(FRAME(&a, tx, 0x52) == 2, "WUPA");
    /* a part of the UID is not answered bit by bit; the card stays ready */
    CHECK(!FRAME(&a, tx, 0x93, 0x25, 0x01) && a.state == CARD_A_READY, "NVB 25");
    CHECK(!FRAME(&a, tx, 0x93, 0x41, 0x01, 0x02, 0x01) && a.state == CARD_A_READY, "NVB 41");
    CHECK(!FRAME(&a, tx, 0x95, 0x20) && a.state == CARD_A_IDLE, "level 2 of a 4-byte UID");
    CHECK(FRAME(&a, tx, 0x26) == 2 && FRAME(&a, tx, 0x93, 0x20) == 5, "again");
    CHECK(!FRAME(&a, tx, 0x93, 0x70, 0x01, 0x02, 0x03, 0x05, 0x04) && a.state == CARD_A_IDLE && !a.crc,
          "another UID's select");
    CHECK(FRAME(&a, tx, 0x26) == 2 && FRAME(&a, tx, 0x93, 0x20) == 5 &&
              FRAME(&a, tx, 0x93, 0x70, 0x01, 0x02, 0x03, 0x04, 0x04) == 3 && a.selects == 1,
          "select");
    /* anything after the selection: no answer, back to idle */
    CHECK(!FRAME(&a, tx, 0x60, 0x04) && a.state == CARD_A_IDLE && !a.crc, "login");
    CHECK(FRAME(&a, tx, 0x26) == 2 && FRAME(&a, tx, 0x93, 0x20) == 5 &&
              FRAME(&a, tx, 0x93, 0x70, 0x01, 0x02, 0x03, 0x04, 0x04, 0xAA, 0xBB) == 3,
          "a select with its CRC left");
    CHECK(FRAME(&a, tx, 0x26) == 2 && a.state == CARD_A_READY, "REQA while selected starts again");
    CHECK(FRAME(&a, tx, 0x93, 0x20) == 5 && FRAME(&a, tx, 0x93, 0x70, 0x01, 0x02, 0x03, 0x04, 0x04) == 3, "select");
    CHECK(!FRAME(&a, tx, 0x50, 0x00) && a.state == CARD_A_HALT && !a.crc, "HLTA");
    CHECK(!FRAME(&a, tx, 0x26) && a.state == CARD_A_HALT, "REQA while halted");
    CHECK(!FRAME(&a, tx, 0x93, 0x20) && a.state == CARD_A_HALT, "anticollision while halted");
    CHECK(FRAME(&a, tx, 0x52) == 2 && a.state == CARD_A_READY && a.halted, "WUPA wakes it");
    CHECK(!FRAME(&a, tx, 0xE0, 0x50) && a.state == CARD_A_HALT, "back to halt");
    CHECK(FRAME(&a, tx, 0x52) == 2 && FRAME(&a, tx, 0x93, 0x20) == 5 &&
              FRAME(&a, tx, 0x93, 0x70, 0x01, 0x02, 0x03, 0x04, 0x04) == 3 && a.selects == 4,
          "selected after a WUPA: %u", (unsigned)a.selects);
    CHECK(!FRAME(&a, tx, 0x30, 0x00) && a.state == CARD_A_HALT, "a read after: halted again");
    card_a_field_off(&a);
    CHECK(FRAME(&a, tx, 0x26) == 2 && !a.halted, "the field off forgets the halt");

    /* 7 bytes: cascade tag, SAK 04, then level 2 */
    id = id_of(u7, 7, 0x44, 0x00);
    card_a_begin(&a, &id);
    CHECK(FRAME(&a, tx, 0x26) == 2 && tx[0] == 0x44, "ATQA 44");
    CHECK(FRAME(&a, tx, 0x93, 0x20) == 5 && !memcmp(tx, (const uint8_t[]){0x88, 0x04, 0x11, 0x22, 0x88 ^ 0x04 ^ 0x11 ^ 0x22}, 5),
          "level 1: %02X %02X %02X %02X %02X", tx[0], tx[1], tx[2], tx[3], tx[4]);
    uint16_t crc = iso_crc_a((const uint8_t[]){0x04}, 1);
    CHECK(FRAME(&a, tx, 0x93, 0x70, 0x88, 0x04, 0x11, 0x22, 0xBF) == 3 && tx[0] == 0x04 && tx[1] == (uint8_t)crc &&
              tx[2] == crc >> 8 && !a.crc && a.state == CARD_A_READY && !a.selects,
          "SAK 04");
    CHECK(!FRAME(&a, tx, 0x93, 0x20) && a.state == CARD_A_IDLE, "level 1 again is not level 2");
    FRAME(&a, tx, 0x26);
    FRAME(&a, tx, 0x93, 0x20);
    FRAME(&a, tx, 0x93, 0x70, 0x88, 0x04, 0x11, 0x22, 0xBF);
    CHECK(FRAME(&a, tx, 0x95, 0x20) == 5 && !memcmp(tx, (const uint8_t[]){0x33, 0x44, 0x55, 0x66, 0x33 ^ 0x44 ^ 0x55 ^ 0x66}, 5),
          "level 2");
    crc = iso_crc_a((const uint8_t[]){0x00}, 1);
    CHECK(FRAME(&a, tx, 0x95, 0x70, 0x33, 0x44, 0x55, 0x66, 0x33 ^ 0x44 ^ 0x55 ^ 0x66) == 3 && !tx[0] &&
              tx[1] == (uint8_t)crc && a.state == CARD_A_ACTIVE && a.selects == 1,
          "SAK 00");

    /* 10 bytes: two cascade tags */
    id = id_of(u10, 10, 0x84, 0x0C); /* a SAK with the cascade bit set has it cleared at the end */
    card_a_begin(&a, &id);
    FRAME(&a, tx, 0x52);
    CHECK(FRAME(&a, tx, 0x93, 0x20) == 5 && tx[0] == 0x88 && tx[1] == 1, "10: level 1");
    CHECK(FRAME(&a, tx, 0x93, 0x70, 0x88, 0x01, 0x02, 0x03, 0x88 ^ 1 ^ 2 ^ 3) == 3 && tx[0] == 0x04, "10: SAK 04");
    CHECK(FRAME(&a, tx, 0x95, 0x20) == 5 && tx[0] == 0x88 && tx[1] == 4, "10: level 2");
    CHECK(FRAME(&a, tx, 0x95, 0x70, 0x88, 0x04, 0x05, 0x06, 0x88 ^ 4 ^ 5 ^ 6) == 3 && tx[0] == 0x04, "10: SAK 04 again");
    CHECK(FRAME(&a, tx, 0x97, 0x20) == 5 && tx[0] == 7 && tx[3] == 10, "10: level 3");
    CHECK(FRAME(&a, tx, 0x97, 0x70, 0x07, 0x08, 0x09, 0x0A, 7 ^ 8 ^ 9 ^ 10) == 3 && tx[0] == 0x08 && a.selects == 1,
          "10: selected, SAK %02X", tx[0]);
}

/* ---- the unit ---- */

static void run(uint32_t ms) /* the main loop and the interrupt */
{
    for (uint32_t i = 0; i < ms; i++) {
        fake_cm_run(1000);
        app_step(fake_now, true);
        cmd_step();
    }
}

static const char *say(const char *line)
{
    out_len = 0;
    out[0] = 0;
    while (*line)
        cmd_byte((uint8_t)*line++);
    cmd_byte('\n');
    for (uint32_t i = 0; cmd_busy() && i < 10000; i++)
        run(1);
    return out;
}

#define HAS(line, part) CHECK(strstr(say(line), part) != NULL, "%s: %s", line, out)
#define OK(line)        HAS(line, "ok\r\n")

static void unit(bool card_mode)
{
    static uint8_t made[0x240000];
    static bool have;

    fake_arm(-1, 0);
    memset(spi, 0xFF, sizeof spi);
    memset(iflash, 0xFF, sizeof iflash);
    fake_plat_reset();
    fake_rf_reset();
    fake_test_hw_reset();
    fake_freq_reset();
    fake_now = 1000;
    if (!have) {
        app_init();
        app_setup();
        for (int i = 0; i < 100000 && job_running() != JOB_NONE; i++)
            app_step(fake_now += 10, true);
        memcpy(made, spi, sizeof made);
        have = true;
    }
    memcpy(spi, made, sizeof made);
    fake_now = 1000;
    fake_card_mode = card_mode;
    app_init();
    cmd_init();
}

static void stopped(const char *what)
{
    CHECK(!sim_busy() && !fake_cm_ticking() && fake_all_off(), "still on after %s", what);
}

/* reader 1 for card mode: by READ's readers check, by opening the page, by a start */
static void test_detect(void)
{
    unit(true);
    CHECK(cm_known() == CM_UNKNOWN, "known at the start");
    HAS("readers", "reader 1 version 88 88 88 fifo ok card mode yes\r\nreader 2 version A1 A1 A1 fifo ok\r\nok");
    CHECK(cm_known() == CM_YES && fake_all_off(), "yes");
    unit(false);
    uint32_t t = fake_now;
    HAS("readers", "reader 1 version A1 A1 A1 fifo ok card mode no\r\n");
    CHECK(cm_known() == CM_NO && fake_cm_ready_reads == 64 && fake_now - t < 40, "no: %u reads, %u ms",
          (unsigned)fake_cm_ready_reads, (unsigned)(fake_now - t));

    /* opening the page finds out, once; the page itself is in the UI's tests */
    for (uint32_t yes = 0; yes < 2; yes++) {
        unit(yes);
        OK("edit new 1k");
        sim_probe();
        run(40);
        CHECK(cm_known() == (yes ? CM_YES : CM_NO) && fake_all_off() && !fake_violations, "page: %u", (unsigned)cm_known());
        HAS("simulate", yes ? "card iso14443a 01020304\r\n" : "card Needs a reader chip with card mode.\r\n");
        HAS("simulate", yes ? "chip card mode\r\n" : "chip no card mode\r\n");
        uint32_t reads = fake_cm_ready_reads;
        sim_probe();
        run(40);
        CHECK(fake_cm_ready_reads == reads, "found out again");
    }

    /* nor for a 125 kHz tag, nor while something else has the readers */
    unit(false);
    OK("edit new em4100");
    sim_probe();
    run(40);
    CHECK(cm_known() == CM_UNKNOWN && !fake_cm_ready_reads, "for EM4100");
    unit(false);
    OK("edit new nsc");
    sim_probe();
    OK("detect");
    run(40);
    CHECK(!fake_cm_ready_reads && !fake_violations, "beside DETECT");
    OK("read stop");
    run(80);
    CHECK(cm_known() == CM_NO && fake_all_off() && !fake_violations, "after DETECT: %u", (unsigned)cm_known());

    /* no chip: not known, nothing held */
    unit(false);
    fake_chip_missing[0] = true;
    OK("edit new 1k");
    sim_probe();
    run(40);
    CHECK(cm_known() == CM_UNKNOWN && fake_all_off(), "no chip");
    HAS("simulate start", "ok");
    run(40);
    HAS("simulate", "state no reader\r\n");
    stopped("no chip");
}

/* the FM17580: an ISO card is refused after the first try, NSC goes as before by PC9 */
static void test_without(void)
{
    unit(false);
    OK("edit new 1k");
    HAS("simulate", "chip unknown\r\n");
    OK("simulate start");
    run(40);
    HAS("simulate", "state no card mode\r\n");
    HAS("simulate", "card Needs a reader chip with card mode.\r\n");
    HAS("simulate start", "error Needs a reader chip with card mode.");
    stopped("no card mode");

    unit(false);
    OK("edit new nsc");
    OK("edit id 1234567890");
    OK("simulate start");
    run(40);
    CHECK(fake_sim.on && fake_sim.nsc && !fake_cm_ticking(), "PC9");
    HAS("simulate", "chip no card mode\r\nunsent 0\r\nok");
    uint32_t reads = fake_cm_ready_reads;
    OK("simulate stop");
    OK("simulate start");
    run(40);
    CHECK(fake_sim.on && fake_cm_ready_reads == reads, "known: no new look");
    OK("simulate stop");
    stopped("PC9");
}

static bool chip_is(uint8_t reg, uint8_t v)
{
    uint8_t tx[2] = {(uint8_t)((reg << 1) | 0x80), 0}, rx[2];

    plat_rf_spi(0, tx, rx, 2);
    return rx[1] == v;
}

/* NSC by Transmit: the frame three times, again as soon as it ended */
static void test_nsc(void)
{
    static const uint8_t id[NSC_ID] = {0x58, 0x00, 0x85, 0x66, 0xDB};
    uint8_t frame[NSC_FRAME];

    nsc_frame(id, frame);
    unit(true);
    OK("edit new nsc");
    OK("edit id 58008566DB");
    OK("simulate start");
    run(20);
    CHECK(sim_card_mode() && fake_cm_ticking() && fake_cm_every() == CM_TICK_US && !fake_sim.on, "card mode");
    CHECK(chip_is(0x0C, 0x00) && chip_is(0x26, 0x55) && chip_is(0x12, 0x12) && chip_is(0x13, 0x00) &&
              chip_is(0x14, 0x80) && chip_is(0x1C, 0x92) && chip_is(0x23, 0x2F) && chip_is(0x18, 0x85),
          "set up");
    uint32_t from = fake_cm_sent_n;
    run(100);
    uint32_t n = fake_cm_sent_n - from, worst = 0;
    CHECK(n > 70 && n < 90, "%u bursts in 100 ms", (unsigned)n);
    for (uint32_t i = from; i < fake_cm_sent_n && i < FAKE_CM_SENT; i++) {
        const fake_cm_sent_t *s = &fake_cm_sent[i];
        bool same = s->n == 3 * NSC_FRAME;
        for (uint32_t k = 0; same && k < 3; k++)
            same = !memcmp(s->data + k * NSC_FRAME, frame, NSC_FRAME);
        CHECK(same && s->tx_mode == 0x12 && s->rx_mode == 0x00 && s->rf_cfg == 0x55, "burst %u", (unsigned)i);
        if (i > from) {
            uint32_t gap = (uint32_t)(s->us - fake_cm_sent[i - 1].ends);
            worst = gap > worst ? gap : worst;
        }
    }
    CHECK(worst <= CM_TICK_US + 80, "gap %u us", (unsigned)worst); /* the fake's bus: 2 us a byte */
    printf("  cardmode: NSC bursts %u us apart at most\n", (unsigned)worst);
    HAS("simulate", "chip card mode\r\nunsent 0\r\nok");
    char want[40];
    cm_counts_t k;
    cm_counts(&k);
    snprintf(want, sizeof want, "frames %u\r\n", (unsigned)(3 * k.bursts));
    HAS("simulate", want);
    HAS("detect", "busy");
    HAS("edit id 0000000000", "busy");

    /* a Transmit that does not end: again after 5 ms */
    fake_cm_stuck = true;
    from = fake_cm_sent_n;
    run(30);
    CHECK(fake_cm_sent_n - from >= 5 && fake_cm_sent_n - from <= 7, "%u tries", (unsigned)(fake_cm_sent_n - from));
    HAS("simulate", "unsent ");
    fake_cm_stuck = false;
    OK("simulate stop");
    stopped("NSC");
    HAS("simulate", "state idle\r\n");
    CHECK(!fake_violations, "%u violations", (unsigned)fake_violations);

    /* reading afterwards is as ever */
    fake_nsc_card(id);
    OK("read ok");
    run(5000);
    HAS("card", "id 58008566DB");
}

/* ---- a reader as hf 14a reader -@ ---- */

static const uint8_t sel_cmd[3] = {0x93, 0x95, 0x97};

static struct {
    iso_id_t id;
    uint32_t level, step, selects, wrong, late, worst_after;
    uint32_t then;   /* after the select: 0 nothing, 1 a read 30 00, 2 HLTA then REQA */
    uint32_t stop_at; /* step at which it falls silent for a while, 0 never */
    bool partial;     /* an anticollision with a part of the UID first */
    bool on;
    bool login;       /* after the select, a Mifare login (60 block) instead of a WUPA */
    bool awaiting;    /* the next answer is the card's 4-byte number */
    uint8_t block;
    uint32_t logins;              /* logins done, stops at 2 */
    uint8_t saw_nt[2][4], ans[2][8]; /* the number the reader saw, and the {nr}{ar} it sent */
} rdr;

static void wupa(uint64_t at)
{
    fake_cm_frame(at, (const uint8_t[]){0x52}, 1, 7, false);
    rdr.step = 0;
    rdr.level = 0;
}

static void expect_part(const fake_cm_sent_t *a, uint8_t part[5])
{
    uint32_t l = rdr.level, levels = rdr.id.uid_len == 4 ? 1 : rdr.id.uid_len == 7 ? 2 : 3;
    const uint8_t *u = rdr.id.uid + 3 * l;

    if (l + 1 < levels) {
        part[0] = 0x88;
        memcpy(part + 1, u, 3);
    } else {
        memcpy(part, u, 4);
    }
    part[4] = (uint8_t)(part[0] ^ part[1] ^ part[2] ^ part[3]);
    if (a->n != 5 || memcmp(a->data, part, 5))
        rdr.wrong++;
}

/* an answer has gone out: the next frame 150 us later, a WUPA 5 ms after a frame left unanswered */
static void reader(const fake_cm_sent_t *a)
{
    uint64_t next = a->ends + 150;
    uint8_t part[5], f[7];

    if (!rdr.on)
        return;
    fake_cm_drop();
    rdr.worst_after = a->after_us > rdr.worst_after ? a->after_us : rdr.worst_after;
    rdr.late += a->after_us > 80;
    if (rdr.awaiting) { /* the card's 4-byte number; record it and send the 8-byte {nr}{ar} */
        if (a->n == 4)
            memcpy(rdr.saw_nt[rdr.logins], a->data, 4);
        else
            rdr.wrong++;
        fake_cm_frame(next, rdr.ans[rdr.logins], 8, 0, false); /* no CRC, as a login answer */
        rdr.awaiting = false;
        rdr.logins++;
        if (rdr.logins < 2)
            wupa(next + 5000); /* the card stores the 8 bytes and sends nothing: drive the next login */
        return;
    }
    if (rdr.stop_at && rdr.step == rdr.stop_at) {
        rdr.stop_at = 0;
        expect_part(a, part);
        f[0] = sel_cmd[rdr.level];
        f[1] = 0x70;
        memcpy(f + 2, part, 5);
        fake_cm_frame(next + 20000, f, 7, 0, true); /* gone a while: the card forgot, its select is not answered */
        wupa(next + 30000);
        return;
    }
    switch (rdr.step) {
    case 0: /* ATQA */
        if (a->n != 2 || memcmp(a->data, rdr.id.atqa, 2))
            rdr.wrong++;
        if (rdr.partial) { /* not answered, then the whole level */
            rdr.partial = false;
            fake_cm_frame(next, (const uint8_t[]){sel_cmd[0], 0x21, rdr.id.uid_len == 4 ? rdr.id.uid[0] : 0x88}, 3, 1, false);
            next += 1000;
        }
        fake_cm_frame(next, (const uint8_t[]){sel_cmd[rdr.level], 0x20}, 2, 0, false);
        rdr.step = 1;
        break;
    case 1: /* a part of the UID */
        expect_part(a, part);
        f[0] = sel_cmd[rdr.level];
        f[1] = 0x70;
        memcpy(f + 2, part, 5);
        fake_cm_frame(next, f, 7, 0, true);
        rdr.step = 2;
        break;
    default: { /* SAK */
        uint16_t crc = iso_crc_a(a->data, 1);
        if (a->n != 3 || a->data[1] != (uint8_t)crc || a->data[2] != crc >> 8)
            rdr.wrong++;
        if (a->data[0] & 0x04) {
            rdr.level++;
            fake_cm_frame(next, (const uint8_t[]){sel_cmd[rdr.level], 0x20}, 2, 0, false);
            rdr.step = 1;
            break;
        }
        if (a->data[0] != (rdr.id.sak & ~0x04))
            rdr.wrong++;
        rdr.selects++;
        if (rdr.login) { /* a Mifare login after the select, then await the number */
            fake_cm_frame(next, (const uint8_t[]){0x60, rdr.block}, 2, 0, true);
            rdr.awaiting = true;
            break;
        }
        if (rdr.then == 1) {
            fake_cm_frame(next, (const uint8_t[]){0x30, 0x00}, 2, 0, true); /* not answered */
            wupa(next + 5000);
        } else if (rdr.then == 2) {
            fake_cm_frame(next, (const uint8_t[]){0x50, 0x00}, 2, 0, true);
            fake_cm_frame(next + 1000, (const uint8_t[]){0x26}, 1, 7, false); /* halted: not answered */
            wupa(next + 6000);
        } else {
            wupa(next + 1000);
        }
    }
    }
}

static void iso_in_memory(bool card_mode, const char *uid)
{
    char line[48];

    unit(card_mode);
    OK("edit new 1k");
    snprintf(line, sizeof line, "edit uid %s", uid);
    OK(line);
    memset(&rdr, 0, sizeof rdr);
    rdr.id = memcard()->id;
    rdr.on = true;
    fake_cm_reader = reader;
}

static uint32_t selects(void)
{
    cm_counts_t k;

    cm_counts(&k);
    return k.selects;
}

static void test_iso(void)
{
    iso_in_memory(true, "DEADBEEF");
    HAS("simulate", "card iso14443a DEADBEEF\r\n");
    HAS("simulate start 125", "error ISO 14443-A is 13.56 MHz only");
    OK("simulate start");
    HAS("simulate", "state sending\r\n");
    run(20);
    CHECK(sim_card_mode() && fake_cm_ticking(), "answering");
    CHECK(chip_is(0x0C, 0x00) && chip_is(0x26, 0x55) && chip_is(0x12, 0x00) && chip_is(0x14, 0x80) &&
              chip_is(0x01, 0x08), "set up, receiving");
    wupa(now_us() + 1000);
    run(1000);
    CHECK(rdr.selects > 150 && !rdr.wrong && !rdr.late && !fake_cm_lost, "%u selects, %u wrong, %u late, %u lost",
          (unsigned)rdr.selects, (unsigned)rdr.wrong, (unsigned)rdr.late, (unsigned)fake_cm_lost);
    CHECK(selects() - rdr.selects <= 1, "counted %u of %u", (unsigned)selects(), (unsigned)rdr.selects); /* a SAK on air */
    cm_counts_t k;
    cm_counts(&k);
    CHECK(k.react_us > 5 && k.react_us < 45, "seen to Transmit %u us", (unsigned)k.react_us);
    printf("  cardmode: frame end to Transmit %u us at most, seen to Transmit %u us\n", (unsigned)rdr.worst_after,
           (unsigned)k.react_us);
    CHECK(fake_cm_sent_n && fake_cm_sent[1].rx_mode == 0x00 && fake_cm_sent[2].rx_mode == 0x80, "13 changes after");
    char want[48];
    snprintf(want, sizeof want, "selects %u\r\n", (unsigned)k.selects);
    HAS("simulate", want);
    snprintf(want, sizeof want, "frames %u\r\n", (unsigned)k.answers);
    HAS("simulate", want);
    HAS("simulate", "chip card mode\r\nunsent 0\r\nheard ");
    HAS("simulate", "react ");
    static const char *const no[] = {"detect", "read ok", "write look", "readers", "edit uid 01020304", "nsc raw"};
    for (uint32_t i = 0; i < sizeof no / sizeof no[0]; i++)
        HAS(no[i], "busy");
    OK("simulate stop");
    stopped("stop");
    CHECK(!fake_violations, "%u violations", (unsigned)fake_violations);

    /* after the select: a read is not answered, the reader starts again */
    iso_in_memory(true, "01020304");
    rdr.then = 1;
    OK("simulate start");
    run(20);
    wupa(now_us() + 100);
    run(200);
    CHECK(rdr.selects > 20 && !rdr.wrong && !rdr.late, "%u selects with a read", (unsigned)rdr.selects);
    for (uint32_t i = 0; i < fake_cm_sent_n && i < FAKE_CM_SENT; i++)
        CHECK(fake_cm_sent[i].n != 18 && fake_cm_sent[i].n != 16, "a read answered");
    OK("simulate stop");

    /* HLTA: a REQA is not answered, a WUPA is */
    iso_in_memory(true, "01020304");
    rdr.then = 2;
    OK("simulate start");
    run(20);
    wupa(now_us() + 100);
    run(200);
    CHECK(rdr.selects > 20 && !rdr.wrong && !rdr.late, "%u selects with HLTA", (unsigned)rdr.selects);
    OK("simulate stop");

    /* a part of the UID first, then the whole */
    iso_in_memory(true, "01020304");
    rdr.partial = true;
    OK("simulate start");
    run(20);
    wupa(now_us() + 100);
    run(100);
    CHECK(rdr.selects > 5 && !rdr.wrong, "%u selects after a part", (unsigned)rdr.selects);
    OK("simulate stop");

    /* a reader that stops after the anticollision */
    iso_in_memory(true, "01020304");
    rdr.stop_at = 1;
    OK("simulate start");
    run(20);
    wupa(now_us() + 100);
    run(200);
    CHECK(rdr.selects > 5 && !rdr.wrong && fake_cm_sent_n > 2 && fake_cm_sent[2].n == 2,
          "%u selects, the select out of turn answered", (unsigned)rdr.selects);
    OK("simulate stop");

    /* 7 and 10 bytes */
    static const char *const uids[] = {"7 bytes", "10 bytes"};
    static const uint8_t long_uid[10] = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99};
    for (uint32_t i = 0; i < 2; i++) {
        iso_in_memory(true, "01020304");
        memcard_writable()->id.uid_len = i ? 10 : 7; /* edit keeps the length of a 1K */
        memcpy(memcard_writable()->id.uid, long_uid, 10);
        rdr.id = memcard()->id;
        OK("simulate start");
        run(20);
        wupa(now_us() + 100);
        run(200);
        CHECK(rdr.selects > 15 && !rdr.wrong && !rdr.late, "%u bytes: %u selects, %u wrong",
              (unsigned)rdr.id.uid_len, (unsigned)rdr.selects, (unsigned)rdr.wrong);
        OK("simulate stop");
        stopped(uids[i]);
    }

    /* a UID that cannot be */
    iso_in_memory(true, "01020304");
    memcard_writable()->id.uid_len = 5;
    HAS("simulate start", "error This UID cannot be simulated.");
    CHECK(!fake_cm_ticking(), "started");
    CHECK(!fake_violations, "%u violations", (unsigned)fake_violations);
}

/* 5 minutes, and what else stops it */
static void test_ends(void)
{
    iso_in_memory(true, "01020304");
    OK("simulate start");
    run(20);
    for (uint32_t i = 0; i < SIM_LIMIT_MS / 10; i++)
        app_step(fake_now += 10, true); /* the interrupt need not run for it */
    stopped("5 minutes");
    HAS("simulate", "state ended\r\n");
    HAS("simulate", "seconds 300\r\n");

    static const char *const ends[] = {"off", "reboot", "format ok", "edit new 1k ok", "simulate stop"};
    for (uint32_t i = 0; i < sizeof ends / sizeof ends[0]; i++) {
        iso_in_memory(true, "01020304");
        OK("simulate start");
        run(30);
        CHECK(sim_card_mode(), "%s: not sending", ends[i]);
        say(ends[i]);
        if (!strncmp(ends[i], "edit", 4))
            OK("simulate stop");
        run(20);
        stopped(ends[i]);
    }

    /* stopped while the chip still boots */
    iso_in_memory(true, "01020304");
    OK("simulate start");
    run(3);
    OK("simulate stop");
    run(30);
    stopped("an early stop");
    CHECK(!fake_violations, "%u violations", (unsigned)fake_violations);
}

/* ---- capture keys: a full login recorded through the card side, then saved (docs/KEYS.md) ---- */

static char captured[1024];

static bool read_captured(void)
{
    static FIL f;
    UINT n = 0;
    bool ok = volume_mount() && f_open(&f, CAPTURE_FILE, FA_READ) == FR_OK &&
              f_read(&f, captured, sizeof captured - 1, &n) == FR_OK;

    captured[n] = 0;
    volume_unmount();
    return ok;
}

static void test_capture(void)
{
    static const uint8_t a0[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    static const uint8_t a1[8] = {0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00};
    cm_counts_t kc;

    iso_in_memory(true, "DEADBEEF");
    fake_usb = false; /* no PC: the drive write need not wait */
    HAS("readers", "card mode yes\r\n");
    CHECK(cm_known() == CM_YES, "card mode found");
    rdr.login = true;
    rdr.block = 0x04;
    memcpy(rdr.ans[0], a0, 8);
    memcpy(rdr.ans[1], a1, 8);
    OK("capture start");
    run(20);
    CHECK(sim_card_mode() && fake_cm_ticking(), "answering as a card");
    wupa(now_us() + 1000);
    run(200);
    CHECK(rdr.logins == 2 && !rdr.wrong, "%u logins driven, %u wrong", (unsigned)rdr.logins, (unsigned)rdr.wrong);
    CHECK(capture_count() == 2, "two logins stored: %u", (unsigned)capture_count());
    for (uint32_t i = 0; i < 2 && i < capture_count(); i++) {
        const capture_login_t *l = capture_login(i);
        CHECK(l->cmd[0] == 0x60 && l->cmd[1] == 0x04, "login %u command %02X %02X", (unsigned)i, l->cmd[0], l->cmd[1]);
        CHECK(!memcmp(l->nt, rdr.saw_nt[i], 4), "login %u number as sent on air", (unsigned)i);
        CHECK(!memcmp(l->answer, rdr.ans[i], 8), "login %u {nr}{ar}", (unsigned)i);
    }
    cm_counts(&kc);
    CHECK(kc.react_us > 0 && kc.react_us < 45, "number seen to Transmit %u us", (unsigned)kc.react_us);
    printf("  cardmode: capture %u logins, number react %u us\n", (unsigned)capture_count(), (unsigned)kc.react_us);

    OK("capture stop");
    for (uint32_t i = 0; i < 60000 && capture_save_busy(); i++) {
        app_step(++fake_now, true);
        if (!app_medium_present())
            app_medium_refused();
    }
    CHECK(!capture_save_busy(), "saved");
    stopped("capture");
    CHECK(read_captured(), "the file is there");
    CHECK(strstr(captured, "uid block key nt nr ar"), "a column header:\n%s", captured);
    CHECK(strstr(captured, "DEADBEEF 04 A ") && strstr(captured, " 11223344 55667788\r\n"), "login A:\n%s", captured);
    CHECK(strstr(captured, " 99AABBCC DDEEFF00\r\n"), "login B:\n%s", captured);
    CHECK(!fake_violations, "%u violations", (unsigned)fake_violations);
}

/* one login straight into the running session */
static void one_login(void)
{
    static const uint8_t answer[CAPTURE_ANSWER] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    uint8_t nt[4];

    CHECK(capture_after_select((const uint8_t[]){0x60, 0x04}, 2, nt) == CAPTURE_NONCE, "a login");
    capture_reader_answer(answer);
}

static void capturing(void)
{
    iso_in_memory(true, "DEADBEEF");
    fake_usb = false;
    OK("capture start");
    run(30);
    CHECK(sim_card_mode() && capture_active(), "capturing");
}

/* whatever ends the card side: the store closed, the logins in the file */
static void test_capture_ends(void)
{
    static const char *const ends[] = {"5 minutes", "off", "reboot", "format ok", "another card", "capture stop"};

    for (uint32_t i = 0; i < sizeof ends / sizeof ends[0]; i++) {
        capturing();
        one_login();
        if (!i) {
            for (uint32_t t = 0; t < SIM_LIMIT_MS / 10; t++)
                app_step(fake_now += 10, true);
        } else if (i == 4) {
            memcard_new();
            run(2);
        } else {
            say(ends[i]);
            run(2);
        }
        CHECK(!capture_active(), "%s: still capturing", ends[i]);
        CHECK((job_running() == JOB_FORMAT) == (i == 3), "%s: the format goes first", ends[i]);
        stopped(ends[i]);
        HAS("capture", "state idle\r\n");
        if (capture_save_busy())
            HAS("capture start", "error busy");
        CHECK(capture_count() == 1, "%s: login kept", ends[i]);
        for (uint32_t t = 0; t < 60000 && (capture_save_busy() || job_running() != JOB_NONE); t++) {
            app_step(++fake_now, true);
            CHECK(!capture_save_busy() || !(fake_offs + fake_reboots), "%s: before the save's end", ends[i]);
        }
        HAS("capture", "saved Saved logs/captured.txt\r\n");
        CHECK(read_captured() && strstr(captured, " 11223344 55667788\r\n"), "%s: %s", ends[i], captured);
        sim_stop();
        CHECK(!capture_save_busy(), "%s: saved twice", ends[i]);
        run(500);
        CHECK(fake_offs == (i == 1) && fake_reboots == (i == 2), "%s: off %d, restart %d", ends[i], fake_offs, fake_reboots);
    }

    /* nothing recorded: nothing written */
    capturing();
    OK("capture stop");
    CHECK(!capture_active() && !capture_save_busy() && !read_captured(), "no logins");

    /* the PC writes: switching off waits for the save */
    static uint8_t sector[DRIVE_SECTOR_SIZE];
    capturing();
    one_login();
    fake_usb = true;
    CHECK(drive_read(1500, sector) && app_usb_write(1500, sector), "PC write");
    say("off");
    for (uint32_t t = 0; t < 20000 && !fake_offs; t++) {
        app_step(++fake_now, true);
        if (!app_medium_present())
            app_medium_refused();
    }
    CHECK(fake_offs == 1 && read_captured() && strstr(captured, " 11223344 55667788\r\n"), "off with a PC: %s", captured);

    /* no drive: said, by the command too */
    unit(true);
    memset(spi, 0xFF, sizeof spi);
    app_init();
    fake_usb = false;
    OK("capture start");
    run(30);
    one_login();
    HAS("capture stop", "error Not saved: no drive");
    CHECK(!capture_active() && !capture_save_busy(), "no drive");
    CHECK(!fake_violations, "%u violations", (unsigned)fake_violations);
}

/* a bare "capture start" finds card mode itself, with no "readers" first (docs/KEYS.md) */
static void test_capture_detect(void)
{
    /* from the unknown state the start boots reader 1, finds card mode and begins */
    unit(true);
    fake_usb = false;
    CHECK(cm_known() == CM_UNKNOWN, "unknown at the start");
    HAS("capture start", "ok");
    CHECK(cm_known() == CM_YES, "card mode found by the start");
    run(20);
    CHECK(sim_card_mode() && fake_cm_ticking(), "answering as a card");
    OK("capture stop");
    run(5);
    stopped("a start that found card mode");

    /* an FM17580: the start finds no card mode and refuses, nothing left on */
    unit(false);
    CHECK(cm_known() == CM_UNKNOWN, "unknown at the start");
    HAS("capture start", "error Needs a reader chip with card mode.");
    CHECK(cm_known() == CM_NO && fake_all_off(), "no card mode found by the start");
    stopped("a start that found no card mode");

    /* while a job has the readers: refused at once, no detection, known untouched */
    unit(false);
    OK("detect");
    run(5);
    HAS("capture start", "error busy");
    CHECK(cm_known() == CM_UNKNOWN && !fake_cm_ready_reads, "busy: not found out");
    OK("read stop");
    run(80);
    stopped("busy");
    CHECK(!fake_violations, "%u violations", (unsigned)fake_violations);
}

int cardmode_suite(void)
{
    test_sak();
    test_card_a();
    test_detect();
    test_without();
    test_nsc();
    test_iso();
    test_ends();
    test_capture();
    test_capture_detect();
    test_capture_ends();
    CHECK(!fake_violations, "%u violations", (unsigned)fake_violations);
    printf("  cardmode: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}
