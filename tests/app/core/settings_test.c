/* SPDX-License-Identifier: MIT */
/* Settings in flash. */
#include "test.h"

/* ---- suite: settings ---- */

#define AREA (spi + OK_SETTINGS_OFF)

typedef struct {
    uint32_t v[SET_COUNT];
} values_t;

static const values_t defaults = {{100, 30, 120, SOUND_SET_ALL, 0, PASSWORD_OFF, 1, MLOCK_NONE}};

/* the k-th set of values; none of them has a default brightness */
static values_t nth(uint32_t k)
{
    static const uint32_t dim[] = {15, 60, 120, 0}, off[] = {60, 300, 600};
    return (values_t){{10 + 10 * (k % 9), dim[k % 4], off[k % 3], k / 2 % 3, k % 2, k / 8 % 2 ? PASSWORD_MAKER : PASSWORD_OFF, k / 4 % 2, k % 3}};
}

static void hold(const values_t *v)
{
    for (int i = 0; i < SET_COUNT; i++)
        CHECK(settings_set((setting_t)i, v->v[i], fake_now), "set %d %u", i, (unsigned)v->v[i]);
}

static values_t held(void)
{
    values_t v;
    for (int i = 0; i < SET_COUNT; i++)
        v.v[i] = settings_get((setting_t)i);
    return v;
}

static bool equal(values_t a, values_t b) { return !memcmp(&a, &b, sizeof a); }

/* what a unit would read after a restart */
static values_t stored(void)
{
    settings_init();
    return held();
}

static void store(const values_t *v)
{
    settings_init();
    hold(v);
    settings_flush();
}

/* power lost while v is written; false if there was nothing left to cut */
static bool cut_store(const values_t *v, long cut, int torn)
{
    settings_init();
    hold(v);
    fake_arm(cut, torn);
    if (setjmp(power_lost) == 0) {
        settings_flush();
        fake_arm(-1, 0);
        return false;
    }
    fake_arm(-1, 0);
    return true;
}

void test_settings_power(void)
{
    static uint8_t before[0x4000], after[0x4000];
    long writes = 0, erases_seen = 0, runs = 0;

    blank(true);
    CHECK(equal(stored(), defaults), "nothing stored: defaults");
    values_t old = defaults;
    /* twice round the four sectors and more: every filling of them */
    for (uint32_t k = 0; k < 1200; k++) {
        values_t next = nth(k);
        memcpy(before, AREA, sizeof before);
        fake_arm(-1, 0);
        store(&next);
        long total = ops;
        memcpy(after, AREA, sizeof after);
        CHECK(total == 1 || total == 2, "write %u: %ld operations", k, total);
        erases_seen += total == 2;
        CHECK(equal(stored(), next), "write %u not read back", k);
        for (long cut = 0; cut < total; cut++) {
            for (int torn = 0; torn < 2; torn++) {
                memcpy(AREA, before, sizeof before);
                CHECK(cut_store(&next, cut, torn), "write %u: cut %ld never happened", k, cut);
                values_t got = stored();
                CHECK(equal(got, old) || equal(got, next), "write %u cut %ld/%d: neither old nor new", k, cut, torn);
                store(&next);
                CHECK(equal(stored(), next), "write %u cut %ld/%d: no second try", k, cut, torn);
                runs++;
            }
        }
        memcpy(AREA, after, sizeof after);
        old = next;
        writes += total;
    }
    CHECK(erases_seen >= 5, "%ld erases", erases_seen);
    CHECK(all(spi + OK_STATE_OFF, OK_SETTINGS_OFF - OK_STATE_OFF, 0xFF) && all(spi + OK_LOG_OFF, 0x1000, 0xFF),
          "written beside the area");
    printf("  %-44s %5ld writes/erases, %6ld cut runs\n", "settings", writes, runs);

    /* one cut after the other, nothing repaired in between */
    values_t now = stored();
    for (uint32_t k = 0; k < 6000; k++) {
        values_t next = nth(k + 1);
        cut_store(&next, rnd() % 3, rnd() & 1);
        values_t got = stored();
        CHECK(equal(got, now) || equal(got, next), "run of cuts, %u: neither old nor new", k);
        now = got;
    }

    /* junk in the area */
    for (uint32_t i = 0; i < OK_SETTINGS_SIZE; i++)
        AREA[i] = (uint8_t)rnd();
    CHECK(equal(stored(), defaults), "junk: defaults");
    for (uint32_t k = 0; k < 300; k++) {
        values_t next = nth(k);
        store(&next);
        CHECK(equal(stored(), next), "on junk, %u", k);
    }
}

