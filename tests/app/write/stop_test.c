/* SPDX-License-Identifier: MIT */
/* What ends a 13.56 MHz write from outside, at every point of it: no half-written block, nothing
 * new started, WRITE again completes, and app.c does not wait. */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "card.h"
#include "cmd.h"
#include "erase.h"
#include "fake_nsc.h"
#include "fake_nt.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "memcard.h"
#include "mfc.h"
#include "reading.h"
#include "write.h"
#include "write_int.h"

int stop_suite(void);
const char *lfx_t_say(const char *line); /* lfx_test.c: the command on a whole unit */
void lfx_t_unit(void);
card_t memory_of(nt_type_t type); /* ntag_test.c */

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

enum { J_CLASSIC, J_GEN1A, J_PHONE, J_ERASE, J_NTAG, J_NSCK, JOBS };
static const char *const job_names[JOBS] = {"classic", "gen1a", "phone", "erase", "ntag", "nsck"};

enum { T_OFF, T_REBOOT, T_RECOVERY, T_KEY, T_CARD, T_STOP, T_BACK, TRIGGERS };
static const char *const trigger_names[TRIGGERS] = {"off",        "reboot",     "recovery", "power key",
                                                    "card changed", "write stop", "BACK"};

static card_t memory, other, nt_memory;
static const uint8_t mem_uid[4] = {0x11, 0x22, 0x33, 0x44};
static const uint8_t nsc_id[5] = {0x0F, 0x03, 0x68, 0x56, 0x8B};
static const uint8_t nsck_uid[7] = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66};

static uint8_t before[4096], nt_before[sizeof fake_nt.mem];
static uint32_t longest; /* ms from the trigger until the write let go */

static void wait1(void)
{
    app_step(++fake_now, true);
}

static void classic_memory(void)
{
    static const uint8_t key_a[6] = {0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6}, key_b[6] = {0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6};
    static const uint8_t access[4] = {0xFF, 0x07, 0x80, 0x69};

    memset(&memory, 0, sizeof memory);
    memory.kind = CARD_CLASSIC;
    memory.type = MFC_1K;
    memory.id.uid_len = 4;
    memcpy(memory.id.uid, mem_uid, 4);
    memory.id.sak = 0x08;
    memory.id.atqa[0] = 0x04;
    for (uint32_t i = 0; i < 1024; i++)
        memory.data[i] = (uint8_t)(i * 3 + 5);
    memcpy(memory.data, mem_uid, 4);
    memory.data[4] = 0x11 ^ 0x22 ^ 0x33 ^ 0x44;
    for (uint32_t s = 0; s < 16; s++) {
        uint8_t *t = memory.data + 64 * s + 48;
        memcpy(t, key_a, 6);
        memcpy(t + 6, access, 4);
        memcpy(t + 10, key_b, 6);
    }
    memset(memory.known, 0xFF, 1024 / 8);
}

/* the blank of a job, and its card in memory */
static void setup(uint32_t job)
{
    fake_rf_reset();
    fake_may_write = true;
    memset(fake_plan, 0xFF, sizeof fake_plan);
    if (job == J_NTAG) {
        fake_changeable(NT_213, FAKE_DIRECT, 0);
        for (uint32_t i = 16; i < 4u * (nt_types[NT_213].user_last + 1u); i++)
            fake_nt.mem[i] = (uint8_t)(i ^ 0x3C);
        memcpy(nt_before, fake_nt.mem, sizeof nt_before);
        memcard_set(&nt_memory);
        return;
    }
    if (job == J_NSCK) {
        fake_nsck(0, nsck_uid);
        fake_nsc.paired = true;
        memset(&other, 0, sizeof other);
        other.kind = CARD_NSC;
        memcpy(other.em_id, nsc_id, 5);
        memcard_set(&other);
        return;
    }
    fake_classic(16, 0, 4);
    memset(fake_card.data, 0, 16);
    memcpy(fake_card.data, fake_card.uid, 4);
    for (uint32_t i = 0; i < 4; i++)
        fake_card.data[4] ^= fake_card.uid[i];
    fake_card.block0 = FAKE_ALWAYS;
    fake_card.gen1a = job == J_GEN1A;
    if (job == J_ERASE) { /* used, factory keys */
        for (uint32_t b = 1; b < 64; b++) {
            if (b % 4 != 3)
                memset(fake_card.data + 16 * b, (int)b, 16);
        }
    }
    memcpy(before, fake_card.data, sizeof before);
    memcard_set(&memory);
}

