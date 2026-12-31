/* SPDX-License-Identifier: MIT */
/* The pages edit, edit_value and edit_access (docs/CARD.md). Only the copy in memory changes. */
#include <stdio.h>
#include <string.h>

#include "card.h"
#include "edit.h"
#include "lf_id.h"
#include "memcard.h"
#include "mfc.h"
#include "ntag.h"
#include "plat.h"
#include "reading.h"
#include "settings.h"
#include "text.h"
#include "ui_int.h"

#define DIGITS  32u
#define UNSET   0xFFu
#define TEXT_Y  (HEADER + 40)
#define OWN_Y   (HEADER + 108) /* the own password: below what it is for */
#define CURSOR_H 3

typedef enum {
    F_UID, F_BLOCK, F_PAGE, F_KEY_A, F_KEY_B, F_ACCESS,
    F_ID, F_DECIMAL, F_FACILITY, F_NUMBER, F_PERIODS,
    F_COUNTRY, F_NATIONAL, F_ANIMAL, F_HID, F_LENGTH, F_RATE, F_WORD, F_NEW,
    F_OWN /* not of the card: the T5577 password of the settings */
} field_t;

static ui_list_pos_t pos;

static struct {
    field_t field;
    uint32_t index; /* block or sector */
    uint8_t digit[DIGITS];
    uint32_t n, cursor, base;
    uint8_t cond[4];
    bool confirm; /* OK again: the access bits are final */
    const char *error;
} v;

/* ---- what the card holds ---- */

/* row i of the list */
static field_t field_of(const card_t *c, uint32_t i, uint32_t *index)
{
    *index = 0;
    if (c->kind == CARD_NONE) {
        *index = i;
        return F_NEW;
    }
    if (c->kind == CARD_EM4100 || c->kind == CARD_NSC)
        return (field_t)(F_ID + i);
    if (c->kind == CARD_FDXB)
        return (field_t)(F_COUNTRY + i);
    if (card_is_id(c)) {
        if (i < 2)
            return (field_t)(F_LENGTH + i);
        *index = i - 2;
        return F_WORD;
    }
    if (c->kind == CARD_ULTRALIGHT) { /* the UID, then the pages */
        *index = i ? i - 1 : 0;
        return i ? F_PAGE : F_UID;
    }
    if (c->kind == CARD_HID)
        return i == 0 ? F_HID : i == 1 ? F_FACILITY : F_NUMBER;
    if (i == 0)
        return F_UID;
    i--;
    uint32_t s = 0, rows;
    while (i >= (rows = mfc_blocks(s) + 3)) {
        i -= rows;
        s++;
    }
    uint32_t n = mfc_blocks(s);
    if (i < n) {
        *index = mfc_first_block(s) + i;
        return F_BLOCK;
    }
    *index = s;
    return (field_t)(F_KEY_A + (i - n));
}

static uint32_t count(void)
{
    const card_t *c = memcard();

    switch (c->kind) {
    case CARD_NONE:
        return NEW_KINDS;
    case CARD_EM4100:
        return F_PERIODS - F_ID + 1;
    case CARD_NSC:
        return 1;
    case CARD_FDXB:
        return F_ANIMAL - F_COUNTRY + 1;
    case CARD_SID:
    case CARD_GID:
        return 2 + lfid_words(c);
    case CARD_HID:
        return hid_is_26(c->hid) ? 3 : 1; /* facility and number */
    case CARD_CLASSIC: {
        uint32_t n = 1;
        for (uint32_t s = 0; s < mfc_types[c->type].sectors; s++)
            n += mfc_blocks(s) + 3;
        return n;
    }
    case CARD_OTHER:
        return 1;
    case CARD_ULTRALIGHT:
        return 1u + c->nt.pages;
    default:
        return 0; /* only the UID was seen */
    }
}

static uint32_t trailer_block(uint32_t s)
{
    return mfc_first_block(s) + mfc_blocks(s) - 1;
}

