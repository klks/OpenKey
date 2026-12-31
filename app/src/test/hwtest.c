/* SPDX-License-Identifier: MIT */
#include "hwtest.h"

#include <stdio.h>
#include <string.h>

#include "app.h"
#include "battery.h"
#include "crc32.h"
#include "em4100.h"
#include "fm17580.h"
#include "iso14443a.h"
#include "lf_edges.h"
#include "ok_layout.h"
#include "ok_spi.h"
#include "pcraw.h"
#include "plat.h"
#include "settings.h"
#include "sound.h"
#include "state.h"
#include "test_hw.h"
#include "text.h"
#include "wifi.h"

#define CRC_STEP      8192u
#define PAGES         (OK_SPI_SECTOR / OK_SPI_PAGE)
#define FM17580       0xA1u
#define FM17550       0x88u /* with card mode, docs/spec/card_mode.md section 9 */
#define LF_GAP_MS     6u   /* between two carriers */
#define SETTLE_MS     100u /* U8's filter, and the first edges of a tag */
#define CARRIER_MS    20u
#define EDGES_MS      10u  /* for 64 edges; they take half a millisecond */
#define PERIODS       63u  /* they fit 16 bits */
#define LISTEN_MS     250u
#define AT_WAIT_MS    500u /* then the module's reset is held high */
#define AT_AGAIN_MS   800u
#define WIFI_TAKE     256u  /* bytes a step */
#define WIFI_MS       3000u

static const struct {
    const char *name, *label;
} tests[T_COUNT] = {
    {"cpu", "Processor"},      {"flash", "SPI flash"},          {"back", "Reader back"},
    {"front", "Reader front"}, {"carrier", "LF carrier"},  {"u8", "U8 circuit"},
    {"wifi", "WiFi module"},   {"battery", "Battery"},          {"usb", "USB"},
    {"keys", "Keys"},          {"screen", "Screen"},            {"sound", "Buzzer"},
    {"card back", "Card, back"}, {"card front", "Card, front"}, {"tag", "Tag, 125 kHz"},
};

static struct {
    uint8_t result;
    const char *why;
    uint16_t v[6];
} record[T_COUNT];

/* what has to be put back */
#define H_CARRIER 1u
#define H_PINS    2u
#define H_WIFI    4u
#define H_ENABLE  8u
#define H_SECTOR  16u
#define H_READER  32u /* and 64: reader 2 */

static struct {
    int8_t test; /* -1: none */
    uint8_t phase, held;
    bool all, failed;
    uint32_t t, t2, at, crc;
    uint16_t n, good;
} s = {.test = -1};

static union {
    em4100_t em;
    uint16_t edge[PERIODS + 1];
    uint8_t rx[256]; /* from the WiFi module */
} work;

static void restore(void)
{
    if (s.held & H_PINS)
        plat_capture_stop();
    if (s.held & H_CARRIER)
        plat_lf_off();
    if (s.held & H_PINS)
        plat_u8_pins(false);
    for (uint32_t r = 0; r < FM_READERS; r++) {
        if (s.held & (H_READER << r))
            fm_power(r, false);
    }
    if (s.held & H_ENABLE)
        plat_wifi_enable(false);
    if (s.held & H_WIFI)
        plat_wifi_close();
    if (s.held & H_SECTOR)
        ok_spi_erase(HWTEST_SECTOR);
    s.held = 0;
}

static void begin(hwtest_t t)
{
    pcraw_stop(); /* a kept field */
    s.test = (int8_t)t;
    s.phase = 0;
    s.n = s.good = 0;
    memset(record[t].v, 0, sizeof record[t].v);
}

static void result_sound(bool failed)
{
    sound_play(failed ? SOUND_BAD : SOUND_GOOD);
}

static void done(hwresult_t r, const char *why)
{
    hwtest_t t = (hwtest_t)s.test;

    restore();
    record[t].result = (uint8_t)r;
    record[t].why = why;
    s.test = -1;
    if (!s.all) {
        if (r == R_OK || r == R_FAILED)
            result_sound(r == R_FAILED);
        return;
    }
    s.failed |= r == R_FAILED;
    if (t + 1 < T_AUTO) {
        begin((hwtest_t)(t + 1));
    } else {
        s.all = false;
        result_sound(s.failed); /* one for all of them */
    }
}

