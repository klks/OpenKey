/* SPDX-License-Identifier: MIT */
/* Files come from anywhere: every line is checked, anything unexpected refuses the whole file. */
#include "cardfile.h"
#include "lf_em.h"
#include "lf_fdxb.h"
#include "lf_id.h"

#include <stdio.h>
#include <string.h>

#include "felica_file.h"
#include "mfc.h"
#include "ntag_file.h"
#include "t5577.h"
#include "text.h"

#define T55_TYPE "OpenKey T5577"
#define SID_TYPE "OpenKey SID"
#define GID_TYPE "OpenKey GID"
#define NSC_TYPE "OpenKey NSC" /* in .nfc */

enum { DEV_NONE, DEV_CLASSIC, DEV_3A, DEV_NT };
enum { OK_NONE, OK_2K, OK_18 };
enum { MC_NONE, MC_MINI, MC_1K, MC_4K };
enum { HAVE_UID = 1, HAVE_ATQA = 2, HAVE_SAK = 4, HAVE_FORMAT = 8, HAVE_KEY_TYPE = 16, HAVE_DATA = 32 };
enum { STAGE_TYPE, STAGE_VERSION, STAGE_REST };

/* the key types of .rfid files */
enum { KEY_EM4100, KEY_H10301, KEY_HIDPROX, KEY_FDXB, KEY_TYPES };
static const struct {
    const char *name;
    uint8_t bytes, kind;
} keys[KEY_TYPES] = {{"EM4100", EM4100_ID, CARDFILE_EM4100}, {"H10301", 3, CARDFILE_HID},
                     {"HIDProx", 6, CARDFILE_HID}, {"FDX-B", 11, CARDFILE_FDXB}};

#define EXTRA_18    "1K 18 sectors"
#define OURS        "# OpenKey"
/* a file with comments of ours says so early and ends with the second: else it is cut */
#define MARK_OPEN   "# OpenKey needs its end line"
#define MARK_END    "# OpenKey end"
/* the card was read so; without these lines the file is refused */
#define NOTE_BLOCK0  "# OpenKey block 0 differs"
#define NOTE_COUNTRY "# OpenKey country over 999"
#define BLOCKS_1K   64u
#define BLOCKS_18   72u
#define BLOCKS_2K   128u
#define BLOCKS_4K   256u
#define BLOCKS_MINI 20u

static const char *const mc_names[] = {"", "MINI", "1K", "4K"};

const char *cardfile_ext(const card_t *c)
{
    if (card_is_t55_content(c))
        return ".t55";
    if (c->kind == CARD_CLASSIC || c->kind == CARD_OTHER || c->kind == CARD_ULTRALIGHT || c->kind == CARD_NSC ||
        c->kind == CARD_FELICA)
        return ".nfc";
    return c->kind == CARD_EM4100 || c->kind == CARD_HID || c->kind == CARD_FDXB ? ".rfid" : NULL;
}

/* why the UID does not fit what is known of block 0, or of pages 0 and 1; NULL: it does */
static const char *uid_fault(const card_t *c)
{
    static const char *const differs = "UID does not match block 0";
    const uint8_t *u = c->id.uid;

    if (c->kind == CARD_CLASSIC) {
        for (uint32_t i = 0; i < c->id.uid_len; i++) {
            if (card_byte_known(c, i) && c->data[i] != u[i])
                return differs;
        }
        if (c->id.uid_len == 4 && card_byte_known(c, 4) && c->data[4] != (u[0] ^ u[1] ^ u[2] ^ u[3]))
            return "wrong UID check byte";
    } else if (c->kind == CARD_ULTRALIGHT) {
        for (uint32_t i = 0; i < c->id.uid_len && i < 7; i++) {
            uint32_t at = i < 3 ? i : i + 1; /* a check byte between */
            if (card_byte_known(c, at) && c->data[at] != u[i])
                return differs;
        }
    }
    return NULL;
}

static const char *note_of(const card_t *c)
{
    if (c->kind == CARD_FDXB)
        return c->fdx_country > FDXB_COUNTRY_MOST ? NOTE_COUNTRY : NULL;
    return uid_fault(c) ? NOTE_BLOCK0 : NULL;
}

/* ---- writing ---- */

static uint32_t block_line(const card_t *c, const char *mark, uint32_t block, char out[CARDFILE_LINE])
{
    uint32_t n = (uint32_t)ok_snprintf(out, CARDFILE_LINE, "%sBlock %u:", mark, (unsigned)block);

    for (uint32_t at = block * 16; at < block * 16 + 16; at++) {
        out[n++] = ' ';
        if (card_byte_known(c, at))
            card_hex(out + n, c->data + at, 1, 0);
        else
            memcpy(out + n, "??", 3);
        n += 2;
    }
    out[n++] = '\n';
    out[n] = 0;
    return n;
}

static uint32_t hex_line(const char *name, const uint8_t *p, uint32_t n, char out[CARDFILE_LINE])
{
    char hex[3 * LFID_BYTES + 1]; /* SID and GID are the longest */

    card_hex(hex, p, n, ' ');
    return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "%s: %s\n", name, hex);
}

