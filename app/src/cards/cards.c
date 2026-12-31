/* SPDX-License-Identifier: MIT */
/* Every change to the drive goes through the journal, so a power cut leaves the old state or the
 * new one. The list keeps a few bytes per file and reads names from the directory again. */
#include "cards.h"
#include "lf_id.h"

#include <stdio.h>
#include <string.h>

#include "app.h"
#include "card.h"
#include "cardmode.h"
#include "ff.h"
#include "journal.h"
#include "keymem.h"
#include "memcard.h"
#include "mfc.h"
#include "ntag.h"
#include "plat.h"
#include "reading.h"
#include "sectors.h"
#include "session.h"
#include "sim.h"
#include "sim_save.h"
#include "text.h"
#include "volume.h"
#include "work.h"
#include "write.h"

#define FOLDER    "cards"
#define TEMP      FOLDER "/save.tmp"
#define CHUNK     512u
#define PER_STEP  16u  /* directory entries */
#define NAMES     999u /* copies of one name */
#define COPY      " sim" /* ends the name of a copy, a number may follow */
#define KEY       5u   /* bytes of the name compared at a time */
#define EVERY     64u  /* files between two marks in the directory */
#define MARKS     ((CARDS_MOST + EVERY - 1) / EVERY)
#define PATH      (sizeof FOLDER + 1 + CARDS_FILE_MAX)

enum { P_NONE, P_WAIT, P_BEGIN, P_WALK, P_CREATE, P_WRITE, P_CHECK, P_VERIFY, P_RENAME, P_COMMIT, P_APPLY,
       P_OPEN, P_READ, P_FIND };

typedef struct {
    uint16_t slot, group; /* number among the files in directory order; equal so far */
    uint8_t kind, key[KEY];
} entry_t;

/* An operation puts the list away, so both use the work area. */
typedef union {
    card_t card;            /* being saved, or being loaded */
    entry_t e[CARDS_MOST];  /* the list */
} mem_t;
_Static_assert(sizeof(mem_t) <= WORK_SIZE, "work area too small");
static mem_t *mem; /* set by each work_take() */

/* ---- the operation ---- */

static struct {
    cards_op_t op;
    uint8_t phase;
    uint32_t started, volume, writes, card, edits;
    const char *error, *ext;
    char name[CARDS_NAME_MAX + 1];          /* wanted */
    char file[CARDS_FILE_MAX + 1];          /* to rename, delete or load */
    /* cards_result(): file[] after a load or replace, so one long name does for both; else made[] */
    bool in_file;
    char made[CARDS_NAME_MAX + sizeof ".rfid"];
    uint32_t used[(NAMES + 32) / 32];       /* suffixes taken */
    uint32_t line, at, len;                 /* of the text being written */
    char text[CARDFILE_LINE];
    uint16_t number;                        /* of the copy's name being tried */
    bool found;                             /* CARDS_LOOK */
} j;

static const char *copy_error;
static bool copied;
static char later[CARDS_FILE_MAX + 1]; /* a load that waits for a copy */
static bool load_waits;

static cardfile_t parser;
static FIL fil;
static DIR dir;

/* the card in memory and the file it is in */
static uint32_t saved_card;
static bool saved;
static char saved_file[CARDS_FILE_MAX + 1];

/* ---- the list ---- */

enum { L_NONE, L_START, L_WALK, L_REFINE };

static struct {
    uint8_t state;
    bool listed, more;
    uint32_t count, seen, depth, volume, writes, stamp;
    int32_t found, want;
    const char *error;
    const char *focus; /* the caller's */
    struct {           /* where a DIR was; the rest of it is that of dir */
        DWORD dptr, clust;
        LBA_t sect;
        BYTE *dir;
    } mark[MARKS];
    DIR dir;
} l;

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static bool same_text(const char *a, const char *b)
{
    while (*a && lower((uint8_t)*a) == lower((uint8_t)*b))
        a++, b++;
    return *a == *b;
}

/* ".nfc", ".rfid" or ".t55" at the end of a name with something before it, NULL if none */
static const char *ext_of(const char *file)
{
    const char *dot = strrchr(file, '.');

    if (!dot || dot == file)
        return NULL;
    return same_text(dot, ".nfc") ? ".nfc" : same_text(dot, ".rfid") ? ".rfid" : same_text(dot, ".t55") ? ".t55" : NULL;
}

/* of a file that ext_of() takes */
static cardfile_format_t format_of(const char *file)
{
    const char *ext = ext_of(file);

    return ext[1] == 'n' ? FILE_NFC : ext[1] == 'r' ? FILE_RFID : FILE_T55;
}

static bool name_char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (c && strchr(" -_()", c));
}

void cards_clean_name(const char *s, char out[CARDS_NAME_MAX + 1])
{
    size_t o = 0;

    for (; *s && o < CARDS_NAME_MAX; s++) {
        if (o || *s != ' ')
            out[o++] = name_char(*s) ? *s : '_';
    }
    while (o && out[o - 1] == ' ')
        o--;
    out[o] = 0;
}