static void fail(const char *why)
{
    done(R_FAILED, why);
}

static void judge(bool ok, const char *why)
{
    done(ok ? R_OK : R_FAILED, ok ? NULL : why);
}

static void next(uint32_t now)
{
    s.phase++;
    s.t = now;
}

/* ---- the tests ---- */

static void cpu_step(uint16_t *v)
{
    const uint8_t *app = plat_app_flash();
    ok_image_header_t h;
    const uint32_t field = OK_HDR_OFFSET + offsetof(ok_image_header_t, crc32);

    memcpy(&h, app + OK_HDR_OFFSET, sizeof h);
    if (s.phase == 0) {
        v[0] = (uint16_t)(plat_chip_id() & 0xFFF);
        v[1] = (uint16_t)plat_flash_kb();
        if (v[0] != 0x433)
            fail("wrong processor");
        else if (v[1] != 512)
            fail("wrong flash size");
        else if (h.magic != OK_HDR_MAGIC || h.length < OK_HDR_OFFSET + sizeof h || h.length > OK_APP_MAX)
            fail("no image header");
        else
            s.phase = 1, s.at = 0, s.crc = 0;
        return;
    }
    uint32_t end = s.at + CRC_STEP < h.length ? s.at + CRC_STEP : h.length;
    if (field >= s.at && field < end) { /* the CRC's own field counts as 0 */
        static const uint8_t zero[4];
        s.crc = ok_crc32(s.crc, app + s.at, field - s.at);
        s.crc = ok_crc32(s.crc, zero, sizeof zero);
        s.at = field + 4;
    }
    s.crc = ok_crc32(s.crc, app + s.at, end - s.at);
    s.at = end;
    if (s.at >= h.length) {
        v[2] = s.crc == h.crc32;
        judge(v[2], "app CRC wrong");
    }
}

static void pattern(uint8_t *p, uint32_t page)
{
    for (uint32_t i = 0; i < OK_SPI_PAGE; i++)
        p[i] = (uint8_t)(i * 7 + page * 31 + (i >> 3));
}

static bool sector_is(bool written)
{
    uint8_t have[OK_SPI_PAGE], want[OK_SPI_PAGE];

    memset(want, 0xFF, sizeof want);
    for (uint32_t page = 0; page < PAGES; page++) {
        if (written)
            pattern(want, page);
        if (!ok_spi_read(HWTEST_SECTOR + page * OK_SPI_PAGE, have, sizeof have) ||
            memcmp(have, want, sizeof have) != 0)
            return false;
    }
    return true;
}

/* an erase, a page program or a read back each step */
static void flash_step(uint16_t *v)
{
    if (s.phase == 0) {
        uint32_t id = plat_spi_flash_id();
        v[0] = (uint16_t)(id >> 16);
        v[1] = (uint16_t)(id >> 8 & 0xFF);
        v[2] = (uint16_t)(id & 0xFF);
        if (id == 0xFFFFFF || id == 0)
            fail("no answer");
        else if ((id & 0xFF) != 0x17)
            fail("unknown chip");
        else if (!ok_layout_present())
            done(R_NONE, "set up the drive first"); /* the sector may hold old data */
        else
            s.phase = 1;
    } else if (s.phase == 1) {
        s.held |= H_SECTOR;
        if (!ok_spi_erase(HWTEST_SECTOR))
            fail("erase failed");
        else
            s.phase = 2;
    } else if (s.phase < 2 + PAGES) {
        uint8_t buf[OK_SPI_PAGE];
        uint32_t page = s.phase - 2u;
        pattern(buf, page);
        if (!ok_spi_program(HWTEST_SECTOR + page * OK_SPI_PAGE, buf, sizeof buf))
            fail("write failed");
        else
            s.phase++;
    } else if (s.phase == 2 + PAGES) {
        if (!sector_is(true))
            fail("data wrong");
        else
            s.phase++;
    } else if (s.phase == 3 + PAGES) {
        if (!ok_spi_erase(HWTEST_SECTOR))
            fail("erase failed");
        else
            s.phase++;
    } else {
        bool ok = sector_is(false);
        if (ok)
            s.held &= (uint8_t)~H_SECTOR;
        judge(ok, "erase failed");
    }
}