static void put_record(uint32_t slot, uint16_t version, uint16_t length, uint32_t seq, const uint8_t *data)
{
    settings_record_t r = {.magic = SETTINGS_MAGIC, .version = version, .length = length, .seq = seq};

    memcpy(r.data, data, sizeof r.data);
    r.crc = ok_crc32(0, &r, offsetof(settings_record_t, crc));
    memcpy(AREA + slot * sizeof r, &r, sizeof r);
}

/* shorter records; the bytes behind their length must not count */
static void older_records(void)
{
    uint8_t d[SETTINGS_DATA] = {40, 0, 60, 0, 44, 1, 1, SOUND_SET_OFF, PASSWORD_MAKER, 1, 0xCD, 0xAB, 0x12, 0, 0, MLOCK_ALL};
    values_t want = {{40, 60, 300, SOUND_SET_OFF, 1, PASSWORD_OFF, 1}};
    uint32_t own = 0;

    blank(true);
    put_record(0, 1, 8, 1, d);
    CHECK(equal(stored(), want) && !settings_own(&own), "a record of 8");

    d[8] = PASSWORD_OWN;
    want = (values_t){{40, 60, 300, SOUND_SET_OFF, 1, PASSWORD_OWN, 1}};
    blank(true);
    put_record(0, 1, 14, 1, d);
    CHECK(equal(stored(), want) && settings_own(&own) && own == 0x0012ABCDu, "a record of 14");

    d[14] = 0;
    want.v[SET_KEYMEM] = 0;
    put_record(0, 1, 15, 1, d);
    CHECK(equal(stored(), want), "a record of 15");
}

void test_settings_records(void)
{
    /* brightness 40, dim 60, off 300, battery aa; 0.5.0 writes 7 bytes */
    static const uint8_t data[SETTINGS_DATA] = {40, 0, 60, 0, 44, 1, 1, 9, 9, 9, 9, 9, 9, 9, 9, 9};
    const values_t want = {{40, 60, 300, SOUND_SET_ALL, 1, PASSWORD_OFF, 1}};

    blank(true);
    put_record(0, 1, 7, 1, data);
    CHECK(equal(stored(), want), "a record");
    values_t next = nth(2);
    store(&next);
    for (uint32_t i = 0; i < sizeof(settings_record_t); i++) {
        AREA[sizeof(settings_record_t) + i] ^= 0x10;
        CHECK(equal(stored(), want), "newest damaged at byte %u: the one before", i);
        AREA[sizeof(settings_record_t) + i] ^= 0x10;
    }
    CHECK(equal(stored(), next), "repaired");

    put_record(2, 7, 16, 100, data);
    CHECK(equal(stored(), defaults), "a newer version: its bytes may mean something else");
    long writes = spi_writes;
    settings_flush();
    CHECK(spi_writes == writes, "defaults are not written over it");
    put_record(2, 1, 200, 100, data);
    CHECK(equal(stored(), want), "longer than a record holds");
    put_record(2, 1, 6, 100, data);
    CHECK(equal(stored(), (values_t){{40, 60, 300, 0, 0, 0, 1}}), "an older one without the battery");
    put_record(2, 0, 3, 100, data);
    CHECK(equal(stored(), (values_t){{40, 30, 120, 0, 0, 0, 1}}), "a field half there counts as missing");
    put_record(2, 1, 0, 100, data);
    CHECK(equal(stored(), defaults), "nothing known");

    static const struct {
        int at, value, setting;
    } wrong[] = {{0, 0, 0}, {0, 9, 0}, {0, 101, 0}, {0, 255, 0}, {2, 7, 1},  {3, 1, 1},
                 {4, 1, 2}, {5, 9, 2}, {6, 2, 4},   {6, 255, 4}, {7, 3, 3}, {7, 255, 3},
                 {8, 3, SET_PASSWORD}, {14, 2, SET_KEYMEM}, {15, 3, SET_MLOCK}};
    /* the sound is the eighth byte: an old record has none, 0.5.0 reads a new one */
    uint8_t with[SETTINGS_DATA];
    memcpy(with, data, sizeof with);
    with[7] = SOUND_SET_OFF;
    put_record(2, 1, 8, 100, with);
    CHECK(equal(stored(), (values_t){{40, 60, 300, SOUND_SET_OFF, 1, PASSWORD_OFF, 1}}), "a record with the sound");
    put_record(2, 1, 7, 100, with);
    CHECK(equal(stored(), want), "an old record: the sound is all");
    memset(AREA, 0xFF, OK_SETTINGS_SIZE);
    put_record(0, 1, 7, 1, data);
    settings_init();
    settings_set(SET_SOUND, SOUND_SET_RESULTS, 0);
    settings_flush();
    const settings_record_t *r = (const settings_record_t *)(AREA + sizeof *r);
    CHECK(r->magic == SETTINGS_MAGIC && r->version == 1 && r->length == 16 && !memcmp(r->data, data, 1) &&
              r->data[6] == 1 && r->data[7] == SOUND_SET_RESULTS && r->data[8] == PASSWORD_OFF && r->data[14] == 1 &&
              r->data[15] == MLOCK_NONE,
          "written: the old fields where they were");
    for (uint32_t i = 0; i < sizeof wrong / sizeof wrong[0]; i++) {
        uint8_t d[SETTINGS_DATA];
        memcpy(d, data, sizeof d);
        d[wrong[i].at] = (uint8_t)wrong[i].value;
        if (wrong[i].at != 7)
            d[7] = SOUND_SET_ALL;
        put_record(2, 1, wrong[i].at < 8 ? 8 : 16, 100, d);
        values_t expect = want;
        expect.v[wrong[i].setting] = defaults.v[wrong[i].setting];
        CHECK(equal(stored(), expect), "out of range: byte %d = %d", wrong[i].at, wrong[i].value);
    }

    older_records();

    blank(true);
    put_record(0, 7, 16, 100, data);
    settings_init();
    settings_set(SET_BRIGHTNESS, 50, 0);
    settings_flush();
    CHECK(stored().v[SET_BRIGHTNESS] == 50, "a change is stored after a newer record");

    blank(true);
    put_record(0, 1, 7, 0xFFFFFFFFu, data);
    store(&next);
    CHECK(equal(stored(), next), "the sequence number wraps");
}

