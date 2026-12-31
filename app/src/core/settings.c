/* SPDX-License-Identifier: MIT */
#include "settings.h"

#include <stddef.h>
#include <string.h>

#include "battery.h"
#include "crc32.h"
#include "ok_layout.h"
#include "ok_spi.h"
#include "state.h"

#define SECTORS   4u
#define SLOTS     (OK_SPI_SECTOR / (uint32_t)sizeof(settings_record_t))
#define LENGTH    16u
#define UNSET_AT  1u /* 1: nobody has chosen the battery. Older records hold 0 */
#define OWN_AT    9u /* a flag, then the password */
#define KEYMEM_AT 14u
#define MLOCK_AT  15u

typedef struct {
    const char *name;
    uint16_t fallback;
    uint8_t at, size; /* in the record's data */
    uint8_t count;    /* 0: the values are the lines of battery_types */
    uint16_t value[10]; /* the menu's, in its order */
} def_t;

static const def_t defs[SET_COUNT] = {
    {"brightness", 100, 0, 1, 10, {10, 20, 30, 40, 50, 60, 70, 80, 90, 100}},
    {"dim", 30, 2, 2, 5, {15, 30, 60, 120, 0}},
    {"off", 120, 4, 2, 5, {60, 120, 300, 600, 0}},
    {"sound", SOUND_SET_ALL, 7, 1, SOUND_SETS, {SOUND_SET_ALL, SOUND_SET_RESULTS, SOUND_SET_OFF}},
    {"battery", 0, 6, 1, 0, {0}},
    {"password", PASSWORD_OFF, 8, 1, PASSWORDS, {PASSWORD_OFF, PASSWORD_MAKER, PASSWORD_OWN}},
    {"keymem", 1, KEYMEM_AT, 1, 2, {1, 0}},
    {"mlock", MLOCK_NONE, MLOCK_AT, 1, MLOCKS, {MLOCK_NONE, MLOCK_OWN, MLOCK_ALL}},
};

const char *const settings_sound_names[SOUND_SETS] = {"all", "results", "off"};
const char *const settings_mlock_names[MLOCKS] = {"none", "own", "all"};

const char *const settings_password_names[PASSWORDS] = {"off", "19920427", "own"};

typedef struct {
    bool set;
    uint32_t password;
} own_t;

static uint16_t values[SET_COUNT];
static own_t own;
static bool no_battery; /* chosen */
static uint32_t changed_at;
static bool waiting;

typedef struct {
    bool found;
    uint32_t sector, slot; /* of the newest valid record */
    settings_record_t rec;
} log_t;

static uint32_t count_of(setting_t s)
{
    return defs[s].count ? defs[s].count : battery_type_count;
}

static uint32_t value_at(setting_t s, uint32_t i)
{
    return defs[s].count ? defs[s].value[i] : i;
}

static bool allowed(setting_t s, uint32_t v)
{
    if (s == SET_BRIGHTNESS)
        return v >= 10 && v <= 100; /* by command also between the steps */
    for (uint32_t i = 0; i < count_of(s); i++) {
        if (value_at(s, i) == v)
            return true;
    }
    return false;
}

static uint32_t offset(uint32_t sector, uint32_t slot)
{
    return OK_SETTINGS_OFF + sector * OK_SPI_SECTOR + slot * (uint32_t)sizeof(settings_record_t);
}

static log_t newest(void)
{
    log_t log = {.found = false};
    settings_record_t page[OK_SPI_PAGE / sizeof(settings_record_t)];
    const uint32_t each = sizeof page / sizeof page[0];

    for (uint32_t s = 0; s < SECTORS; s++) {
        for (uint32_t at = 0; at < SLOTS; at += each) {
            if (!ok_spi_read(offset(s, at), page, sizeof page))
                continue;
            for (uint32_t i = 0; i < each; i++) {
                const settings_record_t *r = &page[i];
                if (r->magic != SETTINGS_MAGIC || r->crc != ok_crc32(0, r, offsetof(settings_record_t, crc)))
                    continue;
                if (!log.found || (int32_t)(r->seq - log.rec.seq) > 0)
                    log = (log_t){true, s, at + i, *r};
            }
        }
    }
    return log;
}

/* a record's values; unknown or wrong ones are the defaults, and all of a newer version's */
static void unpack(const log_t *log, uint16_t out[SET_COUNT], own_t *o, bool *unchosen)
{
    const uint8_t *p = log->rec.data + OWN_AT;
    bool known = log->found && log->rec.version <= SETTINGS_VERSION;

    *o = (own_t){0};
    *unchosen = !log->found || (known && log->rec.length > UNSET_AT && log->rec.data[UNSET_AT] == 1);
    if (known && log->rec.length >= OWN_AT + 5 && p[0] == 1)
        *o = (own_t){true, (uint32_t)p[1] | (uint32_t)p[2] << 8 | (uint32_t)p[3] << 16 | (uint32_t)p[4] << 24};
    for (uint32_t s = 0; s < SET_COUNT; s++) {
        const def_t *d = &defs[s];
        out[s] = d->fallback;
        if (!known || d->at + d->size > log->rec.length || d->at + d->size > SETTINGS_DATA)
            continue;
        uint32_t v = log->rec.data[d->at];
        if (d->size == 2)
            v |= (uint32_t)log->rec.data[d->at + 1] << 8;
        if (allowed((setting_t)s, v))
            out[s] = (uint16_t)v;
    }
    if (out[SET_PASSWORD] == PASSWORD_OWN && !o->set)
        out[SET_PASSWORD] = PASSWORD_OFF;
}