/* reset and wait for the chip; true once it can be judged, *ok: it answers */
static bool wake_reader(uint32_t r, uint32_t now, uint8_t *version, bool *ok)
{
    switch (s.phase) {
    case 0:
        fm_power(r, false);
        s.held |= (uint8_t)(H_READER << r);
        next(now);
        return false;
    case 1:
        if (now - s.t >= FM_RESET_MS) {
            fm_power(r, true);
            next(now);
        }
        return false;
    default: {
        fm_boot_t b = fm_boot_step(r, now, s.t, version);
        *ok = b == FM_UP;
        return b != FM_BOOTING;
    }
    }
}

static void reader_step(uint32_t r, uint32_t now, uint16_t *v)
{
    uint8_t version;
    bool ok;

    if (!wake_reader(r, now, &version, &ok))
        return;
    bool silent = version == 0x00 || version == 0xFF;
    bool fifo = !silent && (ok || fm_fifo_test(r));
    v[0] = version;
    v[1] = fifo;
    if (silent && r)
        done(R_MISSING, "no reader chip");
    else if (silent)
        fail("no answer");
    else if (version != FM17580 && version != FM17550)
        fail("unknown version");
    else
        judge(fifo, "FIFO wrong");
}

/* U8 missing: both outputs are high all the time */
static void carrier_step(uint32_t now, uint16_t *v)
{
    uint32_t pc8, pa10, khz = s.phase < 5 ? 125 : 175;

    switch (s.phase) {
    case 0:
        for (uint32_t r = 0; r < FM_READERS; r++)
            fm_power(r, false);
        plat_u8_pins(true);
        s.held |= H_PINS;
        next(now);
        break;
    case 1:
        if (now - s.t < 1)
            break;
        plat_u8_sample(32, &pc8, &pa10);
        s.good += pc8 < 32 || pa10 < 32;
        if (now - s.t >= CARRIER_MS) {
            if (s.good)
                next(now);
            else
                done(R_MISSING, "no U8: try the tag test");
        }
        break;
    case 2:
    case 5:
        if (now - s.t < LF_GAP_MS)
            break;
        plat_lf_on(khz);
        s.held |= H_CARRIER;
        next(now);
        break;
    case 3:
    case 6:
        if (now - s.t < CARRIER_MS)
            break;
        plat_capture_start(work.edge);
        next(now);
        break;
    default: {
        if (!plat_capture_done()) {
            if (now - s.t >= EDGES_MS)
                fail(s.phase == 4 ? "no signal at 125 kHz" : "no signal at 175 kHz");
            break;
        }
        uint32_t ticks = (uint16_t)(work.edge[PERIODS] - work.edge[0]);
        uint32_t want = (s.phase == 4 ? 672u : 480u) * PERIODS;
        v[s.phase == 4 ? 0 : 1] = (uint16_t)(ticks * 10u / PERIODS);
        plat_capture_stop();
        plat_lf_off();
        s.held &= (uint8_t)~H_CARRIER;
        if (ticks + 2 * PERIODS < want || ticks > want + 2 * PERIODS)
            s.n = 1;
        if (s.phase == 4)
            next(now);
        else
            judge(!s.n, "wrong period");
    }
    }
}

/* percent high; 0 and 100 only if all were */
static uint16_t percent(uint32_t high, uint32_t n)
{
    uint32_t p = high * 100 / n;

    if (high && high < n)
        p = p < 1 ? 1 : p > 99 ? 99 : p;
    return (uint16_t)p;
}

#define SAMPLES 1000u