/* the bytes of a field and which of them are known; returns how many it has */
static uint32_t bytes_of(const card_t *c, field_t f, uint32_t index, uint8_t out[16], bool known[16])
{
    uint32_t n = 0, at = 0;

    for (uint32_t i = 0; i < 16; i++)
        known[i] = true;
    switch (f) {
    case F_UID:
        n = c->id.uid_len;
        memcpy(out, c->id.uid, n);
        break;
    case F_ID:
        n = EM4100_ID;
        memcpy(out, c->em_id, n);
        break;
    case F_BLOCK:
        n = 16;
        at = index * 16;
        break;
    case F_WORD:
        for (n = 0; n < 4; n++)
            out[n] = (uint8_t)(c->t55[T55_PAGE0 + 1 + index] >> (24 - 8 * n));
        return n;
    case F_PAGE:
        n = 4;
        at = index * 4;
        break;
    default: /* a key */
        n = 6;
        at = trailer_block(index) * 16 + (f == F_KEY_B ? 10 : 0);
        if (c->found[index] >> (f == F_KEY_B) & 1) {
            memcpy(out, c->key[index][f == F_KEY_B], 6);
            return n;
        }
    }
    if (f == F_BLOCK || f == F_PAGE || f == F_KEY_A || f == F_KEY_B) {
        for (uint32_t i = 0; i < n; i++) {
            known[i] = card_byte_known(c, at + i);
            out[i] = c->data[at + i];
        }
    }
    return n;
}

static uint64_t number_of(const card_t *c, field_t f)
{
    switch (f) {
    case F_COUNTRY:
        return c->fdx_country;
    case F_NATIONAL:
        return c->fdx_number;
    case F_ANIMAL:
        return c->fdx_animal;
    case F_DECIMAL:
        return card_em_decimal(c);
    case F_HID:
        return c->hid;
    case F_FACILITY:
        return c->kind == CARD_HID ? hid_facility(c->hid) : c->em_id[2];
    case F_NUMBER:
        return c->kind == CARD_HID ? hid_number(c->hid) : card_em_number(c);
    default:
        return c->periods;
    }
}

static void name_of(field_t f, uint32_t index, char *out, size_t size)
{
    TEXTS static const char names[][TEXT_ROW(9)] = {"UID", "Block", "Page", "key A", "key B", "access", "ID",
                                        "Decimal", "Facility", "Number", "Periods",
                                        "Country", "Number", "Animal", "Bits", "Bytes", "Periods", "Block"};
    TEXTS static const char kinds[NEW_KINDS][TEXT_ROW(11)] = {"Mifare 1K", "Mifare 4K", "EM4100", "HID 26 bit", "FDX-B",
                                                "SID", "GID", "NSC"};

    if (f == F_NEW)
        ok_snprintf(out, size, "%s", kinds[index]);
    else if (f == F_BLOCK)
        ok_snprintf(out, size, T("Block %u"), (unsigned)index);
    else if (f == F_WORD)
        ok_snprintf(out, size, T("Block %u"), (unsigned)index + 1);
    else if (f == F_PAGE)
        ok_snprintf(out, size, T("Page %u"), (unsigned)index);
    else if (f == F_KEY_A || f == F_KEY_B || f == F_ACCESS)
        ok_snprintf(out, size, "%u %s", (unsigned)index, names[f]);
    else
        ok_snprintf(out, size, "%s", names[f]);
}

/* the conditions of a sector; false: unknown, or they contradict */
static bool conditions(const card_t *c, uint32_t s, uint8_t cond[4])
{
    uint32_t at = trailer_block(s) * 16 + 6;

    return card_byte_known(c, at) && card_byte_known(c, at + 1) && card_byte_known(c, at + 2) &&
           mfc_access(c->data + at, cond);
}

/* ---- the list ---- */