static uint32_t text_line(const char *s, char out[CARDFILE_LINE])
{
    return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "%s\n", s);
}

/* FDX-B: the first bit sent is the highest of a byte */
static uint8_t turned(uint8_t v)
{
    uint8_t r = 0;

    for (uint32_t i = 0; i < 8; i++)
        r = (uint8_t)(r << 1 | (v >> i & 1));
    return r;
}

/* the key type of a card and its bytes */
static uint32_t rfid_data(const card_t *c, uint8_t out[11])
{
    uint32_t key = c->kind == CARD_EM4100 ? KEY_EM4100 : c->kind == CARD_FDXB ? KEY_FDXB
                   : hid_is_26(c->hid) ? KEY_H10301 : KEY_HIDPROX;

    switch (key) {
    case KEY_EM4100:
        memcpy(out, c->em_id, EM4100_ID);
        break;
    case KEY_H10301:
        out[0] = (uint8_t)hid_facility(c->hid);
        out[1] = (uint8_t)(hid_number(c->hid) >> 8);
        out[2] = (uint8_t)hid_number(c->hid);
        break;
    case KEY_HIDPROX:
        for (uint32_t i = 0; i < 6; i++)
            out[i] = (uint8_t)((c->hid << 4) >> (8 * (5 - i)));
        break;
    default: {
        uint64_t data = card_fdxb_data(c);
        for (uint32_t i = 0; i < 8; i++)
            out[i] = turned((uint8_t)(data >> (8 * i)));
        for (uint32_t i = 0; i < 3; i++)
            out[8 + i] = turned((uint8_t)(c->fdx_app >> (8 * i)));
    }
    }
    return key;
}

static uint32_t rfid_out(const card_t *c, uint32_t i, char out[CARDFILE_LINE])
{
    uint8_t data[11];
    uint32_t key = rfid_data(c, data);

    switch (i) {
    case 0:
        return text_line("Filetype: Flipper RFID key", out);
    case 1:
        return text_line("Version: 1", out);
    case 2:
        return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "Key type: %s\n", keys[key].name);
    case 3:
        return hex_line("Data", data, keys[key].bytes, out);
    case 4:
    case 5: {
        if (c->kind != CARD_EM4100)
            return 0;
        bool periods = c->periods == 32 || c->periods == 16;
        if (i == 4 && periods)
            return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "# OpenKey periods: %u\n", c->periods);
        if (i == (periods ? 5u : 4u) && c->khz && c->khz != 125)
            return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "# OpenKey carrier: %u\n", c->khz);
        return 0;
    }
    default:
        return 0;
    }
}

/* name and the words from..from+n-1, "??" for each byte of an unknown one */
static uint32_t words_line(const card_t *c, const char *name, uint32_t from, uint32_t n, char out[CARDFILE_LINE])
{
    uint32_t o = (uint32_t)ok_snprintf(out, CARDFILE_LINE, "%s:", name);

    for (uint32_t i = from; i < from + n; i++) {
        for (uint32_t b = 4; b--;) {
            uint8_t v = (uint8_t)(c->t55[i] >> (8 * b));
            out[o++] = ' ';
            if (c->t55_known >> i & 1)
                card_hex(out + o, &v, 1, 0);
            else
                memcpy(out + o, "??", 3);
            o += 2;
        }
    }
    out[o++] = '\n';
    out[o] = 0;
    return o;
}

static uint32_t t55_out(const card_t *c, uint32_t i, char out[CARDFILE_LINE])
{
    char name[10];

    if (i == 0)
        return text_line("Filetype: " T55_TYPE, out);
    if (i == 1)
        return text_line("Version: 1", out);
    if (i == 2)
        return words_line(c, "Production", 0, T55_PAGE0, out);
    i -= 3;
    if (i >= T55_WORDS - T55_PAGE0)
        return 0;
    ok_snprintf(name, sizeof name, "Block %u", (unsigned)i);
    return words_line(c, name, T55_PAGE0 + i, 1, out);
}

/* SID and GID: no other program has a kind for them */
static uint32_t id_out(const card_t *c, uint32_t i, char out[CARDFILE_LINE])
{
    uint8_t data[LFID_BYTES];

    switch (i) {
    case 0:
        return text_line(c->kind == CARD_SID ? "Filetype: " SID_TYPE : "Filetype: " GID_TYPE, out);
    case 1:
        return text_line("Version: 1", out);
    case 2:
        return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "Periods: %u\n", c->periods);
    case 3:
        return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "Bytes: %u\n", (unsigned)(4 * lfid_words(c)));
    case 4:
        return hex_line("Data", data, lfid_bytes(c, data), out);
    default:
        return 0;
    }
}

static uint32_t nsc_out(const card_t *c, uint32_t i, char out[CARDFILE_LINE])
{
    switch (i) {
    case 0:
        return text_line("Filetype: " NSC_TYPE, out);
    case 1:
        return text_line("Version: 1", out);
    case 2:
        return hex_line("ID", c->em_id, EM4100_ID, out);
    default:
        return 0;
    }
}

