/* SPDX-License-Identifier: MIT */
/* The Flipper's form. An unknown page is written as zeros and named in a comment. */
#include "ntag_file.h"

#include <stdio.h>
#include <string.h>

#include "ntag.h"
#include "text.h"

#define SIG_LEN    32u
#define HEAD_LINES 11u /* from "Data format version" to "Pages read" */
#define UNKNOWN_PER_LINE 8u /* ranges */

enum { GOT_FORMAT = 1, GOT_NAME = 2, GOT_TOTAL = 4, GOT_READ = 8, GOT_SIG = 16, GOT_VERSION = 32,
       GOT_COUNTER = 64 /* three bits */, GOT_UNKNOWN = 512 };

/* leading pages that are all there */
static uint32_t leading(const card_t *c)
{
    uint32_t n = 0;

    while (n < c->nt.pages && nt_page_known(c, n))
        n++;
    return n;
}

/* "# OpenKey unknown: a-b c" number i; 0 past the last one. The first says "none" if nothing is */
static uint32_t unknown_line(const card_t *c, uint32_t i, char out[CARDFILE_LINE])
{
    uint32_t n = 0, ranges = 0, o = (uint32_t)ok_snprintf(out, CARDFILE_LINE, "# OpenKey unknown:");

    for (uint32_t p = 0; p < c->nt.pages; p++) {
        if (nt_page_known(c, p))
            continue;
        uint32_t to = p;
        while (to + 1 < c->nt.pages && !nt_page_known(c, to + 1))
            to++;
        if (ranges / UNKNOWN_PER_LINE == i) {
            o += (uint32_t)ok_snprintf(out + o, CARDFILE_LINE - o, to > p ? " %u-%u" : " %u", (unsigned)p, (unsigned)to);
            n++;
        }
        ranges++;
        p = to;
    }
    if (!n && (i || ranges))
        return 0;
    if (!n)
        o += (uint32_t)ok_snprintf(out + o, CARDFILE_LINE - o, " none");
    out[o++] = '\n';
    out[o] = 0;
    return o;
}

static uint32_t bytes_line(const char *name, const uint8_t *p, uint32_t n, char out[CARDFILE_LINE])
{
    uint32_t o = (uint32_t)ok_snprintf(out, CARDFILE_LINE, "%s: ", name);

    card_hex(out + o, p, n, ' ');
    o += 3 * n - 1;
    out[o++] = '\n';
    out[o] = 0;
    return o;
}

static uint32_t page_line(const card_t *c, uint32_t page, char out[CARDFILE_LINE])
{
    static const uint8_t zero[4];
    char name[12];

    ok_snprintf(name, sizeof name, "Page %u", (unsigned)page);
    return bytes_line(name, nt_page_known(c, page) ? c->data + 4 * page : zero, 4, out);
}

#define SAY(...) return (uint32_t)ok_snprintf(out, CARDFILE_LINE, __VA_ARGS__)

uint32_t ntag_file_line(const card_t *c, uint32_t i, char out[CARDFILE_LINE])
{
    const nt_info_t *t = &nt_types[c->nt.type];

    switch (i) {
    case 0:
        SAY("Data format version: 2\n");
    case 1:
        SAY("NTAG/Ultralight type: %s\n", t->file);
    case 2:
        return bytes_line("Signature", c->nt.signature, SIG_LEN, out);
    case 3:
        return bytes_line("Mifare version", c->nt.version, 8, out);
    case 4:
    case 6:
    case 8:
        SAY("Counter %u: %lu\n", (unsigned)(i - 4) / 2, (unsigned long)c->nt.counter[(i - 4) / 2]);
    case 5:
    case 7:
    case 9:
        SAY("Tearing %u: 00\n", (unsigned)(i - 5) / 2);
    case 10:
        SAY("Pages total: %u\n", c->nt.pages);
    case HEAD_LINES:
        SAY("Pages read: %lu\n", (unsigned long)leading(c));
    default:
        break;
    }
    i -= HEAD_LINES + 1;
    if (i < c->nt.pages)
        return page_line(c, i, out);
    i -= c->nt.pages;
    if (!i)
        SAY("Failed authentication attempts: 0\n");
    i--;
    /* a type the Flipper has no name for */
    for (uint32_t k = 0; k < c->nt.type; k++) {
        if (!strcmp(nt_types[k].file, t->file)) {
            if (!i)
                SAY("# OpenKey type: %s\n", t->brief);
            i--;
            break;
        }
    }
    return unknown_line(c, i, out);
}