static void row(uint32_t i, char *text, size_t text_size, char *value, size_t value_size)
{
    const card_t *c = memcard();
    uint32_t index;
    field_t f = field_of(c, i, &index);
    uint8_t b[16], cond[4];
    bool known[16];

    name_of(f, index, text, text_size);
    if (f == F_NEW) {
        return;
    } else if (f == F_LENGTH) {
        ok_snprintf(value, value_size, "%u", (unsigned)(4 * lfid_words(c)));
    } else if (f == F_RATE) {
        ok_snprintf(value, value_size, "%u", c->periods);
    } else if (f == F_ACCESS) {
        if (conditions(c, index, cond))
            ok_snprintf(value, value_size, "%u %u %u %u", cond[0], cond[1], cond[2], cond[3]);
        else
            ok_snprintf(value, value_size, T("unknown"));
    } else if (f == F_HID) {
        char bits[HID_DIGITS + 1];
        hid_hex(bits, c->hid);
        ok_snprintf(value, value_size, "%s", bits);
    } else if (f == F_NATIONAL) {
        char digits[FDXB_DIGITS + 1];
        card_fdxb_digits(digits, c->fdx_number);
        ok_snprintf(value, value_size, "%s", digits);
    } else if (f == F_COUNTRY) {
        ok_snprintf(value, value_size, "%03u", c->fdx_country);
    } else if (f == F_ANIMAL) {
        ok_snprintf(value, value_size, "%s", c->fdx_animal ? T("yes") : "no");
    } else if (f >= F_DECIMAL && f != F_WORD) {
        ok_snprintf(value, value_size, "%lu", (unsigned long)number_of(c, f));
    } else {
        uint32_t n = bytes_of(c, f, index, b, known), o = 0, shown = n > 8 ? 4 : n; /* a block: its start */
        for (uint32_t k = 0; k < shown; k++) {
            if (known[k])
                card_hex(value + o, b + k, 1, 0);
            else
                memcpy(value + o, "??", 3);
            o += 2;
        }
        if (shown < n && o + 3 <= value_size)
            memcpy(value + o, "..", 3);
    }
}

static const char *title(void)
{
    return memcard()->kind == CARD_NONE ? T("New card") : T("Edit");
}

static const char *note(void)
{
    return memcard()->kind == CARD_T5577 ? T("A T5577 cannot be edited yet.") : T("Read the card first.");
}

const ui_list_t ui_edit_list = {.count = count, .row = row, .pos = &pos, .value_w = 130,
                                .note = note, .title = title};

/* ---- entering a value ---- */

static void open_value(field_t f, uint32_t index)
{
    const card_t *c = memcard();

    v.field = f;
    v.index = index;
    v.cursor = 0;
    v.confirm = false;
    v.error = NULL;
    if (f == F_DECIMAL || f == F_FACILITY || f == F_NUMBER || f == F_COUNTRY || f == F_NATIONAL) {
        uint64_t value = number_of(c, f);
        v.base = 10;
        v.n = f == F_DECIMAL ? 10 : f == F_FACILITY || f == F_COUNTRY ? 3 : f == F_NATIONAL ? FDXB_DIGITS : 5;
        for (uint32_t i = v.n; i--; value /= 10)
            v.digit[i] = (uint8_t)(value % 10);
    } else if (f == F_HID) {
        v.base = 16;
        v.n = HID_DIGITS;
        for (uint32_t i = 0; i < HID_DIGITS; i++)
            v.digit[i] = (uint8_t)(c->hid >> (4 * (HID_DIGITS - 1 - i)) & 15);
    } else if (f == F_ANIMAL) {
        v.base = 2; /* no, yes */
        v.n = 1;
        v.digit[0] = c->fdx_animal;
    } else if (f == F_PERIODS) {
        v.base = 3; /* 16, 32, 64 */
        v.n = 1;
        v.digit[0] = c->periods == 16 ? 0 : c->periods == 32 ? 1 : 2;
    } else if (f == F_LENGTH) {
        v.base = LFID_WORDS; /* 4 to 28 bytes */
        v.n = 1;
        v.digit[0] = (uint8_t)(lfid_words(c) - 1);
    } else if (f == F_RATE) {
        v.base = 4;
        v.n = 1;
        v.digit[0] = c->periods == 32 ? 0 : c->periods == 40 ? 1 : c->periods == 50 ? 2 : 3;
    } else {
        uint8_t b[16];
        bool known[16];
        uint32_t n = bytes_of(c, f, index, b, known);
        v.base = 16;
        v.n = 2 * n;
        for (uint32_t i = 0; i < n; i++) {
            v.digit[2 * i] = known[i] ? b[i] >> 4 : UNSET;
            v.digit[2 * i + 1] = known[i] ? b[i] & 15 : UNSET;
        }
    }
    if (c->kind == CARD_ULTRALIGHT) /* said at once: seen, not edited */
        v.error = f == F_UID ? T("the UID is not changed") : nt_fixed(c, index);
    ui_go("edit_value");
}