/* after the blocks: what was read with the chip maker's key; only comments */
static uint32_t maker_out(const card_t *c, uint32_t i, char out[CARDFILE_LINE])
{
    char list[MFC_LIST];

    mfc_maker_list(c, list);
    if (c->chip && c->chip < MFC_CHIPS && !i--)
        return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "# OpenKey chip: %s\n", mfc_chip_names[c->chip]);
    if (!list[0])
        return 0;
    if (i == 0)
        return text_line("# Read with the chip maker's key; a sector key shown as ?? is not known.", out);
    if (i == 1)
        return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "# OpenKey maker key sectors: %.90s\n", list);
    return 0;
}

/* line i without the marks and the note */
static uint32_t card_line(const card_t *c, uint32_t i, char out[CARDFILE_LINE])
{
    if (c->kind == CARD_NSC)
        return nsc_out(c, i, out);
    if (c->kind == CARD_FELICA)
        return felica_file_line(c, i, out);
    if (card_is_id(c))
        return id_out(c, i, out);
    if (c->kind == CARD_T5577)
        return t55_out(c, i, out);
    if (c->kind == CARD_EM4100 || c->kind == CARD_HID || c->kind == CARD_FDXB)
        return rfid_out(c, i, out);
    if (c->kind != CARD_CLASSIC && c->kind != CARD_OTHER && c->kind != CARD_ULTRALIGHT)
        return 0;
    bool classic = c->kind == CARD_CLASSIC;
    uint8_t atqa[2] = {c->id.atqa[1], c->id.atqa[0]}; /* high byte first in this version */

    switch (i) {
    case 0:
        return text_line("Filetype: Flipper NFC device", out);
    case 1:
        return text_line("Version: 4", out);
    case 2:
        return text_line(classic ? "Device type: Mifare Classic"
                         : c->kind == CARD_ULTRALIGHT ? "Device type: NTAG/Ultralight" : "Device type: ISO14443-3A", out);
    case 3:
        return hex_line("UID", c->id.uid, c->id.uid_len, out);
    case 4:
        return hex_line("ATQA", atqa, 2, out);
    case 5:
        return hex_line("SAK", &c->id.sak, 1, out);
    default:
        break;
    }
    if (c->kind == CARD_ULTRALIGHT)
        return ntag_file_line(c, i - 6, out);
    if (!classic)
        return 0;
    uint32_t type = c->type;
    uint32_t mc = type == MFC_MINI ? MC_MINI : type == MFC_4K || type == MFC_2K ? MC_4K : MC_1K;
    uint32_t blocks = mc == MC_MINI ? BLOCKS_MINI : mc == MC_4K ? BLOCKS_4K : BLOCKS_1K;

    if (i == 6)
        return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "Mifare Classic type: %s\n", mc_names[mc]);
    if (i == 7)
        return text_line("Data format version: 2", out);
    i -= 8;
    if (i < blocks)
        return block_line(c, "", i, out);
    i -= blocks;
    uint32_t extra = type == MFC_2K ? 1 : type == MFC_18 ? 1 + BLOCKS_18 - BLOCKS_1K : 0;
    if (i >= extra)
        return maker_out(c, i - extra, out);
    if (type == MFC_2K)
        return text_line("# OpenKey type: 2K", out);
    if (!i)
        return text_line("# OpenKey type: " EXTRA_18, out);
    return block_line(c, "# ", BLOCKS_1K + i - 1, out);
}

/* will the file have comments of ours? */
static bool commented(const card_t *c)
{
    switch (c->kind) {
    case CARD_ULTRALIGHT:
        return true; /* the unknown pages, or "none" */
    case CARD_CLASSIC: {
        char list[MFC_LIST];
        mfc_maker_list(c, list);
        return c->type == MFC_2K || c->type == MFC_18 || (c->chip && c->chip < MFC_CHIPS) || list[0] || note_of(c);
    }
    case CARD_EM4100:
        return c->periods == 32 || c->periods == 16 || (c->khz && c->khz != 125);
    case CARD_FDXB:
        return note_of(c) != NULL;
    default:
        return false;
    }
}

uint32_t cardfile_line(const card_t *c, uint32_t i, char out[CARDFILE_LINE])
{
    if (!commented(c))
        return card_line(c, i, out);
    const char *note = note_of(c);
    uint32_t added = note ? 2 : 1;
    if (i >= 2 && i < 2 + added) /* behind "Version" */
        return text_line(i == 2 ? MARK_OPEN : note, out);
    if (i >= 2)
        i -= added;
    uint32_t n = card_line(c, i, out);
    if (n || !i || !card_line(c, i - 1, out))
        return n;
    return text_line(MARK_END, out);
}

/* ---- reading ---- */

/* a pair of hex digits; -1 if it is none */
static int hex_byte(const char *s)
{
    int h = card_hex_digit(s[0]);
    int l = h < 0 ? -1 : card_hex_digit(s[1]);

    return l < 0 ? -1 : h << 4 | l;
}