bool cards_name_ok(const char *name)
{
    size_t n = strlen(name);

    if (!n || n > CARDS_NAME_MAX || name[0] == ' ' || name[n - 1] == ' ')
        return false;
    for (size_t i = 0; i < n; i++) {
        if (!name_char(name[i]))
            return false;
    }
    return true;
}

bool cards_file_ok(const char *file)
{
    return strlen(file) <= CARDS_FILE_MAX && !strpbrk(file, "/\\:") && ext_of(file);
}

static void path_of(char out[PATH], const char *file)
{
    ok_snprintf(out, PATH, FOLDER "/%s", file);
}

bool cards_can_save(void)
{
    return cardfile_ext(memcard()) && !reading_active() && !write_busy();
}

const char *cards_file(void)
{
    return saved && saved_card == memcard_generation() ? saved_file : NULL;
}

bool cards_unsaved(void)
{
    return cardfile_ext(memcard()) && (!cards_file() || memcard_changed());
}

static void remember(const char *file, uint32_t card)
{
    memcard_saved(card, j.edits);
    saved = true;
    saved_card = card;
    ok_snprintf(saved_file, sizeof saved_file, "%s", file);
}

/* ---- names ---- */

/* "type uid" */
static void suggested(const card_t *c, char out[CARDS_NAME_MAX + 1])
{
    char hex[3 * ISO_UID_MAX + 1], s[48];

    if (c->kind == CARD_EM4100) {
        card_hex(hex, c->em_id, EM4100_ID, 0);
        ok_snprintf(s, sizeof s, "EM4100 %s", hex);
    } else if (c->kind == CARD_NSC) {
        card_hex(hex, c->em_id, EM4100_ID, 0);
        ok_snprintf(s, sizeof s, "NSC %s", hex);
    } else if (c->kind == CARD_FELICA) {
        card_hex(hex, c->fel.idm, FEL_ID, 0);
        ok_snprintf(s, sizeof s, "%s %s", c->fel.ic == FEL_IC_LITE_S ? "Lite-S" : "FeliCa", hex);
    } else if (c->kind == CARD_HID && hid_is_26(c->hid)) {
        ok_snprintf(s, sizeof s, "HID %u %u", (unsigned)hid_facility(c->hid), (unsigned)hid_number(c->hid));
    } else if (c->kind == CARD_HID) {
        hid_hex(hex, c->hid);
        ok_snprintf(s, sizeof s, "HID %s", hex);
    } else if (c->kind == CARD_FDXB) {
        card_fdxb_digits(hex, c->fdx_number);
        ok_snprintf(s, sizeof s, "FDXB %03u %s", c->fdx_country, hex);
    } else if (c->kind == CARD_T5577) {
        ok_snprintf(s, sizeof s, "T5577 %08lX", (unsigned long)c->t55[0]);
    } else if (card_is_id(c)) {
        ok_snprintf(s, sizeof s, "%s %08lX", lfid_name(c->kind), (unsigned long)c->t55[T55_PAGE0 + 1]);
    } else if (c->kind == CARD_ULTRALIGHT) {
        card_hex(hex, c->id.uid, c->id.uid_len, 0);
        ok_snprintf(s, sizeof s, "%s %s", nt_types[c->nt.type].brief, hex);
    } else {
        static const char *const types[MFC_TYPES] = {"4K", "2K", "1K", "1K", "Mini"};
        card_hex(hex, c->id.uid, c->id.uid_len, 0);
        const char *other = !card_uid_only(c) ? "NFC" : card_bare_name(&c->id)[0] == 'S' ? "SM7" : "CPU";
        ok_snprintf(s, sizeof s, "%s %s", c->kind == CARD_CLASSIC ? types[c->type] : other, hex);
    }
    cards_clean_name(s, out); /* "UL ?" and "I2C+" have characters no name may have */
}

/* the name with the number n behind it, cut to fit */
static void numbered(const char *base, uint32_t n, char out[CARDS_NAME_MAX + 1])
{
    char tail[8] = "";
    size_t keep = strlen(base);

    if (n > 1)
        ok_snprintf(tail, sizeof tail, " %u", (unsigned)n);
    if (keep > CARDS_NAME_MAX - strlen(tail))
        keep = CARDS_NAME_MAX - strlen(tail);
    while (keep && base[keep - 1] == ' ')
        keep--;
    ok_snprintf(out, CARDS_NAME_MAX + 1, "%.*s%s", (int)keep, base, tail);
}

/* does this file take one of the numbers? */
static void note_name(const char *file)
{
    size_t n = strlen(file), e = strlen(j.ext);
    char stem[CARDS_NAME_MAX + 1], want[CARDS_NAME_MAX + 1];
    uint32_t number = 0, scale = 1;

    if (n <= e || n - e > CARDS_NAME_MAX || !same_text(file + n - e, j.ext))
        return;
    ok_snprintf(stem, sizeof stem, "%.*s", (int)(n - e), file);
    size_t i = strlen(stem);
    while (i && stem[i - 1] >= '0' && stem[i - 1] <= '9' && scale <= 100) {
        number += (uint32_t)(stem[--i] - '0') * scale;
        scale *= 10;
    }
    if (!i || stem[i - 1] != ' ')
        number = 0;
    for (uint32_t k = 0; k < 2; k++) {
        uint32_t m = k ? number : 1;
        if (m < 1 || m > NAMES || (k && m < 2))
            continue;
        numbered(j.name, m, want);
        if (same_text(stem, want))
            j.used[m / 32] |= 1u << (m % 32);
    }
}

