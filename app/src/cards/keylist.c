/* SPDX-License-Identifier: MIT */
/* Two slots in the reserved area: a header, then six bytes a key. A new copy goes into the other slot, its header
 * last. A table of key numbers finds duplicates. One slice of the work a keylist_step(). */
#include "keylist.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "cards.h"
#include "crc32.h"
#include "ff.h"
#include "journal.h"
#include "keymem.h"
#include "mfc.h"
#include "ok_layout.h"
#include "ok_spi.h"
#include "plat.h"
#include "settings.h"
#include "text.h"
#include "volume.h"

#define AT            (OK_RESERVED_OFF + 0x40000u) /* above the journal */
#define KEYS_AT       36u
#define SLOT_SECTORS  8u
#define SLOT(i)       (AT + (i) * SLOT_SECTORS * OK_SPI_SECTOR)
#define TABLE_AT      SLOT(2u)
#define TABLE_SECTORS 4u
#define TABLE_SLOTS   (TABLE_SECTORS * OK_SPI_SECTOR / 2u) /* two bytes each, FFFF: free */
#define MAGIC         0x4C4B4B4Fu                          /* "OKKL" */
#define CHUNK         40u                                  /* keys held before they are programmed */
#define PROBE_MOST    128u                                 /* slots a key: lists made to collide */
#define NO_PLACE      UINT32_MAX
#define ENTRIES       256u                                 /* of the folder */
#define SLICE_MS      10u                                  /* of a step, and then the unit it is in */
#define FOLDER        "keys"
#define MEMORY        FOLDER "/" KEYMEM_FILE

_Static_assert((JOURNAL_SLOTS + 1u) * OK_SPI_SECTOR <= 0x40000u, "the journal reaches the key list");
_Static_assert(KEYS_AT + 6u * (KEYLIST_MOST + KEYMEM_MOST) <= SLOT_SECTORS * OK_SPI_SECTOR, "the key list fits");
_Static_assert(TABLE_SLOTS > KEYLIST_MOST + KEYMEM_MOST, "the table has free places");
_Static_assert(0x40000u + (2u * SLOT_SECTORS + TABLE_SECTORS) * OK_SPI_SECTOR <= 0x80000u, "the reserved area");

typedef struct {
    uint32_t magic, stamp; /* stamp: of the files it was made from */
    uint16_t count, files;
    uint32_t bad, dup, over;
    uint32_t keys_crc;
    uint16_t memory, seq; /* seq: the newer of the two slots */
    uint32_t self; /* of all fields above */
} head_t;
_Static_assert(sizeof(head_t) == KEYS_AT, "header");

static keylist_info_t info;
static uint32_t stamp, generation, writes, volume;
static bool stored, dirty, held;
static uint8_t slot; /* of the copy in use */
static uint16_t seq;
static const char *error;

typedef enum { P_IDLE, P_SCAN, P_TABLE, P_BUILD, P_DROP } phase_t;
static phase_t phase;
static uint32_t at_sector; /* of P_TABLE and P_DROP */

enum { ST_MEMORY, ST_FOLDER, ST_ENTRY };
enum { AT_START, IN_KEY, AT_REST, AT_BAD };

/* a pass over the files, resumable */
static struct {
    uint32_t crc, bytes, most, erased, to; /* most: keys of this part; erased: sectors of slot "to" */
    uint32_t entry, at;                    /* of the folder; of the file */
    keylist_info_t n;
    bool store, failed, memory, open;
    uint8_t stage, held;
    uint8_t keys[CHUNK * 6];
    /* of the line */
    uint8_t state, digits, key[6];
    DIR dir;
} p;
static FIL file;

static bool keys_crc(uint32_t from, uint32_t n, uint32_t *crc)
{
    uint8_t buf[64];

    *crc = 0;
    for (uint32_t at = 0; at < 6 * n; at += sizeof buf) {
        uint32_t len = 6 * n - at < sizeof buf ? 6 * n - at : sizeof buf;
        if (!ok_spi_read(from + KEYS_AT + at, buf, len))
            return false;
        *crc = ok_crc32(*crc, buf, len);
    }
    return true;
}

static bool whole(uint32_t i, head_t *h)
{
    uint32_t crc;

    return ok_spi_read(SLOT(i), h, sizeof *h) && h->magic == MAGIC && h->self == ok_crc32(0, h, offsetof(head_t, self)) &&
           h->count <= KEYLIST_MOST + KEYMEM_MOST && h->memory <= h->count && keys_crc(SLOT(i), h->count, &crc) &&
           crc == h->keys_crc;
}