/* pairs with one space between, to the end of the line; how many, 0 if it is not that */
static uint32_t hex_bytes(const char *s, uint8_t *out, uint32_t most)
{
    for (uint32_t n = 0; n < most;) {
        int v = hex_byte(s);
        if (v < 0)
            return 0;
        out[n++] = (uint8_t)v;
        s += 2;
        if (!*s)
            return n;
        if (*s++ != ' ')
            return 0;
    }
    return 0;
}

/* the text after "name: ", NULL if the line is another one */
static const char *value_of(const char *line, const char *name)
{
    size_t n = strlen(name);

    return !strncmp(line, name, n) && line[n] == ':' && line[n + 1] == ' ' ? line + n + 2 : NULL;
}

/* "64: xx .." of a block line, numbers from..to-1 */
static const char *block(cardfile_t *p, const char *s, uint32_t from, uint32_t to)
{
    uint32_t n = 0, digits = 0;

    while (*s >= '0' && *s <= '9' && digits < 4)
        n = n * 10 + (uint32_t)(*s++ - '0'), digits++;
    if (!digits || *s++ != ':' || *s++ != ' ' || n < from || n >= to)
        return "bad block number";
    if (p->blocks[n / 8] >> (n % 8) & 1)
        return "block twice";
    p->blocks[n / 8] |= (uint8_t)(1u << (n % 8));
    for (uint32_t i = 0; i < 16; i++, s += 2) {
        if (i && *s++ != ' ')
            return "block too short";
        if (s[0] == '?' && s[1] == '?')
            continue;
        int v = hex_byte(s);
        if (v < 0)
            return "bad block data";
        uint8_t b = (uint8_t)v;
        card_put(p->card, n * 16 + i, &b, 1);
    }
    return *s ? "block too long" : NULL;
}

/* "0-3 5" into the card's bits */
static const char *maker_sectors(card_t *c, const char *s)
{
    static const char *const bad = "bad sector list";

    for (;;) {
        uint32_t from = 0, to;
        if (*s < '0' || *s > '9')
            return bad;
        while (*s >= '0' && *s <= '9' && from < CARD_SECTORS)
            from = from * 10 + (uint32_t)(*s++ - '0');
        to = from;
        if (*s == '-') {
            s++;
            for (to = 0; *s >= '0' && *s <= '9' && to < CARD_SECTORS;)
                to = to * 10 + (uint32_t)(*s++ - '0');
        }
        if (from > to || to >= CARD_SECTORS)
            return bad;
        for (; from <= to; from++)
            c->maker[from / 8] |= (uint8_t)(1u << (from % 8));
        if (!*s)
            return NULL;
        if (*s++ != ' ')
            return bad;
    }
}

/* comments that only OpenKey reads */
static const char *comment(cardfile_t *p, const char *s)
{
    const char *v;

    if (p->format == FILE_T55)
        return NULL;
    if (!strncmp(s, OURS, sizeof OURS - 1))
        p->ours = true;
    if (!strcmp(s, MARK_OPEN))
        p->open = true;
    if (!strcmp(s, MARK_END))
        p->closed = true;
    if (!strcmp(s, p->format == FILE_RFID ? NOTE_COUNTRY : NOTE_BLOCK0))
        p->noted = true;
    if (p->format == FILE_RFID) {
        if ((v = value_of(s, "# OpenKey carrier")) != NULL) {
            static const char *const known[] = {"175", "250", "300", "375", "500"};
            for (uint32_t i = 0; i < sizeof known / sizeof known[0]; i++) {
                if (!p->khz && !strcmp(v, known[i])) {
                    p->khz = lf_carriers[i + 1];
                    return NULL;
                }
            }
            return "bad carrier";
        }
        v = value_of(s, "# OpenKey periods");
        if (!v)
            return NULL;
        if (p->periods || (strcmp(v, "32") && strcmp(v, "16")))
            return "bad periods";
        p->periods = v[0] == '3' ? 32 : 16;
        return NULL;
    }
    if (p->device == DEV_NT)
        return ntag_file_comment(p, s);
    if ((v = value_of(s, "# OpenKey type")) != NULL) {
        if (p->ok_type)
            return "type twice";
        if (!strcmp(v, "2K") && p->mc == MC_4K)
            p->ok_type = OK_2K;
        else if (!strcmp(v, EXTRA_18) && p->mc == MC_1K)
            p->ok_type = OK_18;
        else
            return "bad card type";
        return NULL;
    }
    if (p->ok_type == OK_18 && !strncmp(s, "# Block ", 8))
        return block(p, s + 8, BLOCKS_1K, BLOCKS_18);
    if (p->device == DEV_CLASSIC && (v = value_of(s, "# OpenKey chip")) != NULL) {
        for (uint8_t i = CHIP_NONE + 1; i < MFC_CHIPS; i++) {
            if (!p->card->chip && !strcmp(v, mfc_chip_names[i])) {
                p->card->chip = i;
                return NULL;
            }
        }
        return "bad chip";
    }
    if (p->device == DEV_CLASSIC && (v = value_of(s, "# OpenKey maker key sectors")) != NULL)
        return maker_sectors(p->card, v);
    return NULL;
}