static bool free_name(char out[CARDS_NAME_MAX + 1])
{
    for (uint32_t n = 1; n <= NAMES; n++) {
        if (!(j.used[n / 32] >> (n % 32) & 1)) {
            numbered(j.name, n, out);
            return true;
        }
    }
    return false;
}

/* length of the name in front of " sim" or " sim 2", 0: not the name of a copy */
static size_t copy_of(const char *stem, size_t n)
{
    size_t digits = 0, tail = sizeof COPY - 1;
    char end[sizeof COPY];

    while (digits < n && stem[n - digits - 1] >= '0' && stem[n - digits - 1] <= '9')
        digits++;
    if (digits && digits < n && stem[n - digits - 1] == ' ')
        n -= digits + 1;
    if (n <= tail)
        return 0;
    ok_snprintf(end, sizeof end, "%.*s", (int)tail, stem + n - tail);
    return same_text(end, COPY) ? n - tail : 0;
}

static size_t stem_len(const char *file)
{
    return strlen(file) - strlen(ext_of(file));
}

bool cards_file_is_copy(void)
{
    const char *file = cards_file();

    return file && copy_of(file, stem_len(file));
}

/* j.made: the copy's name with the number n */
static void name_copy(uint32_t n)
{
    char tail[sizeof COPY + 8] = COPY;
    size_t keep = strlen(j.name);

    if (n > 1)
        ok_snprintf(tail, sizeof tail, COPY " %u", (unsigned)n);
    if (keep > CARDS_NAME_MAX - strlen(tail))
        keep = CARDS_NAME_MAX - strlen(tail);
    while (keep && j.name[keep - 1] == ' ')
        keep--;
    ok_snprintf(j.made, sizeof j.made, "%.*s%s%s", (int)keep, j.name, tail, j.ext);
}

static bool writes_drive(cards_op_t op)
{
    return op == CARDS_SAVE || op == CARDS_COPY || op == CARDS_REPLACE || op == CARDS_RENAME || op == CARDS_DELETE;
}

/* ---- running ---- */

bool cards_busy(void)
{
    return j.phase != P_NONE || load_waits;
}

bool cards_copying(void)
{
    return j.phase != P_NONE && j.op == CARDS_COPY;
}

bool cards_waiting(void)
{
    return j.phase == P_WAIT;
}

bool cards_writing(void)
{
    return writes_drive(j.op) && j.phase > P_WAIT;
}

cards_op_t cards_op(void)
{
    return load_waits ? CARDS_LOAD : j.op;
}

const char *cards_error(void)
{
    return load_waits || j.op == CARDS_COPY || j.op == CARDS_LOOK ? NULL : j.error;
}

const char *cards_copy_error(void)
{
    return copy_error;
}

bool cards_copied(void)
{
    return copied;
}

int cards_looked(void)
{
    return j.op != CARDS_LOOK || j.error ? -1 : j.found;
}

const char *cards_result(void)
{
    return j.in_file ? j.file : j.made;
}

/* once a caller's name is copied: it may have been the last result */
static void no_result(void)
{
    j.in_file = false;
    j.made[0] = 0;
}

bool cards_failed(void)
{
    return writes_drive(j.op) && j.op != CARDS_COPY && j.error && j.card == memcard_generation();
}

static void end(const char *why)
{
    bool wrote = cards_writing();

    j.error = why;
    if (j.op == CARDS_COPY && !cards_stopped())
        copy_error = why;
    j.phase = P_NONE;
    journal_abort(); /* nothing of an unfinished change reaches the drive */
    volume_unmount();
    session_end(SESSION_CARDS);
    if (wrote)
        app_drive_written(); /* the PC reads it again once it sees it again */
}

static const char *stopped(void)
{
    return T("stopped");
}

bool cards_stopped(void)
{
    return j.error && j.error == stopped();
}

void cards_cancel(void)
{
    if (load_waits)
        load_waits = false;
    else if (cards_busy() && !cards_copying() && !cards_writing())
        end(stopped());
}

static const char *start(cards_op_t op)
{
    if (j.phase != P_NONE && !cards_writing() && (j.op == CARDS_LOOK || (j.op == CARDS_COPY && op != CARDS_LOOK)))
        end(stopped());
    /* the last copy is made on the way out, and a load may wait for it */
    uint32_t not_with = RUN_JOB | RUN_UPDATE | RUN_WRITE | RUN_FREQ | (op == CARDS_COPY ? 0u : RUN_ACTION | RUN_CARDS);
    if (j.phase != P_NONE || app_running(not_with)) /* a report waits */
        return T("busy");
    if (!app_layout())
        return T("no drive");
    keymem_yield();
    j.op = op;
    j.error = NULL;
    j.phase = writes_drive(op) ? P_WAIT : P_BEGIN;
    j.started = plat_millis();
    j.writes = app_write_count();
    j.card = memcard_generation();
    j.edits = memcard_edits();
    l.state = L_NONE; /* the list gives way */
    l.listed = false;
    return NULL;
}