static void open_access(uint32_t sector)
{
    static const uint8_t transport[4] = {0, 0, 0, 1};

    v.field = F_ACCESS;
    v.index = sector;
    v.cursor = 0;
    v.confirm = false;
    v.error = NULL;
    if (!conditions(memcard(), sector, v.cond))
        memcpy(v.cond, transport, sizeof v.cond);
    ui_go("edit_access");
}

static const uint8_t rates[4] = {32, 40, 50, 64}; /* of SID and GID */

/* into the card; NULL when done */
static const char *apply(card_t *c, bool ok)
{
    uint8_t b[16];
    uint64_t value = 0;

    if (v.field == F_ACCESS)
        return edit_access(c, v.index, v.cond, ok);
    if (c->kind == CARD_ULTRALIGHT && v.field == F_UID)
        return T("the UID is not changed");
    for (uint32_t i = 0; i < v.n; i++) {
        if (v.digit[i] == UNSET)
            return T("all digits are needed");
        value = value * v.base + v.digit[i];
    }
    for (uint32_t i = 0; v.base == 16 && v.field != F_HID && i < v.n / 2; i++)
        b[i] = (uint8_t)(v.digit[2 * i] << 4 | v.digit[2 * i + 1]);
    switch (v.field) {
    case F_UID:
        return edit_uid(c, b, v.n / 2);
    case F_BLOCK:
        return edit_block(c, v.index, b, ok);
    case F_PAGE:
        return nt_edit_page(c, v.index, b);
    case F_KEY_A:
    case F_KEY_B:
        return edit_key(c, v.index, v.field == F_KEY_B, b);
    case F_ID:
        return edit_id(c, b);
    case F_DECIMAL:
        return value > 0xFFFFFFFFu ? T("at most 4294967295") : edit_decimal(c, (uint32_t)value);
    case F_HID:
        return edit_hid(c, value);
    case F_FACILITY:
        if (c->kind == CARD_HID)
            return edit_hid_facility(c, (uint32_t)value);
        return edit_number(c, (uint32_t)value, card_em_number(c));
    case F_NUMBER:
        if (c->kind == CARD_HID)
            return edit_hid_number(c, (uint32_t)value);
        return edit_number(c, c->em_id[2], (uint32_t)value);
    case F_COUNTRY:
        return edit_country(c, (uint32_t)value);
    case F_NATIONAL:
        return edit_national(c, value);
    case F_ANIMAL:
        return edit_animal(c, value != 0);
    case F_LENGTH:
        return lfid_set_length(c, 4u * (v.digit[0] + 1u));
    case F_RATE:
        return lfid_set_periods(c, rates[v.digit[0]]);
    case F_WORD:
        return lfid_set_word(c, v.index, (uint32_t)value);
    default:
        return edit_periods(c, 16u << v.digit[0]);
    }
}

static void accept(void)
{
    const char *why = apply(memcard_writable(), v.confirm);

    v.confirm = why == edit_final;
    v.error = v.confirm ? NULL : why;
    if (!why) {
        memcard_edited();
        ui_go("edit");
    }
}

/* one of a few values, not digits */
static bool is_choice(void)
{
    return v.field == F_PERIODS || v.field == F_ANIMAL || v.field == F_LENGTH || v.field == F_RATE;
}

/* the page of the value being entered was opened from */
static const char *back(void)
{
    return v.field == F_OWN ? "settings" : "edit";
}