static bool once(cardfile_t *p, uint32_t bit)
{
    bool first = !(p->have & bit);

    p->have |= bit;
    return first;
}

static const char *rfid_line(cardfile_t *p, const char *s)
{
    const char *v;

    if ((v = value_of(s, "Key type")) != NULL) {
        if (!once(p, HAVE_KEY_TYPE))
            return "line twice";
        while (p->key < KEY_TYPES && strcmp(v, keys[p->key].name))
            p->key++;
        return p->key < KEY_TYPES ? NULL : "key type not supported";
    }
    if ((v = value_of(s, "Data")) != NULL) {
        if (!once(p, HAVE_DATA))
            return "line twice";
        p->data_len = (uint8_t)hex_bytes(v, p->data, sizeof p->data);
        return p->data_len ? NULL : "bad data";
    }
    return "unknown line";
}

/* the bytes of a .rfid into the card */
static const char *rfid_card(cardfile_t *p)
{
    card_t *c = p->card;
    const uint8_t *d = p->data;

    if (p->data_len != keys[p->key].bytes)
        return "bad data";
    switch (p->key) {
    case KEY_EM4100:
        c->kind = CARD_EM4100;
        memcpy(c->em_id, d, EM4100_ID);
        c->periods = p->periods ? p->periods : 64;
        c->khz = p->khz ? p->khz : 125;
        return NULL;
    case KEY_H10301:
        c->hid = hid_26(d[0], (uint32_t)d[1] << 8 | d[2]);
        break;
    case KEY_HIDPROX:
        if (d[5] & 15)
            return "bad data";
        for (uint32_t i = 0; i < 6; i++)
            c->hid = c->hid << 8 | d[i];
        c->hid >>= 4;
        break;
    default: {
        uint64_t data = 0;
        uint32_t app = 0;
        for (uint32_t i = 0; i < 8; i++)
            data |= (uint64_t)turned(d[i]) << (8 * i);
        for (uint32_t i = 0; i < 3; i++)
            app |= (uint32_t)turned(d[8 + i]) << (8 * i);
        c->kind = CARD_FDXB;
        card_fdxb_take(c, data, app);
        return c->fdx_country > FDXB_COUNTRY_MOST && !p->noted ? "country 0 to 999" : NULL;
    }
    }
    c->kind = CARD_HID;
    return NULL;
}

static const char *nfc_line(cardfile_t *p, const char *s)
{
    iso_id_t *id = &p->card->id;
    const char *v;

    if ((v = value_of(s, "Device type")) != NULL) {
        if (p->device)
            return "line twice";
        p->device = !strcmp(v, "Mifare Classic") ? DEV_CLASSIC : !strcmp(v, "ISO14443-3A") ? DEV_3A
                    : !strcmp(v, "NTAG/Ultralight") ? DEV_NT : DEV_NONE;
        return p->device ? NULL : "card type not supported";
    }
    if ((v = value_of(s, "UID")) != NULL) {
        uint32_t n = hex_bytes(v, id->uid, ISO_UID_MAX);
        if (!once(p, HAVE_UID))
            return "line twice";
        if (n != 4 && n != 7 && n != 10)
            return "bad UID";
        id->uid_len = (uint8_t)n;
        return NULL;
    }
    if ((v = value_of(s, "ATQA")) != NULL) {
        uint8_t a[2];
        if (!once(p, HAVE_ATQA))
            return "line twice";
        if (hex_bytes(v, a, 2) != 2)
            return "bad ATQA";
        bool low_first = p->version == 2;
        id->atqa[0] = a[low_first ? 0 : 1];
        id->atqa[1] = a[low_first ? 1 : 0];
        return NULL;
    }
    if ((v = value_of(s, "SAK")) != NULL) {
        if (!once(p, HAVE_SAK))
            return "line twice";
        return hex_bytes(v, &id->sak, 1) == 1 ? NULL : "bad SAK";
    }
    if (p->device == DEV_NT)
        return ntag_file_take(p, s);
    if (p->device != DEV_CLASSIC)
        return "unknown line";
    if ((v = value_of(s, "Mifare Classic type")) != NULL) {
        if (p->mc)
            return "line twice";
        for (uint8_t i = MC_MINI; i <= MC_4K; i++) {
            if (!strcmp(v, mc_names[i]))
                p->mc = i;
        }
        return p->mc ? NULL : "bad card type";
    }
    if ((v = value_of(s, "Data format version")) != NULL) {
        if (!once(p, HAVE_FORMAT))
            return "line twice";
        return strcmp(v, "1") && strcmp(v, "2") ? "data format not supported" : NULL;
    }
    if (!strncmp(s, "Block ", 6)) {
        if (!p->mc)
            return "block before the card type";
        return block(p, s + 6, 0, p->mc == MC_MINI ? BLOCKS_MINI : p->mc == MC_1K ? BLOCKS_1K : BLOCKS_4K);
    }
    return "unknown line";
}