/* the card in memory, as it is now */
static void take_card(void)
{
    mem = work_take(WORK_CARD);
    mem->card = *memcard();
}

static const char *begin_save(cards_op_t op, const char *name)
{
    char wanted[CARDS_NAME_MAX + 1] = ""; /* may point at the last result */

    if (reading_active() || write_busy())
        return T("busy");
    if (memcard()->kind == CARD_14443B)
        return T("an ISO 14443-B card cannot be saved");
    if (!cardfile_ext(memcard()))
        return T("no card to save");
    if (name && !cards_name_ok(name))
        return T("bad name");
    if (name)
        ok_snprintf(wanted, sizeof wanted, "%s", name);
    const char *why = start(op);
    if (why)
        return why;
    no_result();
    take_card();
    j.ext = cardfile_ext(&mem->card);
    if (*wanted)
        ok_snprintf(j.name, sizeof j.name, "%s", wanted);
    else
        suggested(&mem->card, j.name);
    return NULL;
}

const char *cards_save(const char *name)
{
    return begin_save(CARDS_SAVE, name);
}

const char *cards_replace(void)
{
    const char *file = cards_file(), *ext = cardfile_ext(memcard());

    if (reading_active() || write_busy())
        return T("busy");
    if (!file || !ext || !same_text(ext_of(file), ext))
        return T("the card is in no file");
    const char *why = start(CARDS_REPLACE);
    if (why)
        return why;
    no_result();
    take_card();
    ok_snprintf(j.file, sizeof j.file, "%s", saved_file);
    j.in_file = true;
    return NULL;
}

/* j.name and j.in_file: where the copy of this card goes */
static void name_of_copy(const card_t *c)
{
    const char *file = cards_file();
    char stem[CARDS_FILE_MAX + 1];
    size_t base = 0;

    no_result();
    j.ext = cardfile_ext(c);
    j.name[0] = 0;
    if (file && same_text(ext_of(file), j.ext)) {
        base = copy_of(file, stem_len(file));
        ok_snprintf(stem, sizeof stem, "%.*s", (int)(base ? base : stem_len(file)), file);
        cards_clean_name(stem, j.name);
    }
    if (base) {
        ok_snprintf(j.file, sizeof j.file, "%s", file);
        j.in_file = true;
    }
    if (!j.name[0])
        suggested(c, j.name);
    j.number = 1;
}

const char *cards_copy(void)
{
    if (reading_active() || write_busy())
        return T("busy");
    if (!memcard()->id.uid_len || !cardfile_ext(memcard()))
        return T("no card to save");
    const char *why = start(CARDS_COPY);
    if (why)
        return why;
    copy_error = NULL;
    copied = false;
    take_card();
    name_of_copy(&mem->card);
    return NULL;
}

const char *cards_look(void)
{
    if (!memcard()->id.uid_len || !cardfile_ext(memcard()))
        return T("no card to save");
    const char *why = start(CARDS_LOOK);
    if (why)
        return why;
    j.found = false;
    name_of_copy(memcard());
    return NULL;
}

const char *cards_suggest(void)
{
    const char *why = begin_save(CARDS_SUGGEST, NULL);
    if (!why)
        ok_snprintf(j.made, sizeof j.made, "%s", j.name); /* if the folder cannot be looked at */
    return why;
}

static const char *begin_file(cards_op_t op, const char *file)
{
    if (!cards_file_ok(file))
        return T("no such file");
    const char *why = start(op);
    if (why)
        return why;
    memmove(j.file, file, strlen(file) + 1); /* may be the last result */
    no_result();
    return NULL;
}

const char *cards_rename(const char *file, const char *name)
{
    char wanted[CARDS_NAME_MAX + 1];

    if (!cards_name_ok(name))
        return T("bad name");
    ok_snprintf(wanted, sizeof wanted, "%s", name); /* may be the last result */
    const char *why = begin_file(CARDS_RENAME, file);
    if (why)
        return why;
    memcpy(j.name, wanted, sizeof j.name);
    return NULL;
}

const char *cards_delete(const char *file)
{
    return begin_file(CARDS_DELETE, file);
}

const char *cards_load(const char *file)
{
    if (reading_active() || write_busy())
        return T("busy");
    if (!load_waits && (cards_copying() || sim_save_last()) && cards_file_ok(file)) {
        memmove(later, file, strlen(file) + 1);
        load_waits = true;
        return NULL;
    }
    return begin_file(CARDS_LOAD, file);
}

static void waiting_load(void)
{
    if (j.phase != P_NONE || sim_save_last())
        return;
    load_waits = false;
    const char *why = cards_load(later);
    if (why) {
        j.op = CARDS_LOAD;
        j.error = why;
    }
}

static const char *why_not(FRESULT r)
{
    switch (r) {
    case FR_NO_FILE:
    case FR_NO_PATH:
        return T("no such file");
    case FR_INVALID_NAME:
        return T("bad name");
    case FR_EXIST:
        return T("name exists");
    case FR_DENIED:
        return T("drive full or file read only");
    default:
        return T("drive error");
    }
}