/* info from the newer whole copy; none if neither is */
static void load(void)
{
    head_t h;

    memset(&info, 0, sizeof info);
    stored = false;
    stamp = 0;
    slot = 0;
    for (uint32_t i = 0; i < 2; i++) {
        if (!whole(i, &h) || (stored && (int16_t)(h.seq - seq) <= 0))
            continue;
        stored = true;
        slot = (uint8_t)i;
        seq = h.seq;
        stamp = h.stamp;
        info = (keylist_info_t){h.count, h.files, h.bad, h.dup, h.over, h.memory};
    }
}

static bool program(uint32_t off, const uint8_t *p, uint32_t len)
{
    while (len) {
        uint32_t n = OK_SPI_PAGE - off % OK_SPI_PAGE;
        if (n > len)
            n = len;
        if (!ok_spi_program(off, p, n))
            return false;
        off += n, p += n, len -= n;
    }
    return true;
}

static void flush(void)
{
    uint32_t n = p.held;

    while (p.erased * OK_SPI_SECTOR < KEYS_AT + 6u * p.n.count && !p.failed)
        p.failed = !ok_spi_erase(p.to + p.erased++ * OK_SPI_SECTOR);
    if (n && !program(p.to + KEYS_AT + 6u * (p.n.count - n), p.keys, 6 * n))
        p.failed = true;
    p.held = 0;
}

/* built in and tried on every card, or in the list already; if not, *place is free in the table,
 * or NO_PLACE: taken without an entry, a later copy of it is not noticed */
static bool there(const uint8_t key[6], uint32_t *place)
{
    uint32_t flashed = p.n.count - p.held, h = ok_crc32(0, key, 6) % TABLE_SLOTS;

    for (uint32_t i = 0; i < MFC_KEYS; i++) {
        if (mfc_keys[i].use == KEY_ANY && !memcmp(mfc_keys[i].key, key, 6))
            return true;
    }
    for (uint32_t i = 0; i < PROBE_MOST; i++, h = (h + 1) % TABLE_SLOTS) {
        uint16_t n;
        uint8_t old[6];
        if (!ok_spi_read(TABLE_AT + 2 * h, &n, sizeof n))
            break;
        if (n == 0xFFFF) {
            *place = h;
            return false;
        }
        if (n >= p.n.count)
            break;
        if (n >= flashed)
            memcpy(old, p.keys + 6 * (n - flashed), 6);
        else if (!ok_spi_read(p.to + KEYS_AT + 6u * n, old, 6))
            break;
        if (!memcmp(old, key, 6))
            return true;
        if (i + 1 == PROBE_MOST) {
            *place = NO_PLACE;
            return false;
        }
    }
    p.failed = true; /* the flash */
    return true;
}

static void take(void)
{
    uint32_t place;

    if (there(p.key, &place)) {
        p.n.dup++;
    } else if ((uint32_t)p.n.count - p.n.memory >= p.most) {
        p.n.over |= KEYLIST_OVER_KEYS;
    } else {
        uint16_t n = p.n.count;
        if (place != NO_PLACE && !program(TABLE_AT + 2 * place, (const uint8_t *)&n, sizeof n))
            p.failed = true;
        memcpy(p.keys + 6u * p.held, p.key, 6);
        p.held++;
        p.n.count++;
        if (p.held >= CHUNK)
            flush();
    }
}

static void line_end(void)
{
    if (p.state == IN_KEY && p.digits == 12)
        take();
    else if (p.state == IN_KEY || p.state == AT_BAD)
        p.n.bad++;
    p.state = AT_START;
    p.digits = 0;
}