/* n words, four bytes each, all four known or all four "??" */
static const char *t55_words(cardfile_t *p, const char *s, uint32_t from, uint32_t n)
{
    for (uint32_t i = from; i < from + n; i++) {
        uint32_t w = 0, unknown = 0;
        for (uint32_t b = 0; b < 4; b++, s += 2) {
            if ((i > from || b) && *s++ != ' ')
                return "bad data";
            if (s[0] == '?' && s[1] == '?') {
                unknown++;
                continue;
            }
            int v = hex_byte(s);
            if (v < 0)
                return "bad data";
            w = w << 8 | (uint32_t)v;
        }
        if (unknown && unknown != 4)
            return "bad data";
        if (!unknown) {
            p->card->t55[i] = w;
            p->card->t55_known |= (uint16_t)(1u << i);
        }
    }
    return *s ? "bad data" : NULL;
}

static const char *t55_line(cardfile_t *p, const char *s)
{
    const char *v;

    if ((v = value_of(s, "Production")) != NULL) {
        if (!once(p, HAVE_DATA))
            return "line twice";
        return t55_words(p, v, 0, T55_PAGE0);
    }
    if (!strncmp(s, "Block ", 6)) {
        uint32_t n = (uint32_t)(s[6] - '0');
        if (n > 7 || s[7] != ':' || s[8] != ' ')
            return "bad block number";
        if (p->blocks[0] >> n & 1)
            return "block twice";
        p->blocks[0] |= (uint8_t)(1u << n);
        return t55_words(p, s + 9, T55_PAGE0 + n, 1);
    }
    return "unknown line";
}

static const char *id_line(cardfile_t *p, const char *s)
{
    const char *v;

    if ((v = value_of(s, "Periods")) != NULL) {
        static const char *const known[] = {"32", "40", "50", "64"};
        for (uint32_t i = 0; i < sizeof known / sizeof known[0]; i++) {
            if (!p->periods && !strcmp(v, known[i])) {
                p->periods = (uint8_t)(i == 0 ? 32 : i == 1 ? 40 : i == 2 ? 50 : 64);
                return NULL;
            }
        }
        return "bad periods";
    }
    if ((v = value_of(s, "Bytes")) != NULL) { /* so that a cut Data line is not a card */
        uint32_t n = 0;
        while (*v >= '0' && *v <= '9' && n <= LFID_BYTES)
            n = n * 10 + (uint32_t)(*v++ - '0');
        if (*v || p->bytes || !n || n > LFID_BYTES || n % 4)
            return "bad length";
        p->bytes = (uint8_t)n;
        return NULL;
    }
    if ((v = value_of(s, "Data")) != NULL) {
        uint8_t d[LFID_BYTES];
        if (!once(p, HAVE_DATA))
            return "line twice";
        uint32_t n = hex_bytes(v, d, LFID_BYTES);
        if (!n || n % 4)
            return "bad data";
        p->data_len = (uint8_t)n;
        for (uint32_t i = 0; i < n; i++)
            p->card->t55[T55_PAGE0 + 1 + i / 4] |= (uint32_t)d[i] << (24 - 8 * (i % 4));
        return NULL;
    }
    return "unknown line";
}

static const char *nsc_line(cardfile_t *p, const char *s)
{
    const char *v = value_of(s, "ID");

    if (!v)
        return "unknown line";
    if (!once(p, HAVE_DATA))
        return "line twice";
    return hex_bytes(v, p->card->em_id, EM4100_ID) == EM4100_ID ? NULL : "bad ID";
}

/* cuts the blanks at the end; the length that is left */
static uint32_t trimmed(char *s, uint32_t n)
{
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r'))
        n--;
    s[n] = 0;
    return n;
}

static const uint8_t bom[3] = {0xEF, 0xBB, 0xBF};

static const char *take_line(cardfile_t *p)
{
    char *s = p->line;
    const char *v;

    if (!trimmed(s, p->len))
        return NULL;
    if (s[0] == '#')
        return p->stage == STAGE_REST ? comment(p, s) : NULL;
    if (p->stage == STAGE_TYPE) {
        v = value_of(s, "Filetype");
        static const char *const types[] = {"Flipper NFC device", "Flipper RFID key", T55_TYPE};
        if (v && p->format == FILE_T55)
            p->id = !strcmp(v, SID_TYPE) ? CARD_SID : !strcmp(v, GID_TYPE) ? CARD_GID : 0;
        if (v && p->format == FILE_NFC && !strcmp(v, NSC_TYPE))
            p->id = CARD_NSC;
        if (v && p->format == FILE_NFC && !strcmp(v, FELICA_TYPE))
            p->id = CARD_FELICA;
        if (!v || (!p->id && strcmp(v, types[p->format])))
            return "not a card file";
        p->stage = STAGE_VERSION;
        return NULL;
    }
    if (p->stage == STAGE_VERSION) {
        v = value_of(s, "Version");
        bool nfc = p->format == FILE_NFC && p->id != CARD_NSC && p->id != CARD_FELICA;
        if (!v || v[1] || v[0] < (nfc ? '2' : '1') || v[0] > (nfc ? '4' : '1'))
            return "version not supported";
        p->version = (uint8_t)(v[0] - '0');
        p->stage = STAGE_REST;
        return NULL;
    }
    if (p->id == CARD_FELICA)
        return felica_file_take(p, s);
    return p->id == CARD_NSC ? nsc_line(p, s) : p->id ? id_line(p, s) : p->format == FILE_T55 ? t55_line(p, s) : p->format == FILE_RFID ? rfid_line(p, s) : nfc_line(p, s);
}