static void u8_step(uint32_t now, uint16_t *v)
{
    uint32_t pc8, pa10;

    if (s.phase == 0) {
        for (uint32_t r = 0; r < FM_READERS; r++)
            fm_power(r, false);
        plat_u8_pins(true);
        s.held |= H_PINS;
        next(now);
        return;
    }
    if (now - s.t < SETTLE_MS)
        return;
    plat_u8_sample(SAMPLES, &pc8, &pa10);
    uint32_t at = (s.phase - 1u) * 2u;
    v[at] = percent(pc8, SAMPLES);
    v[at + 1] = percent(pa10, SAMPLES);
    if (s.phase == 1) {
        if (v[0] == 100 && v[1] == 100) {
            done(R_MISSING, "no U8 fitted");
            return;
        }
        plat_lf_on(125);
        s.held |= H_CARRIER;
        next(now);
    } else if (s.phase == 2) {
        plat_lf_off();
        s.held &= (uint8_t)~H_CARRIER;
        next(now);
    } else {
        const char *why = v[0] || v[1] ? "high with the field off"
                          : v[2] != 100 ? "PC8 low with the field on"
                          : v[3] < 20 || v[3] > 80 ? "PA10 does not toggle"
                          : v[4] || v[5] ? "stays high afterwards" : NULL;
        judge(!why, why);
    }
}

/* Takes what has come in. True once a line "OK" is among it: an echo or boot text is not.
 * s.n: how far the present line matches; s.good: something was received. */
static bool wifi_ok(void)
{
    int c;

    for (uint32_t i = 0; i < WIFI_TAKE && (c = plat_wifi_read()) >= 0; i++) {
        if (!c)
            continue; /* a line held low */
        s.good = 1;
        if (c == '\r' || c == '\n') {
            if (s.n == 2)
                return true;
            s.n = 0;
        } else {
            s.n = s.n == 0 && c == 'O' ? 1 : s.n == 1 && c == 'K' ? 2 : 3;
        }
    }
    return false;
}

static void at_step(uint32_t now, uint16_t *v)
{
    if (s.phase == 0) {
        plat_wifi_open(work.rx, sizeof work.rx);
        s.held |= H_WIFI;
        plat_wifi_send("AT\r\n");
        next(now);
        s.t2 = now;
        return;
    }
    if (wifi_ok()) {
        v[0] = (uint16_t)(now - s.t);
        v[1] = (s.held & H_ENABLE) != 0;
        done(R_OK, NULL);
    } else if (now - s.t >= WIFI_MS) {
        v[0] = 0xFFFF;
        done(s.good ? R_FAILED : R_MISSING, s.good ? "no OK" : "no answer");
    } else if (!(s.held & H_ENABLE) && !s.good && now - s.t >= AT_WAIT_MS) {
        plat_wifi_enable(true);
        s.held |= H_ENABLE;
        plat_wifi_send("AT\r\n");
        s.t2 = now;
    } else if (((s.held & H_ENABLE) || s.good) && now - s.t2 >= AT_AGAIN_MS) {
        plat_wifi_send("AT\r\n");
        s.t2 = now;
    }
}

static void battery_step(uint16_t *v)
{
    bool usb = plat_usb_power();
    uint32_t type = settings_get(SET_BATTERY), supply = plat_supply_mv(), mv = usb ? 0 : plat_battery_mv();

    v[0] = (uint16_t)mv;
    v[1] = (uint16_t)supply;
    v[2] = (uint16_t)type;
    const char *why = supply < 3000 || supply > 3600 ? "supply out of range"
                      : usb ? NULL
                      : mv < BATTERY_WRONG_MV ? "no reading"
                      : mv < battery_types[type].low_mv ? "battery low" : NULL;
    judge(!why, why);
}

/* one card; several are not told apart here */
static iso_found_t look(uint32_t r)
{
    iso_find_t f;
    iso_found_t found;

    iso_find_begin(&f, r, true);
    do
        found = iso_find_step(&f);
    while (found == ISO_MORE && !f.collided);
    return f.collided ? ISO_MANY : found;
}