/* 12 hex digits, then nothing that belongs to them */
static void character(int c)
{
    if (c == '\n') {
        line_end();
        return;
    }
    if (p.state == AT_START) {
        if (c == ' ' || c == '\t' || c == '\r')
            return;
        p.state = c == '#' ? AT_REST : IN_KEY;
    }
    if (p.state != IN_KEY)
        return;
    int v = card_hex_digit(c);
    if (p.digits < 12 && v >= 0) {
        p.key[p.digits / 2] = (uint8_t)(p.digits & 1 ? p.key[p.digits / 2] | v : v << 4);
        p.digits++;
        return;
    }
    bool word = (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z');
    if (p.digits == 12 && !word) {
        take();
        p.state = AT_REST;
    } else {
        p.state = AT_BAD;
    }
}

static bool key_file(const FILINFO *f)
{
    const char *dot = strrchr(f->fname, '.');

    if ((f->fattrib & (AM_DIR | AM_HID | AM_SYS)) || f->fname[0] == '.' || !dot || strlen(dot) != 4)
        return false;
    char e[3] = {(char)(dot[1] | 0x20), (char)(dot[2] | 0x20), (char)(dot[3] | 0x20)};
    return !memcmp(e, "txt", 3) || !memcmp(e, "dic", 3);
}

static bool same_name(const char *a, const char *b)
{
    while (*a && *b && (*a | 0x20) == (*b | 0x20))
        a++, b++;
    return !*a && !*b;
}

static void pass_begin(bool store)
{
    const uint32_t limits[] = {KEYLIST_MOST, KEYMEM_MOST, KEYLIST_BYTES};

    memset(&p, 0, sizeof p);
    p.store = store;
    p.most = KEYLIST_MOST;
    /* other limits or built-in keys: another copy */
    p.crc = ok_crc32(0, limits, sizeof limits);
    for (uint32_t i = 0; i < MFC_KEYS; i++)
        p.crc = ok_crc32(p.crc, mfc_keys[i].key, 6);
}

static bool open_list(const char *name)
{
    char path[sizeof FOLDER + 1 + FF_MAX_LFN];

    ok_snprintf(path, sizeof path, FOLDER "/%s", name);
    if (f_open(&file, path, FA_READ) != FR_OK)
        return false;
    p.crc = ok_crc32(p.crc, name, (uint32_t)strlen(name) + 1);
    p.state = AT_START;
    p.digits = 0;
    p.at = 0;
    p.open = true;
    return true;
}

/* the next piece of the open file; false: not readable */
static bool read_piece(void)
{
    static const uint8_t bom[3] = {0xEF, 0xBB, 0xBF};
    uint8_t buf[128];
    UINT n;

    if (f_read(&file, buf, sizeof buf, &n) != FR_OK)
        return false;
    bool end = !n;
    if (n > KEYLIST_BYTES - p.bytes) {
        n = KEYLIST_BYTES - p.bytes;
        p.n.over |= KEYLIST_OVER_SIZE;
        end = true; /* a line cut there is not judged */
    }
    p.bytes += n;
    p.crc = ok_crc32(p.crc, buf, n);
    for (UINT i = 0; p.store && i < n; i++, p.at++) {
        if (p.at >= 3 || buf[i] != bom[p.at])
            character(buf[i]);
    }
    if (!end)
        return true;
    if (p.store && !(p.n.over & KEYLIST_OVER_SIZE))
        line_end(); /* the last one may have no end */
    f_close(&file);
    p.open = false;
    return true;
}

enum { PASS_FAILED = -1, PASS_MORE, PASS_DONE };

/* the remembered keys come first and count by themselves, then the folder's lists */
static int pass_step(void)
{
    FILINFO f;
    FRESULT r;

    if (p.open) {
        if (!read_piece())
            return PASS_FAILED;
        if (p.open)
            return PASS_MORE;
        if (p.stage == ST_MEMORY) {
            p.memory = true;
            p.n.memory = p.n.count;
            p.n.bad = p.n.dup = p.n.over = 0; /* these are of the user's lists */
            p.bytes = 0;
            p.most = KEYLIST_MOST;
            p.stage = ST_FOLDER;
        } else if (p.n.over & KEYLIST_OVER_SIZE) {
            return PASS_DONE;
        }
        return PASS_MORE;
    }
    switch (p.stage) {
    case ST_MEMORY:
        if (!settings_get(SET_KEYMEM)) {
            p.stage = ST_FOLDER;
            return PASS_MORE;
        }
        r = f_stat(MEMORY, &f);
        if (r == FR_NO_FILE || r == FR_NO_PATH || (r == FR_OK && (f.fattrib & AM_DIR))) {
            p.stage = ST_FOLDER;
            return PASS_MORE;
        }
        p.most = KEYMEM_MOST;
        return r == FR_OK && open_list(KEYMEM_FILE) ? PASS_MORE : PASS_FAILED;
    case ST_FOLDER:
        r = f_opendir(&p.dir, FOLDER);
        p.stage = ST_ENTRY;
        return r == FR_NO_PATH ? PASS_DONE : r == FR_OK ? PASS_MORE : PASS_FAILED;
    default:
        if (f_readdir(&p.dir, &f) != FR_OK)
            return PASS_FAILED;
        if (!f.fname[0])
            return PASS_DONE;
        uint32_t i = p.entry++;
        if (same_name(f.fname, KEYMEM_FILE))
            return PASS_MORE;
        if (i >= ENTRIES || (key_file(&f) && p.n.files >= KEYLIST_FILES)) {
            p.n.over |= KEYLIST_OVER_FILES;
            return PASS_DONE;
        }
        if (!key_file(&f))
            return PASS_MORE;
        p.n.files++;
        return open_list(f.fname) ? PASS_MORE : PASS_FAILED;
    }
}

static void end(const char *why)
{
    error = why;
    phase = P_IDLE;
    if (!held && volume == volume_generation())
        volume_unmount();
}

static void begin(void)
{
    dirty = false;
    writes = app_write_count();
    load();
    held = cards_listed(); /* the list of saved cards holds the volume, which is current then */
    error = T("drive not readable"); /* the old copy stays */
    if (!held && !volume_mount())
        return;
    volume = volume_generation();
    pass_begin(false);
    phase = P_SCAN;
}

/* the copy of what the build pass saw, then the old one goes */
static const char *seal(void)
{
    head_t h;
    bool old = stored;

    flush();
    memset(&h, 0, sizeof h);
    h.magic = MAGIC;
    h.stamp = p.crc;
    h.count = p.n.count;
    h.files = p.n.files;
    h.bad = p.n.bad;
    h.dup = p.n.dup;
    h.over = p.n.over;
    h.memory = p.n.memory;
    h.seq = (uint16_t)(old ? seq + 1 : 0);
    if (p.failed || !keys_crc(p.to, h.count, &h.keys_crc))
        return "flash write failed";
    h.self = ok_crc32(0, &h, offsetof(head_t, self));
    if (!program(p.to, (const uint8_t *)&h, sizeof h))
        return "flash write failed";
    if (old && !ok_spi_erase(SLOT(slot)))
        return "flash erase failed";
    return NULL;
}

static void work(void)
{
    int r;

    switch (phase) {
    case P_IDLE:
        begin();
        break;
    case P_SCAN:
        r = pass_step();
        if (r == PASS_MORE)
            break;
        at_sector = 0;
        if (r == PASS_FAILED)
            end(T("drive not readable"));
        else if (p.n.files || p.memory ? !stored || stamp != p.crc : stored)
            phase = p.n.files || p.memory ? P_TABLE : P_DROP;
        else
            end(NULL);
        break;
    case P_TABLE:
        if (at_sector < TABLE_SECTORS) {
            if (!ok_spi_erase(TABLE_AT + at_sector++ * OK_SPI_SECTOR))
                end("flash erase failed");
            break;
        }
        pass_begin(true);
        p.to = SLOT(stored ? slot ^ 1u : 0u);
        p.erased = 1;
        if (!ok_spi_erase(p.to))
            end("flash erase failed");
        else
            phase = P_BUILD;
        break;
    case P_BUILD:
        r = pass_step();
        if (r == PASS_MORE)
            break;
        const char *why = r == PASS_FAILED ? T("drive not readable") : seal();
        if (!why) {
            load();
            generation++;
        }
        end(why);
        break;
    default: /* no list any more */
        if (!ok_spi_erase(SLOT(at_sector))) {
            end("flash erase failed");
        } else if (++at_sector >= 2) {
            load();
            generation++;
            end(NULL);
        }
    }
}

void keylist_step(void)
{
    /* something else changed the drive or took the volume: from the start */
    if (phase != P_IDLE && (dirty || writes != app_write_count() || volume != volume_generation())) {
        phase = P_IDLE;
        dirty = true;
    }
    if (phase == P_IDLE && !keylist_stale())
        return;
    uint32_t from = plat_millis();
    do
        work();
    while (phase != P_IDLE && plat_millis() - from < SLICE_MS);
}

void keylist_init(void)
{
    phase = P_IDLE;
    load();
    error = NULL;
    dirty = true;
    writes = 0;
    generation++;
}

void keylist_dirty(void)
{
    dirty = true;
}

bool keylist_stale(void)
{
    return dirty || writes != app_write_count() || phase != P_IDLE;
}

uint32_t keylist_count(void)
{
    return info.count;
}

bool keylist_key(uint32_t i, uint8_t key[6])
{
    return i < info.count && ok_spi_read(SLOT(slot) + KEYS_AT + 6 * i, key, 6);
}

uint32_t keylist_generation(void)
{
    return generation;
}

const keylist_info_t *keylist_info(void)
{
    return &info;
}

const char *keylist_error(void)
{
    return error;
}