/* the next piece of the card's text; 0 at its end */
static uint32_t next_text(uint8_t *out, uint32_t size)
{
    uint32_t n = 0;

    while (n < size) {
        if (j.at >= j.len) {
            j.len = cardfile_line(&mem->card, j.line, j.text);
            j.at = 0;
            if (!j.len)
                break;
            j.line++;
        }
        uint32_t take = j.len - j.at < size - n ? j.len - j.at : size - n;
        memcpy(out + n, j.text + j.at, take);
        j.at += take;
        n += take;
    }
    return n;
}

static void rewind_text(void)
{
    j.line = j.at = j.len = 0;
}

static void step_begin(void)
{
    char a[PATH], b[PATH];
    FILINFO info;

    if (!volume_mount()) {
        end(T("drive not readable"));
        return;
    }
    j.volume = volume_generation();
    if (writes_drive(j.op) && !journal_begin()) {
        end(T("drive error"));
        return;
    }
    FRESULT r = FR_OK;
    switch (j.op) {
    case CARDS_LOOK:
        j.phase = P_FIND;
        break;
    case CARDS_COPY:
    case CARDS_REPLACE:
    case CARDS_SAVE:
        r = f_mkdir(FOLDER);
        if (r != FR_OK && r != FR_EXIST) {
            end(why_not(r));
            return;
        }
        r = f_unlink(TEMP); /* left by an earlier save */
        if (r != FR_OK && r != FR_NO_FILE) {
            end(why_not(r));
            return;
        }
        if (j.op != CARDS_SAVE) {
            j.phase = j.op == CARDS_REPLACE ? P_CREATE : P_FIND;
            break;
        }
        /* fall through */
    case CARDS_SUGGEST:
        memset(j.used, 0, sizeof j.used);
        r = f_opendir(&dir, FOLDER);
        if (r == FR_NO_PATH && j.op == CARDS_SUGGEST) {
            ok_snprintf(j.made, sizeof j.made, "%s", j.name);
            end(NULL);
        } else if (r != FR_OK) {
            end(why_not(r));
        } else {
            j.phase = P_WALK;
        }
        break;
    case CARDS_RENAME:
        path_of(a, j.file);
        ok_snprintf(j.made, sizeof j.made, "%s%s", j.name, ext_of(j.file));
        path_of(b, cards_result());
        r = f_stat(a, &info);
        if (r == FR_OK && (info.fattrib & AM_DIR))
            r = FR_NO_FILE;
        if (r == FR_OK)
            r = f_rename(a, b);
        if (r != FR_OK)
            end(why_not(r));
        else
            j.phase = P_COMMIT;
        break;
    case CARDS_DELETE:
        path_of(a, j.file);
        r = f_stat(a, &info);
        if (r == FR_OK && (info.fattrib & AM_DIR))
            r = FR_NO_FILE;
        if (r == FR_OK)
            r = f_unlink(a);
        if (r != FR_OK)
            end(why_not(r));
        else
            j.phase = P_COMMIT;
        break;
    default:
        j.phase = P_OPEN;
    }
}

static void step_walk(void)
{
    FILINFO info;

    for (uint32_t n = 0; n < PER_STEP; n++) {
        if (f_readdir(&dir, &info) != FR_OK) {
            end(T("drive error"));
            return;
        }
        if (info.fname[0]) {
            note_name(info.fname);
            continue;
        }
        char name[CARDS_NAME_MAX + 1];
        if (!free_name(name)) {
            end(T("too many cards of this name"));
        } else if (j.op == CARDS_SUGGEST) {
            ok_snprintf(j.made, sizeof j.made, "%s", name);
            end(NULL);
        } else {
            ok_snprintf(j.made, sizeof j.made, "%s%s", name, j.ext);
            j.phase = P_CREATE;
        }
        return;
    }
}

/* is the file one of the card with this UID? */
static bool same_uid(const char *path, const iso_id_t *id)
{
    uint8_t head[CHUNK], uid[ISO_UID_MAX];
    UINT got = 0;

    if (f_open(&fil, path, FA_READ) != FR_OK)
        return false;
    FRESULT r = f_read(&fil, head, sizeof head, &got);
    f_close(&fil);
    return r == FR_OK && cardfile_uid(head, got, uid) == id->uid_len && !memcmp(uid, id->uid, id->uid_len);
}

/* the copy's name: free, or this card's; a name a step */
static void step_find(void)
{
    const iso_id_t *id = j.op == CARDS_COPY ? &mem->card.id : &memcard()->id;
    char path[PATH];
    FILINFO info;

    if (!j.in_file)
        name_copy(j.number);
    path_of(path, cards_result());
    FRESULT r = f_stat(path, &info);
    bool none = r == FR_NO_FILE || r == FR_NO_PATH;
    if (r != FR_OK && !none) {
        end(why_not(r));
    } else if (none || (!(info.fattrib & (AM_DIR | AM_RDO)) && same_uid(path, id))) {
        j.found = !none;
        if (j.op == CARDS_COPY)
            j.phase = P_CREATE;
        else
            end(NULL);
    } else if (j.in_file) {
        j.in_file = false;
    } else if (++j.number > NAMES) {
        end(T("too many cards of this name"));
    }
}