static const char *ask(const char *line)
{
    return lfx_t_say(line);
}

static bool job_state_busy(void)
{
    return write_busy();
}

/* step 1 and the start; false: nothing to start */
static bool start(uint32_t job)
{
    ask(job == J_ERASE ? "erase look" : job == J_PHONE ? "phone card" : "write look");
    for (uint32_t i = 0; i < 20000 && (job_state_busy() || (job == J_ERASE && erase_state() == WRITE_LOOKING)); i++)
        wait1();
    if (job == J_ERASE) {
        if (erase_state() != WRITE_READY || !erase_allowed())
            return false;
        return !erase_go(fake_now, NULL);
    }
    if (write_state() != WRITE_READY || !write_allowed())
        return false;
    const char *why = write_go(fake_now, NULL);
    if (why && write_confirming())
        why = write_go(fake_now, NULL);
    return !why;
}

static void answer(uint32_t job)
{
    if (write_state() != WRITE_ASKING)
        return;
    char uid[2 * ISO_UID_MAX + 1];
    const card_t *c = memcard();
    card_hex(uid, job == J_NTAG ? c->id.uid : c->data, job == J_NTAG ? c->id.uid_len : 4, 0);
    write_answer(fake_now, uid);
}

static void trigger(uint32_t job, uint32_t how)
{
    static card_t changed;

    switch (how) {
    case T_OFF:
        ask("off");
        break;
    case T_REBOOT:
        ask("reboot");
        break;
    case T_RECOVERY:
        ask("recovery");
        break;
    case T_KEY:
        app_later(ACTION_OFF);
        break;
    case T_CARD:
        memset(&changed, 0, sizeof changed);
        changed.kind = CARD_EM4100;
        changed.khz = 125;
        changed.periods = 64;
        memcard_set(&changed);
        break;
    case T_STOP:
        ask(job == J_ERASE ? "erase stop" : "write stop");
        break;
    default:
        write_stop();
    }
}

static bool is(const uint8_t *now, const uint8_t *a, const uint8_t *b, uint32_t n)
{
    return !memcmp(now, a, n) || !memcmp(now, b, n);
}

/* every block is the old one or the new one, and no trailer is ahead of its data */
static void consistent(uint32_t job, const char *what)
{
    static const uint8_t zero[16];
    static const uint8_t factory[16] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x07, 0x80, 0x69,
                                        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    if (job == J_NTAG) {
        uint32_t end = nt_types[NT_213].user_last + 1u;
        for (uint32_t p = 4; p < end; p++)
            CHECK(is(fake_nt.mem + 4 * p, nt_before + 4 * p, nt_memory.data + 4 * p, 4), "%s: page %u", what,
                  (unsigned)p);
        const uint8_t *m = fake_nt.mem;
        CHECK(m[3] == (uint8_t)(0x88 ^ m[0] ^ m[1] ^ m[2]) && m[8] == (uint8_t)(m[4] ^ m[5] ^ m[6] ^ m[7]),
              "%s: half a UID", what);
        return;
    }
    if (job == J_NSCK) {
        static const uint8_t none[4];
        bool put[2];
        for (uint32_t i = 0; i < 2; i++)
            put[i] = memcmp(fake_nsc.mem[3 + i], none, 4) != 0;
        CHECK(put[0] == put[1], "%s: half a frame", what);
        return;
    }
    for (uint32_t b = 0; b < 64; b++) {
        const uint8_t *now = fake_card.data + 16 * b, *old = before + 16 * b, *want = memory.data + 16 * b;
        if (job == J_ERASE)
            want = !b ? old : b % 4 == 3 ? factory : zero;
        if (job == J_PHONE && b)
            want = b % 4 == 3 ? factory : zero;
        CHECK(is(now, old, want, 16), "%s: block %u", what, (unsigned)b);
        if (b % 4 == 3 && memcmp(old, want, 16) && !memcmp(now, want, 16)) {
            for (uint32_t d = b - 3; d < b; d++) {
                if (!d)
                    continue; /* block 0 comes after its question */
                const uint8_t *dw = job == J_ERASE || job == J_PHONE ? zero : memory.data + 16 * d;
                CHECK(!memcmp(fake_card.data + 16 * d, dw, 16), "%s: trailer %u before its data", what, (unsigned)b);
            }
        }
    }
}

