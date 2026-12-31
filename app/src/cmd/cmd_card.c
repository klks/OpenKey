/* SPDX-License-Identifier: MIT */
#include "cmd_card.h"

#include <stdio.h>
#include <string.h>

#include "app.h"
#include "card.h"
#include "cards.h"
#include "cmd_int.h"
#include "edit.h"
#include "lf_id.h"
#include "memcard.h"
#include "ntag.h"
#include "reading.h"
#include "sim_lf.h"
#include "text.h"
#include "ui.h"

#define WORDS 8u

static const char *const where_names[WHERE_COUNT] = {"everywhere", "back", "front", "lf"};

static int where_of(const char *s)
{
    for (int w = 0; w < WHERE_COUNT; w++) {
        if (!strcmp(s, where_names[w]))
            return w;
    }
    return -1;
}

/* up to 12 digits */
static bool long_number(const char *s, uint64_t *out)
{
    size_t n = strlen(s);

    *out = 0;
    for (size_t i = 0; i < n && s[i] >= '0' && s[i] <= '9'; i++)
        *out = *out * 10 + (uint64_t)(s[i] - '0');
    return n && n <= FDXB_DIGITS && strspn(s, "0123456789") == n;
}

static void found(void (*print)(const char *))
{
    TEXTS static const char ends[][TEXT_ROW(10)] = {"none", "card", "found", "nothing", "not found", "cancelled",
                                       "blank", "unknown"};
    char s[64];

    print(reading_active() ? T("state looking") : T("state done"));
    ok_snprintf(s, sizeof s, T("pass %s"), ends[reading_end()]);
    print(s);
    for (uint32_t i = 0; i < reading_found_count(); i++) {
        const read_found_t *f = reading_found(i);
        char type[24], id[2 * ISO_UID_MAX + 1];
        reading_describe(f, type, sizeof type, id);
        ok_snprintf(s, sizeof s, "%lu %s%s%s %s", (unsigned long)(i + 1), type, *id ? " " : "", id,
                 card_side_name(f->side));
        print(s);
        if (f->kind == FOUND_FELICA) {
            char hex[2 * FEL_ID + 1];
            card_hex(hex, reading_found_fel()->pmm, FEL_ID, 0);
            ok_snprintf(s, sizeof s, "  pmm %s", hex);
            print(s);
        }
        if (f->kind == FOUND_14443B) {
            const iso_b_t *b = reading_found_b(f);
            char hex[2 * ISO_B_ATQB + 1];
            card_hex(hex, b->atqb, ISO_B_ATQB, 0);
            ok_snprintf(s, sizeof s, T("  atqb %s"), hex);
            print(s);
            if (b->has_number) {
                card_hex(hex, b->number, ISO_B_NUMBER, 0);
                ok_snprintf(s, sizeof s, T("  number %s"), hex);
                print(s);
            }
        }
    }
}

static const char *read_command(char *word[], uint32_t n)
{
    bool ok = n > 1 && !strcmp(word[n - 1], "ok");
    uint32_t entry = 0;
    int where = app_where();

    if (ok)
        n--;
    if (n > 2)
        return T("too many words");
    if (n == 2) {
        where = where_of(word[1]);
        if (where < 0 && (!cmd_number(word[1], READ_FOUND_MAX, &entry) || !entry))
            return T("read [everywhere|back|front|lf|number|stop]");
    }
    if (memcard_changed() && !ok)
        return T("the card in memory is changed and not saved: add ok");
    const char *why = entry ? app_read_found(entry - 1) : app_read((read_where_t)where);
    if (!why)
        ui_open("card");
    return why;
}