static void step_write(void)
{
    uint8_t buf[CHUNK];
    UINT done = 0;
    uint32_t n = next_text(buf, sizeof buf);

    if (!n) {
        FRESULT r = f_close(&fil);
        if (r != FR_OK)
            end(why_not(r));
        else
            j.phase = P_CHECK;
        return;
    }
    FRESULT r = f_write(&fil, buf, n, &done);
    if (r != FR_OK)
        end(why_not(r));
    else if (done != n)
        end(T("drive full"));
}

static void step_verify(void)
{
    uint8_t want[CHUNK / 2], have[CHUNK / 2];
    UINT got = 0;
    uint32_t n = next_text(want, sizeof want);

    if (f_read(&fil, have, sizeof have, &got) != FR_OK || got != n || memcmp(want, have, n) != 0) {
        end(T("the file does not read back"));
        return;
    }
    if (!n) {
        f_close(&fil);
        j.phase = P_RENAME;
    }
}

static void step_read(void)
{
    uint8_t buf[CHUNK];
    UINT got = 0;

    if (f_read(&fil, buf, sizeof buf, &got) != FR_OK) {
        end(T("drive error"));
        return;
    }
    if (got) {
        if (!cardfile_feed(&parser, buf, got))
            end(cardfile_end(&parser));
        return;
    }
    const char *why = cardfile_end(&parser);
    if (!why) {
        memcard_set(&mem->card);
        j.edits = memcard_edits();
        remember(j.file, memcard_generation());
        j.in_file = true;
    }
    end(why);
}

static void finished(void)
{
    copied |= j.op == CARDS_COPY;
    if (j.op == CARDS_SAVE || j.op == CARDS_REPLACE || j.op == CARDS_COPY)
        remember(cards_result(), j.card);
    else if (saved && same_text(saved_file, j.file)) {
        if (j.op == CARDS_RENAME)
            ok_snprintf(saved_file, sizeof saved_file, "%s", j.made);
        else
            saved = false;
    }
    end(NULL);
}

static void op_step(uint32_t now)
{
    FRESULT r;

    if (j.phase == P_WAIT) {
        if (session_quiet()) {
            if (j.op == CARDS_COPY && j.card == memcard_generation() && sim_busy()) {
                take_card(); /* as it is now */
                j.edits = memcard_edits();
            }
            if ((j.op == CARDS_SAVE || j.op == CARDS_REPLACE || j.op == CARDS_COPY) && !work_mine(WORK_CARD)) {
                /* an update had the area: copy again, if it is still the same card */
                if (reading_active() || j.card != memcard_generation() || j.edits != memcard_edits()) {
                    end(T("the PC is using the drive"));
                    return;
                }
                take_card();
            }
            session_begin(SESSION_CARDS, now);
            j.writes = app_write_count();
            j.phase = P_BEGIN;
        } else if (now - j.started >= SESSION_WAIT_MS) {
            end(T("the PC is using the drive"));
        }
        return;
    }
    if (j.phase > P_BEGIN && j.phase < P_APPLY && j.volume != volume_generation()) {
        end(T("drive error"));
        return;
    }
    if (!writes_drive(j.op) && j.writes != app_write_count()) {
        end(T("the PC is using the drive"));
        return;
    }
    switch (j.phase) {
    case P_BEGIN:
        step_begin();
        break;
    case P_WALK:
        step_walk();
        break;
    case P_FIND:
        step_find();
        break;
    case P_CREATE:
        r = f_open(&fil, TEMP, FA_CREATE_ALWAYS | FA_WRITE);
        if (r != FR_OK) {
            end(why_not(r));
        } else {
            rewind_text();
            j.phase = P_WRITE;
        }
        break;
    case P_WRITE:
        step_write();
        break;
    case P_CHECK:
        if (f_open(&fil, TEMP, FA_READ) != FR_OK) {
            end(T("the file does not read back"));
        } else {
            rewind_text();
            j.phase = P_VERIFY;
        }
        break;
    case P_VERIFY:
        step_verify();
        break;
    case P_RENAME: {
        char b[PATH];
        path_of(b, cards_result());
        r = j.op != CARDS_SAVE ? f_unlink(b) : FR_OK; /* the journal makes the two one */
        if (r == FR_OK || r == FR_NO_FILE)
            r = f_rename(TEMP, b);
        if (r != FR_OK)
            end(why_not(r));
        else
            j.phase = P_COMMIT;
        break;
    }
    case P_COMMIT:
        if (!journal_commit())
            end("flash error");
        else
            j.phase = P_APPLY;
        break;
    case P_APPLY:
        if (!journal_apply_step())
            end("flash error"); /* finished at the next start or change */
        else if (!journal_pending())
            finished();
        break;
    case P_OPEN: {
        char a[PATH];
        path_of(a, j.file);
        r = f_open(&fil, a, FA_READ);
        if (r != FR_OK) {
            end(why_not(r));
        } else if (f_size(&fil) > CARDFILE_MAX) {
            end(T("file too large"));
        } else {
            mem = work_take(WORK_CARD);
            cardfile_begin(&parser, &mem->card, format_of(j.file));
            j.phase = P_READ;
        }
        break;
    }
    default:
        if (!work_mine(WORK_CARD))
            end(T("the PC is using the drive"));
        else
            step_read();
    }
}