static void open_own(void)
{
    uint32_t own;

    settings_own(&own);
    v.field = F_OWN;
    v.base = 16;
    v.n = 8;
    v.cursor = 0;
    v.confirm = false;
    v.error = NULL;
    for (uint32_t i = 0; i < 8; i++)
        v.digit[i] = (uint8_t)(own >> (28 - 4 * i) & 15);
}

static void accept_own(void)
{
    uint32_t own = 0;

    for (uint32_t i = 0; i < 8; i++)
        own = own << 4 | v.digit[i];
    settings_set_own(own, plat_millis());
    ui_go("settings");
}

void ui_value_key(ok_key_t k)
{
    if (k == K_BACK) {
        ui_go(back());
        return;
    }
    if (k == K_OK) {
        if (v.field == F_OWN)
            accept_own();
        else
            accept();
        return;
    }
    v.confirm = false;
    v.error = NULL;
    if (k == K_LEFT) {
        v.cursor = (v.cursor + v.n - 1) % v.n;
    } else if (k == K_RIGHT) {
        v.cursor = (v.cursor + 1) % v.n;
    } else if (k == K_UP || k == K_DOWN) {
        uint32_t d = v.digit[v.cursor];
        if (d == UNSET)
            d = k == K_UP ? 0 : v.base - 1;
        else
            d = (d + (k == K_UP ? 1 : v.base - 1)) % v.base;
        v.digit[v.cursor] = (uint8_t)d;
    } else if (k == K_C && !is_choice()) {
        v.digit[v.cursor] = 0;
    }
}

void ui_access_key(ok_key_t k)
{
    if (k == K_BACK) {
        ui_go("edit");
        return;
    }
    if (k == K_OK) {
        accept();
        return;
    }
    v.confirm = false;
    v.error = NULL;
    if (k == K_UP)
        v.cursor = (v.cursor + 3) % 4;
    else if (k == K_DOWN)
        v.cursor = (v.cursor + 1) % 4;
    else if (k == K_LEFT)
        v.cond[v.cursor] = (v.cond[v.cursor] + 7) % 8;
    else if (k == K_RIGHT)
        v.cond[v.cursor] = (v.cond[v.cursor] + 1) % 8;
}

void ui_edit_key(ok_key_t k)
{
    const card_t *c = memcard();

    if (k == K_BACK) {
        ui_go("card");
    } else if (k == K_UP || k == K_DOWN) {
        ui_list_move(&ui_edit_list, k);
    } else if (k == K_OK && pos.focus < count()) {
        uint32_t index;
        field_t f = field_of(c, pos.focus, &index);
        if (f == F_NEW) {
            memcard_new();
            edit_new(memcard_writable(), (edit_new_t)index);
            pos = (ui_list_pos_t){0, 0};
        } else if (f == F_ACCESS) {
            open_access(index);
        } else {
            open_value(f, index);
        }
    }
}

void ui_edit_init(void)
{
    pos = (ui_list_pos_t){0, 0};
    memset(&v, 0, sizeof v);
    v.n = 1;
    v.base = 16;
}

void ui_edit_opened(const char *from, const char *id)
{
    if (!strcmp(id, "edit") && strcmp(from, "edit_value") != 0 && strcmp(from, "edit_access") != 0)
        pos = (ui_list_pos_t){0, 0};
    /* opened by name: something to show */
    if (!strcmp(id, "edit_value") && strcmp(from, "edit") != 0)
        v.field = F_NEW;
    if (!strcmp(id, "password"))
        open_own();
    if (!strcmp(id, "edit_access") && strcmp(from, "edit") != 0)
        v.field = F_NEW;
}

/* ---- the widgets of edit_value and edit_access ---- */

static lv_obj_t *title_label, *about_label, *value_label, *cursor, *more_label, *hint_label;