static const char *edit_command(char *word[], uint32_t n, bool *changed)
{
    bool ok = n > 1 && !strcmp(word[n - 1], "ok");
    uint8_t b[16], cond[4];
    uint32_t v = 0, s = 0;
    const char *what = n > 1 ? word[1] : "", *why = NULL;

    if (ok)
        n--;
    if (app_running(RUN_READ | RUN_WRITE | RUN_SIM))
        return T("busy");
    card_t *c = memcard_writable();
    if (!strcmp(what, "new")) {
        static const char *const kinds[NEW_KINDS] = {"1k", "4k", "em4100", "hid", "fdxb", "sid", "gid", "nsc"};
        uint32_t k = 0;
        while (n == 3 && k < NEW_KINDS && strcmp(word[2], kinds[k]) != 0)
            k++;
        if (n != 3 || k >= NEW_KINDS)
            return T("edit new 1k, 4k, em4100, hid, fdxb, sid, gid or nsc");
        if (cards_unsaved() && !ok)
            return T("the card in memory is not saved: add ok");
        memcard_new();
        edit_new(c, (edit_new_t)k);
        *changed = true;
        return NULL;
    }
    if (c->kind == CARD_NONE)
        return T("no card in memory");
    if (!strcmp(what, "as") && n == 3 && !strcmp(word[2], "id")) {
        if (!lfid_from_t55(c))
            return T("no SID or GID content");
        memcard_edited();
        *changed = true;
        return NULL;
    }
    if (c->kind == CARD_T5577)
        return T("a T5577 cannot be edited yet");
    if (c->kind == CARD_14443B)
        return T("an ISO 14443-B card cannot be edited");
    if (c->kind == CARD_FELICA)
        return T("a FeliCa card cannot be edited");
    if (c->kind == CARD_ULTRALIGHT && strcmp(what, "page") != 0)
        return T("only pages can be edited: edit page <n> <8 hex digits>");
    if (!strcmp(what, "page") && n == 4) {
        why = cmd_number(word[2], 255, &v) && cmd_hex(word[3], b, 4, 4) ? nt_edit_page(c, v, b) : T("bad value");
    } else if (!strcmp(what, "uid") && n == 3) {
        uint32_t len = cmd_hex(word[2], b, 0, ISO_UID_MAX);
        why = len ? edit_uid(c, b, len) : T("bad value");
    } else if (!strcmp(what, "block") && n == 4) {
        why = cmd_number(word[2], 255, &v) && cmd_hex(word[3], b, 16, 16) ? edit_block(c, v, b, ok) : T("bad value");
    } else if (!strcmp(what, "key") && n == 5) {
        bool a = !strcmp(word[3], "a");
        why = cmd_number(word[2], 39, &s) && (a || !strcmp(word[3], "b")) && cmd_hex(word[4], b, 6, 6)
                  ? edit_key(c, s, a ? 0 : 1, b) : T("bad value");
    } else if (!strcmp(what, "access") && n == 7) {
        bool good = cmd_number(word[2], 39, &s);
        for (uint32_t g = 0; g < 4; g++) {
            good = good && cmd_number(word[3 + g], 7, &v);
            cond[g] = (uint8_t)v;
        }
        why = good ? edit_access(c, s, cond, ok) : T("bad value");
    } else if (!strcmp(what, "id") && n == 3) {
        why = cmd_hex(word[2], b, EM4100_ID, EM4100_ID) ? edit_id(c, b) : T("bad value");
    } else if (!strcmp(what, "periods") && n == 3) {
        why = !cmd_number(word[2], 64, &v) ? T("bad value") : card_is_id(c) ? lfid_set_periods(c, v) : edit_periods(c, v);
    } else if (!strcmp(what, "length") && n == 3) {
        why = cmd_number(word[2], LFID_BYTES, &v) ? lfid_set_length(c, v) : T("bad value");
    } else if (!strcmp(what, "data") && n == 3) {
        uint8_t data[LFID_BYTES];
        uint32_t len = cmd_hex(word[2], data, 0, LFID_BYTES);
        why = len ? lfid_set_data(c, data, len) : T("bad value");
    } else if (!strcmp(what, "country") && n == 3) {
        why = cmd_number(word[2], FDXB_COUNTRY_MOST, &v) ? edit_country(c, v) : T("bad value");
    } else if (!strcmp(what, "hid") && n == 3) {
        uint64_t bits = 0;
        uint32_t i = 0;
        for (; i < HID_DIGITS && card_hex_digit(word[2][i]) >= 0; i++)
            bits = bits << 4 | (uint32_t)card_hex_digit(word[2][i]);
        why = i == HID_DIGITS && !word[2][i] ? edit_hid(c, bits) : T("bad value");
    } else if (!strcmp(what, "facility") && n == 3) {
        why = cmd_number(word[2], 255, &v) ? edit_hid_facility(c, v) : T("bad value");
    } else if (!strcmp(what, "number") && n == 3 && c->kind == CARD_HID) {
        why = cmd_number(word[2], 65535, &v) ? edit_hid_number(c, v) : T("bad value");
    } else if (!strcmp(what, "number") && n == 3) {
        uint64_t national;
        why = long_number(word[2], &national) ? edit_national(c, national) : T("bad value");
    } else if (!strcmp(what, "animal") && n == 3) {
        bool yes = !strcmp(word[2], "yes");
        why = yes || !strcmp(word[2], "no") ? edit_animal(c, yes) : T("bad value");
    } else {
        return T("edit new, uid, block, page, key, access, id, periods, hid, facility, country, number, animal,"
               " length, data or as id");
    }
    if (why == edit_final)
        return T("the access bits could never be changed again: add ok");
    if (!why) {
        memcard_edited();
        *changed = true;
    }
    return why;
}

bool cmd_card(char *line, void (*print)(const char *), const char **why, bool *changed)
{
    char *word[WORDS + 1];
    size_t first = strcspn(line, " \t");
    static const char *const names[] = {"detect", "found", "read", "edit"};
    uint32_t c = 0;

    while (c < 4 && (strlen(names[c]) != first || strncmp(line, names[c], first) != 0))
        c++;
    if (c == 4)
        return false;
    uint32_t n = cmd_words(line, word, WORDS + 1);
    *why = NULL;
    *changed = false;
    if (n > WORDS) {
        *why = T("too many words");
    } else if (c == 0) {
        int where = n > 1 ? where_of(word[1]) : app_where();
        if (n > 2 || where < 0) {
            *why = T("detect [everywhere|back|front|lf]");
        } else {
            *why = app_detect((read_where_t)where);
            if (!*why) {
                *changed = true;
                ui_open("detect");
            }
        }
    } else if (c == 1) {
        if (n > 1)
            *why = T("too many words");
        else
            found(print);
    } else if (c == 2) {
        if (n > 1 && !strcmp(word[1], "stop")) {
            reading_cancel();
            *changed = true;
        } else {
            *why = read_command(word, n);
            *changed = !*why;
        }
    } else {
        *why = edit_command(word, n, changed);
    }
    return true;
}
