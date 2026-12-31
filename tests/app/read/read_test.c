/* SPDX-License-Identifier: MIT */
/* Reading a card: the job, the layers below it and the commands, on the model of fake_rf.c. */
#include "read_test.h"

int read_suite(void);

long checks, failures;

static uint32_t longest_step;

bool ends_with_ok(const char *s)
{
    size_t n = strlen(s);
    return n >= 4 && !strcmp(s + n - 4, "ok\r\n");
}

/* ---- the job ---- */

void step(void)
{
    fake_now += 1;
    uint64_t before = fake_now;
    reading_step(fake_now);
    if (fake_now - before > longest_step)
        longest_step = (uint32_t)(fake_now - before);
}

/* until it ends; false after limit ms */
bool finish_within(uint32_t limit)
{
    uint32_t start = fake_now;

    while (reading_active()) {
        if (fake_now - start > limit)
            return false;
        step();
    }
    return true;
}

void fresh(void)
{
    fake_rf_reset();
    fake_plat_reset();
    fake_now = 1000;
    reading_init();
}

bool run(uint32_t limit)
{
    reading_read(fake_now, WHERE_ALL);
    return finish_within(limit);
}

void ended_well(const char *what)
{
    CHECK(!reading_active() && fake_all_off(), "%s: something is left on", what);
    CHECK(!fake_violations, "%s: %u violations", what, fake_violations);
}

/* nothing is claimed that the card does not hold */
void nothing_invented(const char *what)
{
    const card_t *c = memcard();

    if (c->kind != CARD_CLASSIC)
        return;
    for (uint32_t i = 0; i < CARD_BYTES; i++) {
        if (card_byte_known(c, i) && c->data[i] != fake_card.data[i]) {
            CHECK(0, "%s: byte %u is %02X, the card has %02X", what, i, c->data[i], fake_card.data[i]);
            return;
        }
    }
    for (uint32_t s = 0; s < CARD_SECTORS; s++) {
        for (uint32_t k = 0; k < 2; k++) {
            if (c->found[s] >> k & 1)
                CHECK(!memcmp(c->key[s][k], fake_trailer(s) + 10 * k, 6), "%s: key %u %u", what, s, k);
        }
    }
}

uint32_t known_bytes(void)
{
    uint32_t n = 0;

    for (uint32_t i = 0; i < CARD_BYTES; i++)
        n += card_byte_known(memcard(), i);
    return n;
}

const uint8_t mad[6] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5}, common_b[6] = {0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5},
                     secret_a[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66}, secret_b[6] = {0x66, 0x55, 0x44, 0x33, 0x22, 0x11};
/* access bytes: key B never read, data with both keys; data with key B only */
const uint8_t hidden_b[3] = {0x78, 0x77, 0x88}, b_only[3] = {0x0F, 0x00, 0xFF};

void access_bytes(uint8_t c0, uint8_t c1, uint8_t c2, uint8_t c3, uint8_t out[3])
{
    uint8_t c[4] = {c0, c1, c2, c3}, b1 = 0, b2 = 0, b3 = 0;

    for (int g = 0; g < 4; g++) {
        b1 |= (uint8_t)((c[g] >> 2 & 1) << g);
        b2 |= (uint8_t)((c[g] >> 1 & 1) << g);
        b3 |= (uint8_t)((c[g] & 1) << g);
    }
    out[0] = (uint8_t)((~b2 & 15) << 4 | (~b1 & 15));
    out[1] = (uint8_t)(b1 << 4 | (~b3 & 15));
    out[2] = (uint8_t)(b3 << 4 | b2);
}

/* ---- app and commands ---- */

void app_ms(uint32_t ms)
{
    for (uint32_t end = fake_now + ms; fake_now < end;) {
        fake_now += 1;
        app_step(fake_now, true);
    }
}

const char *say(const char *line)
{
    out_len = 0;
    out[0] = 0;
    while (*line)
        cmd_byte((uint8_t)*line++);
    cmd_byte('\n');
    for (int i = 0; i < 100000 && cmd_busy(); i++) {
        app_ms(1);
        cmd_step();
    }
    return out;
}

void unit(void)
{
    fake_rf_reset();
    fake_plat_reset();
    fake_now = 1000;
    input_init(0);
    app_init();
    cmd_init();
}

uint32_t lines_of(const char *s)
{
    uint32_t n = 0;

    for (; *s; s++)
        n += *s == '\n';
    return n;
}

int read_suite(void)
{
    test_uid_key();
    test_allowed();
    test_em4100();
    test_sizes();
    test_keys_and_access();
    test_blanks();
    test_other_cards();
    test_chips();
    test_lf();
    test_carriers();
    test_lf_em();
    test_removed();
    test_cancel();
    test_commands();
    test_detect();
    test_detect_commands();
    test_rhythm_module();
    test_no_number();
    test_t55_frames();
    test_t55();
    test_t55_capture();
    test_t55_words();
    test_lock();
    test_maker();
    test_gen1a();
    test_kinds();
    CHECK(longest_step < 20, "longest step %u ms", longest_step);
    printf("  read: longest step %u ms\n", longest_step);
    printf("  read: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}