void cardfile_begin(cardfile_t *p, card_t *into, cardfile_format_t format)
{
    memset(p, 0, sizeof *p);
    memset(into, 0, sizeof *into);
    p->card = into;
    p->format = (uint8_t)format;
    p->start = true;
}

bool cardfile_feed(cardfile_t *p, const uint8_t *data, uint32_t n)
{
    for (uint32_t i = 0; i < n && !p->error; i++) {
        uint8_t c = data[i];

        if (c == '\n') {
            if (!p->skip)
                p->error = take_line(p);
            p->len = 0;
            p->skip = false;
        } else if (p->skip) {
            continue;
        } else if (!c) {
            p->error = "not a text file";
        } else if (p->len < CARDFILE_LINE - 1) {
            p->line[p->len++] = (char)c;
            if (p->start && p->len == 3 && !memcmp(p->line, bom, 3)) {
                p->len = 0;
                p->start = false;
            }
        } else if (p->line[0] == '#' && strncmp(p->line, "# OpenKey", 9) &&
                   !(p->ok_type == OK_18 && !strncmp(p->line, "# Block ", 8))) {
            p->skip = true; /* a long comment */
        } else {
            p->error = "line too long";
        }
        if (c == '\n')
            p->start = false;
    }
    return !p->error;
}

/* a 13.56 MHz card: the UID against its type and its memory */
static const char *uid_wrong(const cardfile_t *p)
{
    const card_t *c = p->card;
    uint32_t n = c->id.uid_len;

    if (c->kind == CARD_CLASSIC ? n != 4 && n != 7 : c->kind == CARD_ULTRALIGHT && n != 7)
        return "UID length does not fit the type";
    return p->noted ? NULL : uid_fault(c);
}

static const char *whole(cardfile_t *p)
{
    card_t *c = p->card;

    if (p->stage != STAGE_REST)
        return p->stage ? "file incomplete" : "not a card file";
    if (p->id == CARD_FELICA)
        return felica_file_done(p);
    if (p->id == CARD_NSC) {
        if (p->have != HAVE_DATA)
            return "file incomplete";
        c->kind = CARD_NSC;
        return NULL;
    }
    if (p->id) {
        uint8_t d[LFID_BYTES];
        if (p->have != HAVE_DATA || !p->periods || p->data_len != p->bytes)
            return "file incomplete";
        for (uint32_t i = 0; i < p->data_len; i++)
            d[i] = (uint8_t)(c->t55[T55_PAGE0 + 1 + i / 4] >> (24 - 8 * (i % 4)));
        c->kind = (card_kind_t)p->id;
        c->khz = 125;
        c->periods = p->periods;
        return lfid_set_data(c, d, p->data_len);
    }
    if (p->format == FILE_T55) {
        if (p->have != HAVE_DATA || p->blocks[0] != 0xFF)
            return "file incomplete";
        uint32_t block0 = c->t55[T55_PAGE0]; /* 0 if unknown */
        c->kind = CARD_T5577;
        c->khz = 125;
        c->periods = (uint16_t)t55_periods(block0);
        if (block0 & 8u)
            c->t55_known |= T55_TERMINATOR;
        return NULL;
    }
    if (p->format == FILE_RFID) {
        if (p->have != (HAVE_KEY_TYPE | HAVE_DATA))
            return "file incomplete";
        return rfid_card(p);
    }
    if (!p->device || (p->have & (HAVE_UID | HAVE_ATQA | HAVE_SAK)) != (HAVE_UID | HAVE_ATQA | HAVE_SAK))
        return "file incomplete";
    if (p->device == DEV_NT) {
        const char *why = ntag_file_done(p);
        return why ? why : uid_wrong(p);
    }
    if (p->device == DEV_3A) {
        c->kind = CARD_OTHER;
        return NULL;
    }
    if (!p->mc)
        return "file incomplete";
    uint32_t type = p->mc == MC_MINI ? MFC_MINI : p->mc == MC_1K ? MFC_1K : MFC_4K;
    uint32_t blocks = p->mc == MC_MINI ? BLOCKS_MINI : p->mc == MC_1K ? BLOCKS_1K : BLOCKS_4K;
    if (p->ok_type == OK_18)
        type = MFC_18, blocks = BLOCKS_18;
    for (uint32_t i = 0; i < blocks; i++) {
        if (!(p->blocks[i / 8] >> (i % 8) & 1))
            return "blocks missing";
    }
    if (p->ok_type == OK_2K) {
        type = MFC_2K;
        for (uint32_t at = BLOCKS_2K * 16; at < BLOCKS_4K * 16; at++) {
            if (card_byte_known(c, at))
                return "data past the end of a 2K card";
        }
    }
    for (uint32_t s = mfc_types[type].sectors; s < CARD_SECTORS; s++) {
        if (mfc_by_maker(c, s))
            return "bad sector list";
    }
    c->kind = CARD_CLASSIC;
    c->type = (uint8_t)type;
    mfc_keys_from_trailers(c);
    return uid_wrong(p);
}