static void card_step(uint32_t r, uint32_t now, uint16_t *v)
{
    uint8_t version;
    bool ok;

    if (s.phase < 3) {
        if (s.phase == 0) {
            v[1] = HWTEST_PASSES;
        }
        if (s.phase < 2) {
            wake_reader(r, now, &version, &ok);
            return;
        }
        if (!wake_reader(r, now, &version, &ok))
            return;
        if (!ok) {
            done(r ? R_MISSING : R_FAILED, "no reader chip");
            return;
        }
        fm_config(r);
        next(now);
    } else if (s.phase == 3) {
        if (now - s.t >= FM_FIELD_MS)
            s.phase++;
    } else {
        iso_found_t found = look(r);
        if (found == ISO_MANY) {
            fail("more than one card");
            return;
        }
        s.good += found == ISO_CARD;
        v[0] = s.good;
        if (++s.n >= HWTEST_PASSES)
            done(s.good == HWTEST_PASSES ? R_OK : R_FAILED, NULL);
    }
}

/* true when the tag was read */
static bool listen(bool decode)
{
    lf_drain_t d;
    uint16_t e;
    uint8_t id[EM4100_ID];
    uint32_t periods;

    lf_drain_begin(&d);
    while (lf_next_edge(&d, &e)) {
        if (!decode)
            continue;
        if (em4100_edge(&work.em, e & ~LF_HIGH, id, &periods))
            return true;
    }
    return false;
}

static void tag_step(uint32_t now, uint16_t *v)
{
    switch (s.phase) {
    case 0:
        v[1] = HWTEST_TAG;
        for (uint32_t r = 0; r < FM_READERS; r++)
            fm_power(r, false);
        next(now);
        break;
    case 1:
        if (now - s.t < LF_GAP_MS)
            break;
        plat_lf_on(125);
        s.held |= H_CARRIER;
        next(now);
        break;
    case 2:
        listen(false);
        if (now - s.t >= SETTLE_MS) {
            em4100_init(&work.em, 125);
            next(now);
        }
        break;
    default: {
        bool read = listen(true);
        if (!read && now - s.t < LISTEN_MS)
            break;
        plat_lf_off();
        s.held &= (uint8_t)~H_CARRIER;
        s.good += read;
        v[0] = s.good;
        if (++s.n >= HWTEST_TAG)
            done(s.good == HWTEST_TAG ? R_OK : R_FAILED, NULL);
        else
            s.phase = 1, s.t = now;
    }
    }
}

/* ---- hwtest.h ---- */

void hwtest_init(void)
{
    hwtest_stop();
    memset(record, 0, sizeof record);
}

static const char *refused(void)
{
    /* Frequency stops for a test; the drive is not the test's */
    if (app_running(RUN_ALONE & ~(RUN_FREQ | RUN_CARDS | RUN_UPDATE)))
        return "busy";
    return NULL;
}

const char *hwtest_start(hwtest_t t)
{
    if (t >= T_COUNT || (t >= T_AUTO && t < T_CARD_BACK))
        return "it needs a person";
    const char *why = refused();
    if (why)
        return why;
    wifi_abort(); /* the port and PA14 are the test's */
    s.all = false;
    begin(t);
    return NULL;
}

const char *hwtest_all(void)
{
    const char *why = refused();

    if (why)
        return why;
    wifi_abort();
    s.all = true;
    s.failed = false;
    begin(T_CPU);
    return NULL;
}

void hwtest_stop(void)
{
    restore();
    s.test = -1;
    s.all = false;
}

void hwtest_step(uint32_t now)
{
    if (s.test < 0)
        return;
    uint16_t *v = record[s.test].v;

    switch ((hwtest_t)s.test) {
    case T_CPU:
        cpu_step(v);
        break;
    case T_FLASH:
        flash_step(v);
        break;
    case T_BACK:
    case T_FRONT:
        reader_step((uint32_t)(s.test - T_BACK), now, v);
        break;
    case T_CARRIER:
        carrier_step(now, v);
        break;
    case T_U8:
        u8_step(now, v);
        break;
    case T_WIFI:
        at_step(now, v);
        break;
    case T_BATTERY:
        battery_step(v);
        break;
    case T_USB:
        v[0] = plat_usb_power();
        v[1] = plat_usb_host();
        done(R_OK, NULL);
        break;
    case T_CARD_BACK:
    case T_CARD_FRONT:
        card_step((uint32_t)(s.test - T_CARD_BACK), now, v);
        break;
    default:
        tag_step(now, v);
    }
}

bool hwtest_busy(void)
{
    return s.test >= 0;
}