static bool done_fully(uint32_t job)
{
    if (job == J_NSCK)
        return fake_nsc.written || write_result() == WRITE_COMPLETE;
    if (job == J_NTAG)
        return !memcmp(fake_nt.mem + 16, nt_memory.data + 16, 4u * (nt_types[NT_213].user_last - 3u)) &&
               !memcmp(fake_card.uid, nt_memory.id.uid, 7);
    if (job == J_ERASE) {
        for (uint32_t b = 1; b < 64; b++) {
            static const uint8_t zero[16];
            if (b % 4 != 3 && memcmp(fake_card.data + 16 * b, zero, 16))
                return false;
        }
        return true;
    }
    if (job == J_PHONE)
        return !memcmp(fake_card.data, memory.data, 16);
    return !memcmp(fake_card.data, memory.data, 1024);
}

static void run_to_end(uint32_t job)
{
    for (uint32_t i = 0; i < 100000 && (write_busy() || (job == J_ERASE && erase_state() == WRITE_WRITING)); i++) {
        answer(job);
        wait1();
    }
}

/* the same job again, on what the blank holds now */
static void again(uint32_t job, const char *what)
{
    write_kill();
    memcard_set(job == J_NTAG ? &nt_memory : job == J_NSCK ? &other : &memory);
    if (job == J_NSCK && fake_nsc.written)
        return;
    if (!start(job)) {
        if (done_fully(job))
            return; /* nothing left to do */
        CHECK(false, "%s: cannot start again\n%s%s", what, ask(job == J_ERASE ? "erase" : "write"), "");
        return;
    }
    run_to_end(job);
    CHECK(done_fully(job), "%s: not completed\n%s", what, ask(job == J_ERASE ? "erase" : "write"));
}

/* the trigger once so many exchanges have gone out; false: the job was over before */
static bool one(uint32_t job, uint32_t how, uint32_t at)
{
    char what[80];

    snprintf(what, sizeof what, "%s, %s at %u", job_names[job], trigger_names[how], (unsigned)at);
    write_kill();
    setup(job);
    if (!start(job)) {
        CHECK(false, "%s: no start\n%s", what, ask(job == J_ERASE ? "erase" : "write"));
        return false;
    }
    uint32_t from = fake_exchanges;
    for (uint32_t i = 0; i < 100000 && fake_exchanges - from < at && write_busy(); i++) {
        answer(job);
        wait1();
    }
    if (!write_busy())
        return false;

    static uint8_t then[sizeof fake_card.data];
    memcpy(then, fake_card.data, sizeof then);
    uint32_t writes = job == J_NTAG ? fake_nt.page_writes : fake_writes;
    int offs = fake_offs, reboots = fake_reboots, recoveries = fake_recoveries;
    uint32_t t = fake_now;

    trigger(job, how);
    while (write_busy() && fake_now - t < 20000) {
        if (how >= T_STOP)
            answer(job);
        wait1();
    }
    uint32_t took = fake_now - t;
    if (how < T_STOP) {
        longest = took > longest ? took : longest;
        CHECK(took < 1000, "%s: %u ms", what, (unsigned)took);
    }
    for (uint32_t i = 0; i < 1500; i++) /* the action */
        wait1();

    CHECK(!write_busy() && fake_all_off() && !fake_violations, "%s: %u violations", what, (unsigned)fake_violations);
    CHECK((fake_offs - offs) == (how == T_OFF || how == T_KEY) && (fake_reboots - reboots) == (how == T_REBOOT) &&
              (fake_recoveries - recoveries) == (how == T_RECOVERY),
          "%s: not ended so", what);
    consistent(job, what);

    /* nothing new after the stop: at most what was in work */
    uint32_t wrote = (job == J_NTAG ? fake_nt.page_writes : fake_writes) - writes;
    if (job == J_NSCK) {
        CHECK(wrote <= 5, "%s: %u writes after", what, (unsigned)wrote); /* the pair, twice more at most */
    } else if (job == J_NTAG) {
        CHECK(wrote <= (how >= T_STOP ? 1u : 0u), "%s: %u pages after", what, (unsigned)wrote);
    } else {
        CHECK(wrote <= 1, "%s: %u writes after", what, (unsigned)wrote);
        for (uint32_t b = 0; how < T_STOP && b < 64; b++) {
            if (b % 4 != 3 && memcmp(then + 16 * b, fake_card.data + 16 * b, 16))
                CHECK(false, "%s: data block %u after", what, (unsigned)b);
        }
    }
    again(job, what);
    return true;
}

