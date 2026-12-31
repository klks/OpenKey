/* SPDX-License-Identifier: MIT */
/* The card page, its menu, what a detect found, and the keys (docs/CARD.md). */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "lf_em.h"
#include "app.h"
#include "card.h"
#include "cards.h"
#include "felica.h"
#include "lf_id.h"
#include "memcard.h"
#include "mfc.h"
#include "ntag.h"
#include "reading.h"
#include "t5577.h"
#include "text.h"
#include "ui_int.h"

typedef enum { ASK_NONE, ASK_READ, ASK_OPEN } ask_t;
typedef enum { DO_SAVE, DO_REPLACE, DO_NEW_NAME, DO_KEYS, DO_RENAME, DO_DELETE, DO_AS_ID, DO_PHONE } action_id_t;
#define ACTIONS 6u

static ui_list_pos_t key_pos, menu_pos, found_pos;
static ask_t ask;
static int ask_entry;                     /* of the last detect, -1: any card */
static char pending[CARDS_FILE_MAX + 1];  /* to open once the user agrees */
static const char *refused, *open_refused, *note_line;
static bool from_saved;                   /* BACK leads there */
static bool reading_here;                 /* a READ of this page: it may turn into a detect */
static bool choosing;                     /* the menu asks: replace, or a new name */

TEXTS static const char where_names[WHERE_COUNT][TEXT_ROW(11)] = {"everywhere", "back", "front", "low freq."};