const char *cardfile_end(cardfile_t *p)
{
    bool open_line = p->len && !p->skip, half_mark = false;

    if (!p->error && open_line) { /* no line end at the end */
        half_mark = p->len >= 3 && !strncmp(p->line, OURS, p->len < sizeof OURS - 1 ? p->len : sizeof OURS - 1);
        p->error = take_line(p);
    }
    p->len = 0;
    if (!p->error)
        p->error = whole(p);
    /* an older file has no marks: there the last line has to be whole */
    if (!p->error && !p->closed && (p->open || (open_line && (p->ours || half_mark))))
        p->error = "file cut short";
    if (p->error)
        memset(p->card, 0, sizeof *p->card);
    return p->error;
}

/* ---- for the list ---- */

cardfile_kind_t cardfile_peek(const uint8_t *head, uint32_t n, cardfile_format_t format)
{
    char line[40];
    uint32_t len = 0;
    const char *v;

    /* lines are taken as the loader takes them */
    for (uint32_t i = n >= sizeof bom && !memcmp(head, bom, sizeof bom) ? sizeof bom : 0; i < n; i++) {
        if (head[i] != '\n') {
            if (len < sizeof line - 1)
                line[len++] = (char)head[i];
            continue;
        }
        uint32_t left = trimmed(line, len);
        len = 0;
        if (!left || line[0] == '#')
            continue;
        if (format == FILE_T55) {
            v = value_of(line, "Filetype");
            return !v ? CARDFILE_UNKNOWN : !strcmp(v, T55_TYPE) ? CARDFILE_T5577
                 : !strcmp(v, SID_TYPE) ? CARDFILE_SID : !strcmp(v, GID_TYPE) ? CARDFILE_GID : CARDFILE_UNKNOWN;
        }
        if (format == FILE_NFC && (v = value_of(line, "Filetype")) != NULL && !strcmp(v, NSC_TYPE))
            return CARDFILE_NSC;
        if (format == FILE_NFC && (v = value_of(line, "Filetype")) != NULL && !strcmp(v, FELICA_TYPE))
            return CARDFILE_FELICA;
        if (format == FILE_RFID) {
            if ((v = value_of(line, "Key type")) != NULL) {
                for (uint32_t k = 0; k < KEY_TYPES; k++) {
                    if (!strcmp(v, keys[k].name))
                        return (cardfile_kind_t)keys[k].kind;
                }
                return CARDFILE_UNKNOWN;
            }
        } else if ((v = value_of(line, "Device type")) != NULL && !strcmp(v, "ISO14443-3A")) {
            return CARDFILE_14443A;
        } else if ((v = value_of(line, "Device type")) != NULL && !strcmp(v, "NTAG/Ultralight")) {
            return CARDFILE_NTAG;
        } else if ((v = value_of(line, "Mifare Classic type")) != NULL) {
            return !strcmp(v, "MINI") ? CARDFILE_MINI : !strcmp(v, "1K") ? CARDFILE_1K
                 : !strcmp(v, "4K") ? CARDFILE_4K : CARDFILE_UNKNOWN;
        }
    }
    return CARDFILE_UNKNOWN;
}

const char *cardfile_kind_name(cardfile_kind_t k)
{
    static const char *const names[CARDFILE_KINDS] = {"?", "Mini", "1K", "4K", "14443A", "EM4100", "HID", "FDX-B", "T5577",
                                                       "NTAG", "SID", "GID", "NSC", "FeliCa"};

    return k < CARDFILE_KINDS ? names[k] : "?";
}

uint32_t cardfile_uid(const uint8_t *head, uint32_t n, uint8_t uid[ISO_UID_MAX])
{
    char line[40];
    uint32_t len = 0;

    for (uint32_t i = 0; i < n; i++) {
        if (head[i] != '\n') {
            if (len < sizeof line - 1)
                line[len++] = (char)head[i];
            continue;
        }
        uint32_t left = trimmed(line, len);
        len = 0;
        const char *v = left ? value_of(line, "UID") : NULL;
        if (left && !v)
            v = value_of(line, "IDm");
        if (v)
            return hex_bytes(v, uid, ISO_UID_MAX);
    }
    return 0;
}