/* ---- the list: a walk for the first bytes of each name, more walks while some are equal ---- */

void cards_unlist(void)
{
    l.state = L_NONE;
    l.listed = false;
}

void cards_scan(const char *focus)
{
    keymem_yield();
    l.state = L_START;
    l.listed = false;
    l.error = NULL;
    l.found = l.want = -1;
    l.focus = focus;
}

bool cards_scanning(void)
{
    return l.state != L_NONE;
}

uint32_t cards_stamp(void)
{
    return l.stamp;
}

bool cards_listed(void)
{
    return l.listed && work_mine(WORK_LIST) && l.volume == volume_generation() && l.writes == app_write_count();
}

const char *cards_list_error(void)
{
    return l.error;
}

uint32_t cards_count(void)
{
    return cards_listed() ? l.count : 0;
}

bool cards_more(void)
{
    return cards_listed() && l.more;
}

cardfile_kind_t cards_kind(uint32_t i)
{
    return i < cards_count() ? (cardfile_kind_t)mem->e[i].kind : CARDFILE_UNKNOWN;
}

int32_t cards_found(void)
{
    int32_t i = cards_listed() ? l.found : -1;

    if (i >= 0)
        l.found = -1;
    return i;
}

static bool listed_file(const FILINFO *f)
{
    return !(f->fattrib & (AM_DIR | AM_HID)) && ext_of(f->fname);
}

bool cards_name(uint32_t i, char *out, size_t size)
{
    FILINFO info;

    if (i >= cards_count())
        return false;
    uint32_t slot = mem->e[i].slot, at = slot / EVERY * EVERY;
    DIR d = l.dir;

    d.dptr = l.mark[slot / EVERY].dptr;
    d.clust = l.mark[slot / EVERY].clust;
    d.sect = l.mark[slot / EVERY].sect;
    d.dir = l.mark[slot / EVERY].dir;

    while (f_readdir(&d, &info) == FR_OK && info.fname[0]) {
        if (!listed_file(&info))
            continue;
        if (at++ == slot) {
            ok_snprintf(out, size, "%.*s", (int)(size - 1), info.fname);
            return true;
        }
    }
    return false;
}

static uint32_t le16(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8;
}

/* Where the entry f_readdir has just passed is: its first cluster saves a search of the folder.
 * before: the folder as it was in front of the call. */
static bool entry_of(const DIR *before, const DIR *after, uint8_t e[32])
{
    uint32_t at = after->sect ? after->dptr - 32 : after->dptr; /* at the end it is not moved on */
    uint32_t page = at / DRIVE_SECTOR_SIZE;
    LBA_t sect = after->sect && after->dptr / DRIVE_SECTOR_SIZE == page ? after->sect
                 : before->sect && before->dptr / DRIVE_SECTOR_SIZE == page ? before->sect : 0;

    return sect && drive_peek((uint32_t)sect, at % DRIVE_SECTOR_SIZE, e, 32);
}

/* the first bytes of a file; where its entry is not at hand, it is opened by name */
static uint32_t read_head(const DIR *before, const DIR *after, const FILINFO *info, uint8_t *buf, uint32_t most,
                          bool *searched)
{
    const FATFS *fs = volume_fs();
    uint32_t n = info->fsize < most ? (uint32_t)info->fsize : most;
    uint8_t e[32];

    if (!n)
        return 0;
    if (entry_of(before, after, e) && (le16(e + 28) | le16(e + 30) << 16) == info->fsize) {
        uint32_t c = le16(e + 26) | (fs->fs_type == FS_FAT32 ? le16(e + 20) << 16 : 0);
        if (c >= 2 && c < fs->n_fatent)
            return drive_peek((uint32_t)fs->database + (c - 2) * fs->csize, 0, buf, n) ? n : 0;
    }
    char path[PATH];
    UINT got = 0;
    *searched = true;
    path_of(path, info->fname);
    if (f_open(&fil, path, FA_READ) != FR_OK)
        return 0;
    f_read(&fil, buf, n, &got);
    f_close(&fil);
    return got;
}

static void key_of(const char *name, uint32_t depth, uint8_t key[KEY])
{
    size_t n = strlen(name);

    for (uint32_t i = 0; i < KEY; i++)
        key[i] = depth + i < n ? (uint8_t)lower((uint8_t)name[depth + i]) : 0;
}

static int order(const entry_t *a, const entry_t *b)
{
    if (a->group != b->group)
        return a->group < b->group ? -1 : 1;
    int c = memcmp(a->key, b->key, KEY);
    return c ? c : (int)a->slot - (int)b->slot;
}