static bool blank(uint32_t off, uint32_t len)
{
    uint8_t buf[sizeof(settings_record_t)];

    for (uint32_t i = 0; i < len; i += sizeof buf) {
        if (!ok_spi_read(off + i, buf, sizeof buf))
            return false;
        for (uint32_t k = 0; k < sizeof buf; k++) {
            if (buf[k] != 0xFF)
                return false;
        }
    }
    return true;
}

/* The sector of the newest record is never erased, so a power cut keeps it. */
static void save(void)
{
    if (!ok_layout_present())
        return;

    log_t log = newest();
    uint16_t stored[SET_COUNT];
    own_t kept;
    bool unchosen;
    unpack(&log, stored, &kept, &unchosen);
    if (memcmp(stored, values, sizeof values) == 0 && kept.set == own.set && kept.password == own.password &&
        unchosen == no_battery)
        return;

    settings_record_t r = {.magic = SETTINGS_MAGIC, .version = SETTINGS_VERSION, .length = LENGTH,
                           .seq = log.found ? log.rec.seq + 1 : 1};
    for (uint32_t s = 0; s < SET_COUNT; s++) {
        r.data[defs[s].at] = (uint8_t)values[s];
        if (defs[s].size == 2)
            r.data[defs[s].at + 1] = (uint8_t)(values[s] >> 8);
    }
    r.data[UNSET_AT] = no_battery;
    r.data[OWN_AT] = own.set;
    for (uint32_t i = 0; i < 4; i++)
        r.data[OWN_AT + 1 + i] = (uint8_t)(own.password >> (8 * i));
    r.crc = ok_crc32(0, &r, offsetof(settings_record_t, crc));

    uint32_t sector = log.found ? log.sector : 0, slot = log.found ? log.slot + 1 : SLOTS;
    while (slot < SLOTS && !blank(offset(sector, slot), sizeof r))
        slot++; /* a half written one */
    if (slot >= SLOTS) {
        sector = log.found ? (sector + 1) % SECTORS : 0;
        slot = 0;
        if (!blank(offset(sector, 0), OK_SPI_SECTOR) && !ok_spi_erase(offset(sector, 0)))
            return;
    }
    ok_spi_program(offset(sector, slot), &r, sizeof r);
}

void settings_init(void)
{
    log_t log = {.found = false};

    if (ok_layout_present())
        log = newest();
    unpack(&log, values, &own, &no_battery);
    waiting = false;
}

const char *settings_name(setting_t s)
{
    return defs[s].name;
}

int settings_find(const char *name)
{
    for (int s = 0; s < SET_COUNT; s++) {
        if (strcmp(name, defs[s].name) == 0)
            return s;
    }
    return -1;
}

uint32_t settings_get(setting_t s)
{
    return values[s];
}

bool settings_set(setting_t s, uint32_t value, uint32_t now)
{
    if (!allowed(s, value) || (s == SET_PASSWORD && value == PASSWORD_OWN && !own.set))
        return false;
    bool first = s == SET_BATTERY && no_battery; /* also the default, once it is chosen */
    if (first)
        no_battery = false;
    if (values[s] != value || first) {
        values[s] = (uint16_t)value;
        settings_touch(now);
    }
    return true;
}

void settings_turn(setting_t s, int dir, bool wrap, uint32_t now)
{
    uint32_t i = 0, v = values[s], n = count_of(s);

    if (s == SET_PASSWORD && !own.set)
        n--; /* nothing to choose "own" with */

    if (s == SET_BRIGHTNESS) { /* to the next step, also from between two */
        if (dir > 0)
            v = v >= 100 ? (wrap ? 10 : 100) : v / 10 * 10 + 10;
        else
            v = v <= 10 ? (wrap ? 100 : 10) : (v - 1) / 10 * 10;
    } else {
        while (i + 1 < n && value_at(s, i) != v)
            i++;
        if (dir > 0)
            i = i + 1 < n ? i + 1 : (wrap ? 0 : i);
        else
            i = i ? i - 1 : (wrap ? n - 1 : 0);
        v = value_at(s, i);
    }
    settings_set(s, v, now);
}

bool settings_battery_chosen(void)
{
    return !no_battery;
}

bool settings_own(uint32_t *password)
{
    *password = own.password;
    return own.set;
}

void settings_set_own(uint32_t password, uint32_t now)
{
    own = (own_t){true, password};
    values[SET_PASSWORD] = PASSWORD_OWN;
    settings_touch(now);
}

void settings_touch(uint32_t now)
{
    waiting = true;
    changed_at = now;
}

void settings_step(uint32_t now)
{
    if (waiting && (int32_t)(now - changed_at) >= (int32_t)SETTINGS_DELAY_MS) {
        waiting = false;
        save();
    }
}

void settings_flush(void)
{
    waiting = false;
    save();
}