static void build(lv_obj_t *box)
{
    title_label = ui_label(box, &font_16, BRASS, MARGIN, HEADER + 10, WIDE, LV_TEXT_ALIGN_LEFT);
    about_label = ui_label(box, &font_16, TEXT, MARGIN, HEADER + 40, WIDE, LV_TEXT_ALIGN_LEFT);
    cursor = lv_obj_create(box);
    ui_bare(cursor);
    lv_obj_set_style_bg_color(cursor, lv_color_hex(BRASS), 0);
    lv_obj_set_style_bg_opa(cursor, LV_OPA_COVER, 0);
    value_label = ui_label(box, &font_16, TEXT, MARGIN, TEXT_Y, WIDE, LV_TEXT_ALIGN_LEFT);
    more_label = ui_label(box, &font_14, TEXT, MARGIN, 156, WIDE, LV_TEXT_ALIGN_LEFT);
    hint_label = ui_label(box, &font_14, BRASS, MARGIN, 280, WIDE, LV_TEXT_ALIGN_CENTER);
}

/* bytes; the 11 digits of HID are one number */
static bool paired(void)
{
    return v.base == 16 && v.field != F_HID;
}

/* digit i is at this character: hex in pairs, four pairs a line */
static uint32_t place(uint32_t i)
{
    return paired() ? i / 8 * 12 + i % 8 / 2 * 3 + i % 2 : i;
}

static void digits_text(char *out)
{
    uint32_t o = 0;

    for (uint32_t i = 0; i < v.n; i++) {
        if (i && paired() && !(i % 2))
            out[o++] = i % 8 ? ' ' : '\n';
        out[o++] = v.digit[i] == UNSET ? '-' : "0123456789ABCDEF"[v.digit[i]];
    }
    out[o] = 0;
}

static void value_refresh(const page_t *p)
{
    const card_t *c = memcard();
    char title_text[32] = "", digits[64] = "", more[128] = "";
    bool open = v.field == F_OWN || (v.field != F_NEW && c->kind != CARD_NONE);

    (void)p;
    if (open) {
        if (v.field == F_OWN)
            ok_snprintf(title_text, sizeof title_text, T("Own password"));
        else
            name_of(v.field, v.index, title_text, sizeof title_text);
        if (v.field == F_PERIODS)
            ok_snprintf(digits, sizeof digits, "%u", 16u << v.digit[0]);
        else if (v.field == F_LENGTH)
            ok_snprintf(digits, sizeof digits, T("%u bytes"), 4u * (v.digit[0] + 1u));
        else if (v.field == F_RATE)
            ok_snprintf(digits, sizeof digits, "%u", rates[v.digit[0]]);
        else if (v.field == F_ANIMAL)
            ok_snprintf(digits, sizeof digits, "%s", v.digit[0] ? T("yes") : "no");
        else
            digits_text(digits);
    }
    if (!open) {
        ok_snprintf(more, sizeof more, T("Nothing to enter."));
    } else if (v.confirm) {
        ok_snprintf(more, sizeof more, T("The access bits could never\nbe changed again.\n\nOK again to do it."));
    } else if (v.error) {
        ok_snprintf(more, sizeof more, T("Refused:\n%s."), v.error);
    } else if (v.field == F_BLOCK) {
        char s[17];
        for (uint32_t i = 0; i < 16; i++) {
            uint32_t ch = v.digit[2 * i] == UNSET || v.digit[2 * i + 1] == UNSET
                              ? 0 : (uint32_t)v.digit[2 * i] << 4 | v.digit[2 * i + 1];
            s[i] = ch >= 0x20 && ch < 0x7F ? (char)ch : '.';
        }
        s[16] = 0;
        ok_snprintf(more, sizeof more, T("Text: %s"), s);
    } else if (v.field == F_UID && edit_has_uid_keys(c)) {
        ok_snprintf(more, sizeof more, T("Keys calculated from the\nold UID stay as they are."));
    }
    int32_t y = v.field == F_OWN ? OWN_Y : TEXT_Y;
    ui_set_text(title_label, title_text);
    ui_set_text(about_label, v.field == F_OWN ? T("With T5577 lock \"own\",\n"
                                                "WRITE locks tags with it.\n"
                                                "ERASE unlocks them too.") : "");
    lv_obj_set_y(value_label, y);
    ui_set_text(value_label, digits);
    ui_set_text(more_label, more);
    ui_set_text(hint_label, !open ? T("BACK") : is_choice() ? T("UP DOWN: value\nOK accept    BACK")
                                                                  : T("UP DOWN C: digit\nOK accept    BACK"));
    ui_show(cursor, open);
    if (!open)
        return;
    lv_obj_update_layout(value_label);

    lv_point_t at;
    uint32_t where = is_choice() ? 0 : place(v.cursor);
    int32_t w = lv_font_get_glyph_width(&font_16, (uint8_t)digits[where], 0);
    lv_label_get_letter_pos(value_label, where, &at);
    lv_obj_set_size(cursor, w < 8 ? 8 : w, CURSOR_H);
    lv_obj_set_pos(cursor, MARGIN + at.x, y + at.y + lv_font_get_line_height(&font_16));
}