static void sift(uint32_t i, uint32_t n)
{
    entry_t x = mem->e[i];

    for (uint32_t c; (c = 2 * i + 1) < n; i = c) {
        if (c + 1 < n && order(&mem->e[c], &mem->e[c + 1]) < 0)
            c++;
        if (order(&x, &mem->e[c]) >= 0)
            break;
        mem->e[i] = mem->e[c];
    }
    mem->e[i] = x;
}

static void scan_done(const char *why)
{
    l.state = L_NONE;
    l.error = why;
    l.listed = !why;
    l.stamp++;
    if (why)
        l.count = 0;
}

/* sorts, numbers the groups of equal names; a further walk if any are left */
static void settle_order(void)
{
    uint32_t n = l.count;
    bool tied = false;

    for (uint32_t i = n / 2; i--;)
        sift(i, n);
    for (uint32_t end = n; end-- > 1;) {
        entry_t x = mem->e[0];
        mem->e[0] = mem->e[end];
        mem->e[end] = x;
        sift(0, end);
    }
    uint32_t first = 0;
    uint16_t was = 0;
    for (uint32_t i = 0; i < n; i++) {
        bool equal = i && mem->e[i].group == was && !memcmp(mem->e[i].key, mem->e[first].key, KEY);
        was = mem->e[i].group;
        if (!equal)
            first = i;
        else if (mem->e[i].key[KEY - 1])
            tied = true;
        mem->e[i].group = (uint16_t)first;
    }
    l.depth += KEY;
    if (tied && l.depth <= CARDS_FILE_MAX) {
        if (f_opendir(&l.dir, FOLDER) != FR_OK) {
            scan_done(T("drive error"));
            return;
        }
        l.state = L_REFINE;
        l.seen = 0;
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (l.want >= 0 && mem->e[i].slot == l.want)
            l.found = (int32_t)i;
    }
    scan_done(NULL);
}

static void scan_step(void)
{
    uint8_t head[CHUNK];
    FILINFO info;

    if (l.state == L_START) {
        if (!volume_mount()) {
            scan_done(T("drive not readable"));
            return;
        }
        mem = work_take(WORK_LIST);
        l.volume = volume_generation();
        l.writes = app_write_count();
        l.count = l.seen = l.depth = 0;
        l.more = false;
        FRESULT r = f_opendir(&l.dir, FOLDER);
        if (r == FR_NO_PATH)
            scan_done(NULL);
        else if (r != FR_OK)
            scan_done(T("drive not readable"));
        else
            l.state = L_WALK;
        return;
    }
    if (!work_mine(WORK_LIST) || l.volume != volume_generation() || l.writes != app_write_count()) {
        l.state = L_START; /* the drive changed under it, or its memory */
        return;
    }
    bool searched = false, walk = l.state == L_WALK;
    uint32_t most = walk ? PER_STEP : 3 * PER_STEP; /* a further walk reads no files */
    for (uint32_t n = 0; n < most && !searched; n++) { /* a search takes a step's time */
        if (!walk && l.seen >= l.count) {
            settle_order();
            return;
        }
        if (walk && l.seen % EVERY == 0 && l.seen < CARDS_MOST) {
            uint32_t m = l.seen / EVERY;
            l.mark[m].dptr = l.dir.dptr;
            l.mark[m].clust = l.dir.clust;
            l.mark[m].sect = l.dir.sect;
            l.mark[m].dir = l.dir.dir;
        }
        DIR before = l.dir;
        if (f_readdir(&l.dir, &info) != FR_OK) {
            scan_done(T("drive error"));
            return;
        }
        if (!info.fname[0]) {
            settle_order();
            return;
        }
        if (!listed_file(&info))
            continue;
        uint32_t slot = l.seen++;
        if (walk) {
            if (slot >= CARDS_MOST) {
                l.more = true;
                settle_order();
                return;
            }
            entry_t *e = &mem->e[l.count++];
            e->slot = (uint16_t)slot;
            e->group = 0;
            key_of(info.fname, 0, e->key);
            uint32_t got = read_head(&before, &l.dir, &info, head, sizeof head, &searched);
            e->kind = (uint8_t)cardfile_peek(head, got, format_of(info.fname));
            if (l.focus && l.focus[0] && same_text(info.fname, l.focus))
                l.want = (int32_t)slot;
        } else {
            for (uint32_t i = 0; i < l.count; i++) {
                if (mem->e[i].slot == slot) {
                    key_of(info.fname, l.depth, mem->e[i].key);
                    break;
                }
            }
        }
    }
}

/* ---- both ---- */

void cards_init(void)
{
    memset(&j, 0, sizeof j);
    l.state = L_NONE;
    l.listed = l.more = false;
    l.count = 0;
    l.focus = NULL;
    l.error = NULL;
    saved = false;
    copy_error = NULL;
    copied = load_waits = false;
}

void cards_step(uint32_t now)
{
    if (load_waits)
        waiting_load();
    if (j.phase != P_NONE) {
        cm_card_aside(cards_writing()); /* a save has its own copy; an erase takes long */
        op_step(now);
        cm_card_aside(false);
    } else if (l.state != L_NONE && !app_running(RUN_JOB | RUN_UPDATE))
        scan_step();
}