#ifdef __GNUC__
static void add(view_t *v, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#endif

static void add(view_t *v, const char *fmt, ...)
{
    size_t n = strlen(v->text);
    va_list ap;

    va_start(ap, fmt);
    ok_vsnprintf(v->text + n, sizeof v->text - n, fmt, ap);
    va_end(ap);
}

void ui_card_init(void)
{
    key_pos = menu_pos = found_pos = (ui_list_pos_t){0, 0};
    ask = ASK_NONE;
    refused = open_refused = note_line = NULL;
    from_saved = reading_here = choosing = false;
}

/* ---- starting a pass ---- */

/* the entry i of the last detect, or with -1 one pass for any card */
static void read_now(int i)
{
    ui_go("card");
    ask = ASK_NONE;
    note_line = NULL;
    open_refused = NULL;
    refused = i < 0 ? app_read(app_where()) : app_read_found((uint32_t)i);
    reading_here = !refused && i < 0;
}

/* a changed card is not thrown away without asking */
static void want_read(int i)
{
    if (memcard_changed()) {
        ui_go("card");
        ask = ASK_READ;
        ask_entry = i;
    } else {
        read_now(i);
    }
}

void ui_read(void)
{
    want_read(-1);
}

void ui_detect(void)
{
    ui_go("detect");
    found_pos = (ui_list_pos_t){0, 0};
    reading_here = false;
    refused = app_detect(app_where());
}

static void load(const char *file)
{
    ui_go("card");
    ask = ASK_NONE; /* it may be the same page: the question was answered */
    refused = NULL;
    note_line = NULL;
    open_refused = cards_load(file);
}

void ui_card_open(const char *file)
{
    from_saved = true;
    if (cards_unsaved()) {
        ok_snprintf(pending, sizeof pending, "%s", file);
        ui_go("card");
        ask = ASK_OPEN;
    } else {
        load(file);
    }
}

/* ---- the card ---- */

static void classic_fill(view_t *v, const card_t *c)
{
    unsigned sectors = mfc_types[c->type].sectors;
    char hex[3 * ISO_UID_MAX + 1];

    card_hex(hex, c->id.uid, c->id.uid_len, ' ');
    add(v, T("Mifare Classic %s%s\nUID %s\n"), mfc_types[c->type].name, card_plus_cpu(&c->id), hex);
    if (memcard_from_reader())
        add(v, T("Side: %s\n"), card_side_name(c->side));
    /* a key B that can be read is known too */
    unsigned long known = (unsigned long)(mfc_keys_found(c) + mfc_keys_readable(c));
    add(v, T("\nSectors read: %lu of %u\nKeys known: %lu of %u"), (unsigned long)mfc_sectors_read(c), sectors, known,
        2 * sectors);
    if (!known && !mfc_maker_sectors(c))
        add(v, T("\nFind keys on a PC: unit.py keys")); /* docs/KEYS.md */
    char list[MFC_LIST];
    mfc_gen1a_list(c, list);
    if (list[0])
        add(v, T("\nGen1a: read without keys\nSectors %s"), list);
    if (c->chip)
        add(v, T("\nChip: %s"), mfc_chip_names[c->chip]);
    if (mfc_maker_sectors(c)) {
        add(v, T("\nMaker's key read %lu sectors"), (unsigned long)mfc_maker_sectors(c));
        if (mfc_maker_unkeyed(c))
            add(v, T("\nKeys unknown: %lu sectors"), (unsigned long)mfc_maker_unkeyed(c));
    }
}

static void t55_fill(view_t *v, const card_t *c)
{
    uint32_t unread, used = card_t55_used(c, &unread);
    int set = t55_settings(c->t55[T55_PAGE0], c->t55_known >> T55_PAGE0 & 1, c->periods,
                            c->t55_known & T55_TERMINATOR);
    t55_made_t m;
    bool second = c->t55_known >> 1 & 1;

    add(v, "T5577\n");
    if (set < 0)
        add(v, T("Settings: unknown\n"));
    else
        add(v, "%s\n%08lX\n", set ? T("Factory settings") : T("Settings changed"), (unsigned long)c->t55[T55_PAGE0]);
    if (unread == 7)
        add(v, T("Data blocks: not read\n"));
    else
        add(v, T("Data blocks in use: %lu of 7\n"), (unsigned long)used);
    if (unread && unread < 7)
        add(v, T("%lu not read\n"), (unsigned long)unread);
    t55_made(c->t55[0], second ? c->t55[1] : 0, &m);
    add(v, T("\nMaker: %s\nMade: year ...%u, quarter %u\n"), t55_maker(m.maker), m.year, m.quarter);
    if (second)
        add(v, T("Lot %u, wafer %u, die %u"), m.lot, m.wafer, m.die);
    else
        add(v, T("Lot, wafer, die: not read"));
}

static void felica_fill(view_t *v, const card_t *c)
{
    const card_fel_t *f = &c->fel;
    char idm[2 * FEL_ID + 1], pmm[2 * FEL_ID + 1];

    card_hex(idm, f->idm, FEL_ID, 0);
    card_hex(pmm, f->pmm, FEL_ID, 0);
    add(v, "%s\nIDm %s\nPMm %s\n", fel_ic_name(c), idm, pmm);
    add(v, T("IC type %02X\n"), f->pmm[1]);
    if (memcard_from_reader())
        add(v, T("Side: %s\n"), card_side_name(c->side));
    add(v, T("System"));
    for (uint32_t i = 0; i < f->systems; i++)
        add(v, " %04X", f->sys[i]);
    if (f->ic != FEL_IC_LITE_S) {
        add(v, T("\nServices %u"), f->services);
        for (uint32_t i = 0; i < f->services && i < 4; i++)
            add(v, " %04X", card_fel_service(c, i).code);
        if (f->services > 4 || f->more)
            add(v, "..");
    }
    if (f->ic == FEL_IC_LITE_S)
        add(v, T("\nRead: %lu blocks"), (unsigned long)fel_blocks_read(c));
    else
        add(v, T("\nRead: %lu blocks, %lu services locked"), (unsigned long)fel_blocks_read(c),
            (unsigned long)fel_locked(c));
}

static void result_fill(view_t *v, const card_t *c)
{
    char hex[3 * ISO_UID_MAX + 1];

    switch (c->kind) {
    case CARD_CLASSIC:
        classic_fill(v, c);
        break;
    case CARD_T5577:
        t55_fill(v, c);
        break;
    case CARD_FELICA:
        felica_fill(v, c);
        break;
    case CARD_14443B:
        card_hex(hex, c->b.atqb + 1, ISO_B_PUPI, ' ');
        add(v, T("ISO 14443-B\nPUPI %s\n"), hex);
        if (memcard_from_reader())
            add(v, T("Side: %s\n"), card_side_name(c->side));
        card_hex(hex, c->b.atqb, 6, ' ');
        add(v, T("ATQB\n%s\n"), hex);
        card_hex(hex, c->b.atqb + 6, ISO_B_ATQB - 6, ' ');
        add(v, "%s", hex);
        if (c->b.has_number) {
            card_hex(hex, c->b.number, ISO_B_NUMBER, ' ');
            add(v, T("\nID card number\n%s"), hex);
        }
        break;
    case CARD_ULTRALIGHT: {
        size_t n = strlen(v->text);
        nt_text(c, memcard_from_reader(), v->text + n, sizeof v->text - n);
        break;
    }
    case CARD_EM4100:
        card_hex(hex, c->em_id, EM4100_ID, ' ');
        add(v, T("EM4100\nID %s\nDecimal %010lu\nNumber %03u,%05lu\n\n"), hex, (unsigned long)card_em_decimal(c),
            c->em_id[2], (unsigned long)card_em_number(c));
        if (c->khz_high) {
            if (c->khz_low != c->khz_high)
                add(v, T("Answers at %u to %u kHz, "), c->khz_low, c->khz_high);
            else
                add(v, T("Answers at %u kHz, "), c->khz_high);
            uint32_t from = lf_made_from(c->khz_low, c->khz_high);
            if (from == c->khz_high)
                add(v, T("probably made for %u kHz\n"), (unsigned)from);
            else
                add(v, T("made for %u to %u kHz\n"), (unsigned)from, c->khz_high);
        } else if (c->khz) {
            add(v, T("Carrier %u kHz\n"), c->khz);
        }
        add(v, T("%u periods per bit"), c->periods);
        break;
    case CARD_NSC: {
        const uint8_t *d = c->em_id;
        card_hex(hex, d, EM4100_ID, ' ');
        add(v, T("NSC\nID %s\n"), hex);
        add(v, T("Last 3 bytes %08lu\n"), (unsigned long)(card_em_decimal(c) & 0xFFFFFFu));
        add(v, T("Last 4 bytes %010lu\n"), (unsigned long)card_em_decimal(c));
        if (memcard_from_reader())
            add(v, T("Side: back"));
        break;
    }
    case CARD_FDXB: {
        char number[FDXB_DIGITS + 1];
        card_fdxb_digits(number, c->fdx_number);
        add(v, T("FDX-B\nCountry %03u\nNumber %s\nAnimal: %s"), c->fdx_country, number, c->fdx_animal ? T("yes") : "no");
        if (c->fdx_app)
            add(v, T("\nApplication: %06lX"), (unsigned long)c->fdx_app);
        break;
    }
    case CARD_SID:
    case CARD_GID: {
        uint8_t data[LFID_BYTES];
        uint32_t n = lfid_bytes(c, data);
        add(v, T("%s\n%lu bytes, %u periods per bit\n"), lfid_name(c->kind), (unsigned long)n, c->periods);
        for (uint32_t i = 0; i < n; i += 4) {
            char words[3 * 4];
            card_hex(words, data + i, 4, ' ');
            add(v, "%s%s", words, i % 8 || i + 4 >= n ? "\n" : "   ");
        }
        if (c->kind == CARD_GID)
            add(v, T("No start mark: the start\nbyte is chosen."));
        break;
    }
    case CARD_HID: {
        char bits[HID_DIGITS + 1];
        hid_hex(bits, c->hid);
        add(v, T("HID\n%s"), bits);
        if (hid_is_26(c->hid))
            add(v, T("\nFacility %u\nNumber %u"), (unsigned)hid_facility(c->hid), (unsigned)hid_number(c->hid));
        break;
    }
    default: {
        const char *name = c->kind == CARD_OTHER ? card_bare_name(&c->id) : NULL;
        if (name)
            add(v, "%s\n", name);
        card_hex(hex, c->id.uid, c->id.uid_len, ' ');
        add(v, T("UID %s\n"), hex);
        card_hex(hex, c->id.atqa, 2, ' ');
        add(v, T("ATQA %s\nSAK %02X\n"), hex, c->id.sak);
        if (memcard_from_reader())
            add(v, T("Side: %s\n"), card_side_name(c->side));
        add(v, "\n%s", card_uid_only(c)          ? T("Only the UID can be copied.")
                       : c->kind == CARD_OTHER ? T("Type not supported yet.")
                                               : T("Type not known."));
    }
    }
    if (reading_state() == READ_REMOVED)
        add(v, T("\nCard removed."));
    else if (reading_partial())
        add(v, T("\nStopped: not all read."));
}

/* what the last pass came to, if it brought no card */
static const char *pass_note(void)
{
    if (refused)
        return refused;
    if (note_line)
        return note_line;
    switch (reading_end()) {
    case END_NOTHING:
        return T("No card found.");
    case END_NOT_FOUND:
        return T("Card not found.");
    case END_BLANK:
        return T("125 kHz tag without a number, probably blank.");
    case END_UNKNOWN:
        return T("125 kHz tag, format unknown.");
    default:
        return NULL;
    }
}

void ui_card_fill(view_t *v)
{
    const card_t *c = memcard();
    const char *file = cards_file(), *why;
    char s[40];

    ok_snprintf(v->title, sizeof v->title, T("Card"));
    ok_snprintf(v->hint, sizeof v->hint, "< %s >\n", where_names[app_where()]);
    if (file) {
        ui_stem(file, s, sizeof s);
        ok_snprintf(v->title, sizeof v->title, "%.31s", s);
    }
    if (ask != ASK_NONE) {
        if (ask == ASK_READ) {
            add(v, T("The card in memory was\nchanged and is not saved.\n\nRead another one?"));
            ok_snprintf(v->hint, sizeof v->hint, T("OK read    BACK keep"));
        } else {
            ui_stem(pending, s, sizeof s);
            add(v, T("The card in memory is not\nsaved.\n\nOpen %s\nin its place?"), s);
            ok_snprintf(v->hint, sizeof v->hint, T("OK open    BACK keep"));
        }
    } else if (cards_busy() && cards_op() == CARDS_LOAD) {
        add(v, T("Opening..."));
        ok_snprintf(v->hint, sizeof v->hint, T("BACK"));
    } else if (open_refused || (cards_op() == CARDS_LOAD && cards_error())) {
        add(v, T("Cannot open:\n%s."), open_refused ? open_refused : cards_error());
        ok_snprintf(v->hint, sizeof v->hint, T("BACK"));
    } else if (reading_active()) {
        if (reading_state() == READ_READING) {
            char hex[3 * ISO_UID_MAX + 1];
            card_hex(hex, c->id.uid, c->id.uid_len, c->kind == CARD_FELICA ? 0 : ' ');
            if (c->kind == CARD_FELICA)
                add(v, T("Reading FeliCa\nIDm %s\n"), hex);
            else
                add(v, T("%s%s%s\nUID %s\n"), c->kind == CARD_CLASSIC ? T("Mifare Classic ") : T("Reading the card"),
                    c->kind == CARD_CLASSIC ? mfc_types[c->type].name : "",
                    c->kind == CARD_CLASSIC ? card_plus_cpu(&c->id) : "", hex);
            if (c->kind == CARD_ULTRALIGHT && c->nt.pages)
                add(v, "%s\n", nt_types[c->nt.type].name);
            if (reading_lost())
                add(v, T("\nPut the card back."));
            v->percent = (int)reading_percent();
        } else {
            add(v, T("Hold the card to the unit.\nLow freq.: back side only."));
        }
        ok_snprintf(v->hint, sizeof v->hint, T("BACK cancel"));
    } else {
        if (c->kind == CARD_NONE) {
            add(v, T("Press DETECT or READ.\nLow freq. tags: back side."));
            strncat(v->hint, "EDIT new    BACK", sizeof v->hint - strlen(v->hint) - 1);
        } else {
            result_fill(v, c);
            if (memcard_changed())
                add(v, T("\nchanged"));
            /* a T5577 cannot be edited */
            strncat(v->hint, c->kind == CARD_T5577 || c->kind == CARD_14443B || c->kind == CARD_FELICA ? "OK menu    BACK" : "OK menu    EDIT    BACK",
                    sizeof v->hint - strlen(v->hint) - 1);
        }
        if ((why = pass_note()) != NULL)
            add(v, "\n\n%s", why);
    }
    if (ask == ASK_NONE && !open_refused)
        ui_clone_card(v);
}

void ui_card_key(ok_key_t k)
{
    if (k == K_BACK) {
        if (reading_active()) {
            reading_cancel(); /* and stay */
            reading_here = false;
        } else if (ask != ASK_NONE) {
            bool opening = ask == ASK_OPEN;
            ask = ASK_NONE;
            if (opening)
                ui_go("saved");
        } else {
            cards_cancel();
            if (ui_clone_on()) {
                if (!ui_clone_back())
                    ui_go("home");
            } else if (from_saved) {
                ui_go("saved");
            } else {
                ui_back();
            }
        }
    } else if (ask != ASK_NONE) {
        if (k != K_OK || !ui_may_confirm(ASK_WAIT_MS))
            return;
        if (ask == ASK_READ)
            read_now(ask_entry);
        else
            load(pending);
    } else if (reading_active() || (cards_busy() && cards_op() == CARDS_LOAD)) {
        return;
    } else if (k == K_READ) {
        want_read(-1);
    } else if (k == K_DETECT) {
        ui_detect();
    } else if (k == K_LEFT || k == K_RIGHT) {
        app_set_where((read_where_t)((app_where() + (k == K_RIGHT ? 1 : WHERE_COUNT - 1)) % WHERE_COUNT));
    } else if (k == K_EDIT) {
        if (memcard()->kind == CARD_14443B)
            note_line = T("An ISO 14443-B card cannot be edited.");
        else if (memcard()->kind == CARD_FELICA)
            note_line = T("A FeliCa card cannot be edited.");
        else if (memcard()->kind == CARD_T5577)
            note_line = lfid_t55_can(memcard()) ? T("To edit: OK, As SID or GID.")
                                                     : T("A T5577 cannot be edited yet.");
        else
            ui_go("edit");
    } else if (k == K_OK && memcard()->kind != CARD_NONE) {
        open_refused = refused = NULL;
        ui_go("card_menu");
    } else if (k == K_WRITE) {
        ui_write();
        note_line = ui_write_note();
    } else if (k == K_SIMULATE) {
        ui_go("simulate");
    }
}

/* ---- its menu ---- */

static uint32_t actions(action_id_t out[ACTIONS])
{
    const card_t *c = memcard();
    uint32_t n = 0;

    if (choosing) {
        out[0] = DO_REPLACE;
        out[1] = DO_NEW_NAME;
        return 2;
    }
    if (cards_can_save() && cards_unsaved())
        out[n++] = DO_SAVE;
    if (c->kind == CARD_CLASSIC) {
        out[n++] = DO_KEYS;
        out[n++] = DO_PHONE;
    }
    if (lfid_t55_can(c))
        out[n++] = DO_AS_ID;
    if (cards_file()) {
        out[n++] = DO_RENAME;
        out[n++] = DO_DELETE;
    }
    return n;
}

static uint32_t menu_count(void)
{
    action_id_t a[ACTIONS];

    return actions(a);
}

static void menu_row(uint32_t i, char *text, size_t text_size, char *value, size_t value_size)
{
    TEXTS static const char names[][TEXT_ROW(19)] = {"Save", "Replace file", "New name", "Show keys", "Rename file",
                                        "Delete file", "As SID or GID",
                                        "To phone/wristband"};
    action_id_t a[ACTIONS];

    (void)value;
    (void)value_size;
    if (i < actions(a))
        ok_snprintf(text, text_size, "%s", names[a[i]]);
}

static const char *menu_note(void)
{
    if (memcard()->kind == CARD_14443B)
        return T("An ISO 14443-B card cannot be saved.");
    return T("Nothing to do with this card.");
}

const ui_list_t ui_card_menu_list = {.count = menu_count, .row = menu_row, .pos = &menu_pos, .note = menu_note};

void ui_card_menu_key(ok_key_t k)
{
    action_id_t a[ACTIONS];
    uint32_t n = actions(a);

    if (k == K_BACK) {
        if (choosing) {
            choosing = false;
            menu_pos = (ui_list_pos_t){0, 0};
        } else {
            ui_go("card");
        }
    } else if (k == K_UP || k == K_DOWN) {
        ui_list_move(&ui_card_menu_list, k);
    } else if (k == K_OK && menu_pos.focus < n && (!choosing || ui_may_confirm(ASK_WAIT_MS))) {
        switch (a[menu_pos.focus]) {
        case DO_SAVE:
            if (cards_file() && memcard_changed()) {
                choosing = true;
                ui_ask_now(); /* the first row overwrites */
                menu_pos = (ui_list_pos_t){0, 0};
                break;
            }
            ui_saved_save();
            break;
        case DO_NEW_NAME:
            ui_saved_save();
            break;
        case DO_REPLACE:
            ui_saved_replace();
            break;
        case DO_KEYS:
            ui_go("card_keys");
            break;
        case DO_PHONE:
            ui_phone_start();
            break;
        case DO_AS_ID:
            lfid_from_t55(memcard_writable());
            memcard_edited();
            ui_go("card");
            break;
        case DO_RENAME:
            ui_saved_rename(cards_file());
            break;
        default:
            ui_go("card_delete");
        }
    }
}

/* ---- what a detect found ---- */

static void found_row(uint32_t i, char *text, size_t text_size, char *value, size_t value_size)
{
    const read_found_t *f = reading_found(i);
    char type[24], id[2 * ISO_UID_MAX + 1];

    if (!f)
        return;
    reading_describe(f, type, sizeof type, id);
    if (f->kind == FOUND_T5577) {
        ok_snprintf(text, text_size, "T5577");
        ok_snprintf(value, value_size, "%s", card_side_name(f->side));
        return;
    }
    if (f->kind == FOUND_BLANK || f->kind == FOUND_UNKNOWN) {
        ok_snprintf(text, text_size, T("%s tag%s"), f->kind == FOUND_BLANK ? T("Blank") : T("Unknown"),
                 f->kind == FOUND_BLANK ? "?" : "");
        ok_snprintf(value, value_size, "%s", card_side_name(f->side));
        return;
    }
    /* the row is narrow: short type names */
    char *plus = strstr(type, " + "); /* "1K+CPU": the row is narrow */
    if (plus)
        memmove(plus + 1, plus + 3, strlen(plus + 3) + 1), *plus = '+';
    const char *t = !strncmp(type, "Mifare ", 7) ? type + 7 : !strcmp(type, "EM4100") ? "EM"
                    : !strcmp(type, "Ultralight") ? "UL" : f->kind == FOUND_14443B ? "14443B" : type;
    if (f->kind == FOUND_FDXB)
        ok_snprintf(text, text_size, "%s", id); /* no room for the type */
    else
        ok_snprintf(text, text_size, "%s %s", t, id);
    ok_snprintf(value, value_size, "%s", card_side_name(f->side));
}

static const char *found_note(void)
{
    if (refused)
        return refused;
    if (reading_active())
        return T("Hold the card to the unit.\nLow freq.: back side only.");
    if (reading_end() == END_CANCELLED)
        return T("Stopped.");
    return reading_end() == END_NOTHING ? T("No card found.") : T("Press DETECT.");
}

static const char *found_title(void)
{
    if (note_line)
        return note_line;
    return reading_active() ? T("Looking...") : T("Found");
}

static const char *found_guide(void)
{
    return note_line ? NULL : ui_clone_found();
}

const ui_list_t ui_found_list = {.count = reading_found_count, .row = found_row, .pos = &found_pos, .value_w = 46,
                                 .note = found_note, .title = found_title,
                                 .guide = found_guide};

void ui_detect_key(ok_key_t k)
{
    const read_found_t *f = reading_found(found_pos.focus);

    note_line = NULL;
    if (k == K_BACK) {
        if (reading_active())
            reading_cancel(); /* and stay */
        else
            ui_go("card");
    } else if (k == K_UP || k == K_DOWN) {
        ui_list_move(&ui_found_list, k);
    } else if (k == K_DETECT) {
        ui_detect();
    } else if ((k == K_OK || k == K_READ) && !reading_active()) {
        if (f && f->kind == FOUND_SEVERAL)
            note_line = T("Take one card away.");
        else if (f && (f->kind == FOUND_BLANK || f->kind == FOUND_UNKNOWN))
            read_now((int)found_pos.focus); /* the card in memory stays: nothing to ask */
        else if (f)
            want_read((int)found_pos.focus);
        else if (k == K_READ)
            want_read(-1);
    }
}

/* ---- the keys ---- */

static uint32_t count(void)
{
    const card_t *c = memcard();

    return c->kind == CARD_CLASSIC ? 2u * mfc_types[c->type].sectors : 0;
}

static void row(uint32_t i, char *text, size_t text_size, char *value, size_t value_size)
{
    const card_t *c = memcard();
    uint32_t s = i / 2, slot = i % 2;
    uint32_t trailer = (mfc_first_block(s) + mfc_blocks(s) - 1) * 16;
    char hex[13];

    ok_snprintf(text, text_size, "%u %c", (unsigned)s, slot ? 'B' : 'A');
    if (c->found[s] >> slot & 1) {
        card_hex(hex, c->key[s][slot], 6, 0);
        ok_snprintf(value, value_size, "%s", hex);
    } else if (slot && c->readable_b[s]) { /* data, not a key */
        card_hex(hex, c->data + trailer + 10, 6, 0);
        ok_snprintf(value, value_size, T("data %s"), hex);
    } else {
        ok_snprintf(value, value_size, T("unknown"));
    }
}

const ui_list_t ui_keys_list = {.count = count, .row = row, .pos = &key_pos, .value_w = 170};

void ui_keys_key(ok_key_t k)
{
    if (k == K_BACK)
        ui_go("card");
    else if (k == K_READ)
        ui_read();
    else if (k == K_UP || k == K_DOWN)
        ui_list_move(&ui_keys_list, k);
}

/* ---- pages and time ---- */

void ui_card_opened(const char *from, const char *id)
{
    if (!strcmp(id, "card")) {
        if (!strcmp(from, "home") || !strcmp(from, "settings"))
            from_saved = false;
        else if (!strcmp(from, "saved"))
            from_saved = true;
        ask = ASK_NONE;
    } else if (!strcmp(id, "card_menu")) {
        choosing = false;
        menu_pos = (ui_list_pos_t){0, 0};
    } else if (!strcmp(id, "card_keys")) {
        key_pos = (ui_list_pos_t){0, 0};
    }
    note_line = NULL;
}

bool ui_card_from_saved(void)
{
    return from_saved;
}

void ui_card_step(void)
{
    /* several cards answered a READ: they are listed */
    if (reading_here && !strcmp(ui_page(), "card") && reading_detecting()) {
        reading_here = false;
        found_pos = (ui_list_pos_t){0, 0};
        ui_go("detect");
    }
}