static void test_triggers(void)
{
    for (uint32_t job = 0; job < JOBS; job++) {
        uint32_t points = 0, finished = 0;
        for (uint32_t how = 0; how < TRIGGERS; how++) {
            /* off at every exchange, the others at every 7th */
            uint32_t stride = how == T_OFF || job == J_NSCK ? 1u : 7u; /* an NSCK write is short */
            lfx_t_unit();
            for (uint32_t at = how % stride; one(job, how, at); at += stride) {
                points++;
                if (at > 3000)
                    break;
            }
            finished += points > 0;
        }
        CHECK(points > 30 && finished == TRIGGERS, "%s: %u points", job_names[job], (unsigned)points);
        printf("  stop: %s, %u points\n", job_names[job], (unsigned)points);
    }
    printf("  stop: at most %u ms from the trigger to the end\n", (unsigned)longest);
}

/* a stop from outside once all data of a sector is out: its trailer is still written */
static void test_trailer_finished(void)
{
    uint32_t finished = 0;

    lfx_t_unit();
    for (uint32_t at = 0; at < 600; at++) {
        write_kill();
        setup(J_CLASSIC);
        if (!start(J_CLASSIC))
            break;
        uint32_t from = fake_exchanges;
        while (fake_exchanges - from < at && write_busy()) {
            answer(J_CLASSIC);
            wait1();
        }
        if (!write_busy())
            break;
        uint8_t then[16];
        memcpy(then, fake_card.data + 7 * 16, 16);
        write_abort();
        bool held = write_busy();
        while (write_busy())
            wait1();
        if (held && memcmp(then, fake_card.data + 7 * 16, 16)) {
            finished++;
            CHECK(!memcmp(fake_card.data + 4 * 16, memory.data + 4 * 16, 4 * 16), "sector 1 whole");
            CHECK(strstr(ask("write"), "Stopped. Not finished.") && strstr(ask("write"), "WRITE again to finish."),
                  "said\n%s", ask("write"));
        }
    }
    CHECK(finished > 0, "no trailer finished");
}

/* ERASE decides by the code; no text of its own speaks of a blank or of WRITE */
static void test_why_texts(void)
{
    for (uint32_t c = WHY_OTHER + 1; c < WHY_COUNT; c++) {
        const char *w = write_why_text((write_why_t)c, false), *e = write_why_text((write_why_t)c, true);
        CHECK(w && e, "code %u has no text", (unsigned)c);
        if (w && e)
            CHECK(!strstr(e, "blank") && !strstr(e, "WRITE"), "code %u: %s", (unsigned)c, e);
    }
    CHECK(!write_why_text(WHY_OTHER, false) && !write_why_text(WHY_COUNT, false), "codes without text");
}

int stop_suite(void)
{
    checks = failures = 0;
    nt_memory = memory_of(NT_213);
    for (uint32_t p = 4; p <= nt_types[NT_213].user_last; p++) {
        uint8_t d[4] = {(uint8_t)p, 0x5A, 0xA5, (uint8_t)~p};
        card_put(&nt_memory, p * 4, d, 4);
    }
    classic_memory();
    test_why_texts();
    test_triggers();
    test_trailer_finished();
    printf("  stop: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}