/* the digit under the cursor in brackets */
static void value_texts(ui_print_t print)
{
    const char *s = lv_label_get_text(value_label);

    ui_say(print, "  ", lv_label_get_text(title_label));
    ui_say(print, "  ", lv_label_get_text(about_label));
    if (*s) {
        char line[80];
        uint32_t where = is_choice() ? 0 : place(v.cursor), n = (uint32_t)strlen(s);
        if (where < n) {
            ok_snprintf(line, sizeof line, "%.*s[%c]%s", (int)where, s, s[where], s + where + 1);
            ui_say(print, "* ", line);
        }
    }
    ui_say(print, "  ", lv_label_get_text(more_label));
    ui_say(print, "  ", lv_label_get_text(hint_label));
}

const ui_kind_t ui_value_kind = {build, value_refresh, value_texts};

static void access_refresh(const page_t *p)
{
    char title_text[32] = "", rows[128] = "", more[160] = "";
    bool open = v.field == F_ACCESS && memcard()->kind == CARD_CLASSIC;

    (void)p;
    if (open) {
        uint32_t first = mfc_first_block(v.index), size = (mfc_blocks(v.index) - 1) / 3;
        ok_snprintf(title_text, sizeof title_text, T("Sector %u access"), (unsigned)v.index);
        for (uint32_t g = 0, o = 0; g < 4; g++) {
            char name[20];
            if (g == 3)
                ok_snprintf(name, sizeof name, T("Trailer"));
            else if (size == 1)
                ok_snprintf(name, sizeof name, T("Block %u"), (unsigned)(first + g));
            else
                ok_snprintf(name, sizeof name, T("Blocks %u-%u"), (unsigned)(first + g * size),
                         (unsigned)(first + (g + 1) * size - 1));
            o += (uint32_t)ok_snprintf(rows + o, sizeof rows - o, "%s %s: %u %u %u\n", g == v.cursor ? ">" : "  ",
                                    name, v.cond[g] >> 2 & 1, v.cond[g] >> 1 & 1, v.cond[g] & 1);
        }
        if (v.confirm) {
            ok_snprintf(more, sizeof more, T("The access bits could never\nbe changed again.\n\nOK again to do it."));
        } else if (v.error) {
            ok_snprintf(more, sizeof more, T("Refused:\n%s."), v.error);
        } else {
            edit_words(v.cond[v.cursor], v.cursor == 3, more, sizeof more);
        }
    } else {
        ok_snprintf(more, sizeof more, T("Nothing to enter."));
    }
    ui_show(cursor, false);
    ui_set_text(title_label, title_text);
    ui_set_text(value_label, rows);
    ui_set_text(more_label, more);
    ui_set_text(hint_label, open ? T("LEFT RIGHT: condition\nOK accept    BACK") : T("BACK"));
}

static void access_texts(ui_print_t print)
{
    ui_say(print, "  ", lv_label_get_text(title_label));
    ui_say(print, "  ", lv_label_get_text(value_label));
    ui_say(print, "  ", lv_label_get_text(more_label));
    ui_say(print, "  ", lv_label_get_text(hint_label));
}

const ui_kind_t ui_access_kind = {build, access_refresh, access_texts};