/* ---- reading ---- */

static const char *value_of(const char *line, const char *name)
{
    size_t n = strlen(name);

    return !strncmp(line, name, n) && line[n] == ':' && line[n + 1] == ' ' ? line + n + 2 : NULL;
}

/* up to 10 digits, most; returns the end, NULL if there is no such number */
static const char *number(const char *s, uint32_t most, uint32_t *out)
{
    uint64_t v = 0;
    const char *from = s;

    while (*s >= '0' && *s <= '9' && s - from < 10)
        v = v * 10 + (uint32_t)(*s++ - '0');
    *out = (uint32_t)v;
    return s > from && v <= most ? s : NULL;
}

static bool whole_number(const char *s, uint32_t most, uint32_t *out)
{
    const char *end = number(s, most, out);

    return end && !*end;
}

/* exactly n pairs, one space between */
static bool hex_bytes(const char *s, uint8_t *out, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++, s += 2) {
        if (i && *s++ != ' ')
            return false;
        int h = card_hex_digit(s[0]), l = h < 0 ? -1 : card_hex_digit(s[1]);
        if (l < 0)
            return false;
        out[i] = (uint8_t)(h << 4 | l);
    }
    return !*s;
}

static bool once(cardfile_t *p, uint32_t bit)
{
    bool first = !(p->nt_got & bit);

    p->nt_got |= (uint16_t)bit;
    return first;
}

static int type_named(const char *name, bool brief)
{
    for (int i = 0; i < NT_TYPES; i++) {
        if (!strcmp(name, brief ? nt_types[i].brief : nt_types[i].file))
            return i;
    }
    return -1;
}

const char *ntag_file_take(cardfile_t *p, const char *s)
{
    const char *v;
    uint32_t n;
    card_t *c = p->card;

    if ((v = value_of(s, "Data format version")) != NULL) {
        if (!once(p, GOT_FORMAT))
            return "line twice";
        return strcmp(v, "1") && strcmp(v, "2") ? "data format not supported" : NULL;
    }
    if ((v = value_of(s, "NTAG/Ultralight type")) != NULL) {
        int t = type_named(v, false);
        if (!once(p, GOT_NAME))
            return "line twice";
        if (t < 0)
            return "card type not supported";
        if (!p->nt_typed)
            c->nt.type = (uint8_t)t;
        return NULL;
    }
    if ((v = value_of(s, "Signature")) != NULL) {
        if (!once(p, GOT_SIG))
            return "line twice";
        return hex_bytes(v, c->nt.signature, SIG_LEN) ? NULL : "bad signature";
    }
    if ((v = value_of(s, "Mifare version")) != NULL) {
        if (!once(p, GOT_VERSION))
            return "line twice";
        return hex_bytes(v, c->nt.version, 8) ? NULL : "bad version";
    }
    if (!strncmp(s, "Counter ", 8) && s[8] >= '0' && s[8] <= '2' && s[9] == ':' && s[10] == ' ') {
        uint32_t i = (uint32_t)(s[8] - '0');
        if (!once(p, (uint32_t)GOT_COUNTER << i))
            return "line twice";
        return whole_number(s + 11, 0xFFFFFFu, &c->nt.counter[i]) ? NULL : "bad counter";
    }
    if (!strncmp(s, "Tearing ", 8) || value_of(s, "Failed authentication attempts"))
        return NULL;
    if ((v = value_of(s, "Pages total")) != NULL) {
        if (!once(p, GOT_TOTAL))
            return "line twice";
        if (!whole_number(v, 255, &n) || !n)
            return "bad number of pages";
        p->nt_total = (uint16_t)n;
        return NULL;
    }
    if ((v = value_of(s, "Pages read")) != NULL) {
        if (!once(p, GOT_READ))
            return "line twice";
        if (!whole_number(v, 255, &n))
            return "bad number of pages";
        p->nt_read = (uint16_t)n;
        return NULL;
    }
    if (!strncmp(s, "Page ", 5)) {
        uint8_t d[4];
        v = number(s + 5, 255, &n);
        if (!v || v[0] != ':' || v[1] != ' ')
            return "bad page number";
        if (p->blocks[n / 8] >> (n % 8) & 1)
            return "page twice";
        p->blocks[n / 8] |= (uint8_t)(1u << (n % 8));
        if (!hex_bytes(v + 2, d, 4))
            return "bad page data";
        card_put(c, n * 4, d, 4);
        return NULL;
    }
    return "unknown line";
}