bool hwtest_field(void)
{
    return s.test == T_CARRIER || s.test == T_U8 || s.test >= T_CARD_BACK;
}

int hwtest_running(void)
{
    return s.test;
}

void hwtest_progress(uint32_t *d, uint32_t *of)
{
    *d = s.n;
    *of = s.test == T_TAG ? HWTEST_TAG : HWTEST_PASSES;
}

void hwtest_answer(hwtest_t t, hwresult_t r, const char *why, uint32_t value)
{
    record[t].result = (uint8_t)r;
    record[t].why = why;
    record[t].v[0] = (uint16_t)value;
    result_sound(r != R_OK);
}

const char *hwtest_name(hwtest_t t)
{
    return tests[t].name;
}

const char *hwtest_label(hwtest_t t)
{
    return tests[t].label;
}

int hwtest_find(const char *name)
{
    for (int t = 0; t < T_COUNT; t++) {
        if (strcmp(name, tests[t].name) == 0)
            return t;
    }
    return -1;
}

hwresult_t hwtest_result(hwtest_t t)
{
    return (hwresult_t)record[t].result;
}

const char *hwtest_result_text(hwtest_t t)
{
    static const char *const text[] = {"-", "OK", "Failed", "Not found"};

    return text[record[t].result];
}

const char *hwtest_why(hwtest_t t)
{
    return record[t].why;
}

uint32_t hwtest_value(hwtest_t t, uint32_t i)
{
    return record[t].v[i];
}

void hwtest_values(hwtest_t t, char *out, size_t size)
{
    const uint16_t *v = record[t].v;

    out[0] = 0;
    if (record[t].result == R_NONE)
        return;
    switch (t) {
    case T_CPU:
        ok_snprintf(out, size, "id %03x, %u KB%s", v[0], v[1], v[2] ? ", CRC ok" : "");
        break;
    case T_FLASH:
        ok_snprintf(out, size, "id %02X%02X%02X", v[0], v[1], v[2]);
        break;
    case T_BACK:
    case T_FRONT:
        ok_snprintf(out, size, "version %02X, FIFO %s", v[0], v[1] ? "ok" : "failed");
        break;
    case T_CARRIER:
        if (v[0])
            ok_snprintf(out, size, "ticks 125: %u.%u, 175: %u.%u", v[0] / 10, v[0] % 10, v[1] / 10, v[1] % 10);
        break;
    case T_U8:
        ok_snprintf(out, size, "PC8/PA10 %%: off %u/%u, on %u/%u, off %u/%u", v[0], v[1], v[2], v[3], v[4], v[5]);
        break;
    case T_WIFI:
        if (v[0] != 0xFFFF)
            ok_snprintf(out, size, "answer after %u ms%s", v[0], v[1] ? ", PA14 high" : "");
        break;
    case T_BATTERY:
        if (v[0])
            ok_snprintf(out, size, "%u.%02u V, %s, supply %u.%02u V", v[0] / 1000, v[0] % 1000 / 10,
                     battery_types[v[2]].label, v[1] / 1000, v[1] % 1000 / 10);
        else
            ok_snprintf(out, size, "on USB, %s, supply %u.%02u V", battery_types[v[2]].label, v[1] / 1000,
                     v[1] % 1000 / 10);
        break;
    case T_USB:
        ok_snprintf(out, size, "power %s, PC %s", v[0] ? "yes" : "no", v[1] ? "yes" : "no");
        break;
    case T_KEYS:
        ok_snprintf(out, size, "%u of %u", v[0], HWTEST_KEYS);
        break;
    case T_CARD_BACK:
    case T_CARD_FRONT:
    case T_TAG:
        if (v[1])
            ok_snprintf(out, size, "%u of %u", v[0], v[1]);
        break;
    default:
        break;
    }
}

void hwtest_line(hwtest_t t, char *out, size_t size)
{
    char values[80];
    const char *why = record[t].why;

    hwtest_values(t, values, sizeof values);
    ok_snprintf(out, size, "%s: %s%s%s%s%s", tests[t].name,
             s.test == (int)t ? "running" : hwtest_result_text(t), why ? ", " : "", why ? why : "",
             *values ? ", " : "", values);
}