void test_settings_when(void)
{
    blank(false);
    settings_init();
    long before = spi_writes;
    values_t v = nth(1);
    hold(&v);
    settings_step(fake_now + 5000);
    settings_flush();
    CHECK(spi_writes == before && equal(held(), v), "without a layout: held, not written");

    blank(true);
    settings_init();
    before = spi_writes;
    settings_flush();
    for (int i = 0; i < SET_COUNT; i++) {
        if (i != SET_BATTERY)
            CHECK(settings_set((setting_t)i, defaults.v[i], fake_now), "set %d", i);
    }
    settings_step(fake_now + 5000);
    CHECK(spi_writes == before && !settings_battery_chosen(), "defaults over nothing: no write");
    settings_set(SET_BATTERY, 0, 0);
    settings_step(5000);
    CHECK(spi_writes == before + 1, "a chosen default is stored");
    settings_init();
    CHECK(settings_battery_chosen(), "as chosen");
    before = spi_writes;

    settings_set(SET_BRIGHTNESS, 50, 1000);
    settings_set(SET_BRIGHTNESS, 60, 1500);
    settings_step(2499);
    CHECK(spi_writes == before, "a second after the last change");
    settings_step(2500);
    CHECK(spi_writes == before + 1, "written");
    settings_set(SET_BRIGHTNESS, 70, 3000);
    settings_set(SET_BRIGHTNESS, 60, 3100);
    settings_step(9000);
    settings_flush();
    CHECK(spi_writes == before + 1, "changed and back: no write");
    CHECK(!settings_set(SET_BRIGHTNESS, 5, 0) && !settings_set(SET_DIM, 45, 0) && !settings_set(SET_OFF, 30, 0) &&
              !settings_set(SET_BATTERY, 2, 0) && !settings_set(SET_SOUND, 3, 0),
          "values out of range refused");
    /* the area is erased behind its back, as by the first setup */
    memset(AREA, 0xFF, OK_SETTINGS_SIZE);
    settings_touch(10000);
    settings_step(11000);
    CHECK(stored().v[SET_BRIGHTNESS] == 60, "stored again");
}