const char *ntag_file_comment(cardfile_t *p, const char *s)
{
    const char *v;

    if ((v = value_of(s, "# OpenKey type")) != NULL) {
        int t = type_named(v, true);
        if (t < 0 || p->nt_typed)
            return "bad card type";
        p->nt_typed = true;
        p->card->nt.type = (uint8_t)t;
        return NULL;
    }
    if ((v = value_of(s, "# OpenKey unknown")) != NULL) {
        p->nt_got |= GOT_UNKNOWN;
        if (!strcmp(v, "none"))
            return NULL;
        for (;;) {
            uint32_t from, to;
            v = number(v, 255, &from);
            if (!v)
                return "bad unknown pages";
            to = from;
            if (*v == '-' && !(v = number(v + 1, 255, &to)))
                return "bad unknown pages";
            if (to < from)
                return "bad unknown pages";
            for (uint32_t i = from; i <= to; i++)
                p->nt_unknown[i / 8] |= (uint8_t)(1u << (i % 8));
            if (!*v)
                return NULL;
            if (*v++ != ' ')
                return "bad unknown pages";
        }
    }
    return NULL;
}

static void forget(card_t *c, uint32_t page)
{
    for (uint32_t i = page * 4; i < page * 4 + 4; i++) {
        c->known[i / 8] &= (uint8_t)~(1u << (i % 8));
        c->data[i] = 0;
    }
}

static bool zeros(const card_t *c, uint32_t page)
{
    static const uint8_t zero[4];

    return !memcmp(c->data + 4 * page, zero, 4);
}

const char *ntag_file_done(cardfile_t *p)
{
    static const uint8_t none[SIG_LEN];
    card_t *c = p->card;

    if ((p->nt_got & (GOT_NAME | GOT_TOTAL)) != (GOT_NAME | GOT_TOTAL))
        return "file incomplete";
    const nt_info_t *t = &nt_types[c->nt.type];
    if (t->pages && p->nt_total != t->pages)
        return "number of pages does not fit the type";
    for (uint32_t i = 0; i < 256; i++) {
        bool there = p->blocks[i / 8] >> (i % 8) & 1;
        if (there != (i < p->nt_total))
            return there ? "more pages than the total" : "pages missing";
    }
    c->nt.pages = p->nt_total;
    for (uint32_t i = 0; i < c->nt.pages; i++) {
        bool unknown = p->nt_got & GOT_UNKNOWN ? p->nt_unknown[i / 8] >> (i % 8) & 1
                                               : (p->nt_got & GOT_READ && i >= p->nt_read) ||
                                                 /* not readable, so zeros there say nothing */
                                                 (t->pwd && (i == t->pwd || i == t->pwd + 1u) && zeros(c, i));
        if (unknown)
            forget(c, i);
    }
    if (memcmp(c->nt.signature, none, SIG_LEN))
        c->nt.has |= NT_HAS_SIGNATURE;
    if (memcmp(c->nt.version, none, 8))
        c->nt.has |= NT_HAS_VERSION;
    c->kind = CARD_ULTRALIGHT;
    return NULL;
}
