/* SPDX-License-Identifier: MIT */
/* docs/spec/ntag.md. A refused or unknown command silences the tag: field off, select again. */
#include "ntag.h"

#include <stdio.h>
#include <string.h>

#include "fm17580.h"
#include "iso14443a.h"
#include "text.h"

#define TRIES     2u   /* a refusal counts when it came twice */
#define ULC_PAGES 44u  /* of 48: the key is never readable */

const nt_info_t nt_types[NT_TYPES] = {
    [NT_UL] = {"Ultralight", "UL", "Mifare Ultralight", 16, 15, 0, 0, 0, NT_WRITE},
    [NT_UL11] = {"Ultralight EV1 48", "UL11", "Mifare Ultralight 11", 20, 15, 0, 16, 18, NT_SIG | NT_CNT3 | NT_WRITE},
    [NT_UL21] = {"Ultralight EV1 128", "UL21", "Mifare Ultralight 21", 41, 35, 36, 37, 39, NT_SIG | NT_CNT3 | NT_WRITE},
    [NT_NANO] = {"Ultralight Nano", "UL Nano", "Mifare Ultralight", 11, 0, 0, 0, 0, 0},
    [NT_ULC] = {"Ultralight C", "UL C", "Mifare Ultralight C", 48, 39, 40, 0, 0, NT_WRITE},
    [NT_203] = {"NTAG203", "NTAG203", "NTAG203", 42, 0, 0, 0, 0, 0},
    [NT_210] = {"NTAG210", "NTAG210", "Mifare Ultralight 11", 20, 15, 0, 0, 0, NT_SIG},
    [NT_212] = {"NTAG212", "NTAG212", "Mifare Ultralight 21", 41, 35, 0, 0, 0, NT_SIG},
    [NT_213] = {"NTAG213", "NTAG213", "NTAG213", 45, 39, 40, 41, 43, NT_SIG | NT_CNT1 | NT_WRITE | NT_MIRROR},
    [NT_215] = {"NTAG215", "NTAG215", "NTAG215", 135, 129, 130, 131, 133, NT_SIG | NT_CNT1 | NT_WRITE | NT_MIRROR},
    [NT_216] = {"NTAG216", "NTAG216", "NTAG216", 231, 225, 226, 227, 229, NT_SIG | NT_CNT1 | NT_WRITE | NT_MIRROR},
    [NT_I2C1K] = {"NTAG I2C 1K", "I2C 1K", "NTAG I2C 1K", 0, 225, 0, 0, 0, 0},
    [NT_I2C2K] = {"NTAG I2C 2K", "I2C 2K", "NTAG I2C 2K", 0, 225, 0, 0, 0, 0},
    [NT_I2CP1K] = {"NTAG I2C plus 1K", "I2C+ 1K", "NTAG I2C Plus 1K", 0, 225, 226, 0, 229, NT_SIG},
    [NT_I2CP2K] = {"NTAG I2C plus 2K", "I2C+ 2K", "NTAG I2C Plus 2K", 0, 225, 226, 0, 229, NT_SIG},
    [NT_MIKRON] = {"Mikron Ultralight", "Mikron", "Mifare Ultralight 21", 41, 35, 0, 0, 0, 0},
    [NT_FEIJU213] = {"NTAG213 copy (Feiju)", "Feiju213", "NTAG213", 45, 39, 40, 41, 43, NT_MIRROR},
    [NT_FEIJU215] = {"NTAG215 copy (Feiju)", "Feiju215", "NTAG215", 135, 129, 130, 131, 133, NT_MIRROR},
    [NT_FM11] = {"Fudan FM11NT021", "FM11NT", "Mifare Ultralight", 0, 0, 0, 0, 0, 0},
    [NT_UNKNOWN] = {"Unknown Ultralight", "UL ?", "Mifare Ultralight", 0, 0, 0, 0, 0, 0},
};

nt_type_t nt_of_version(const uint8_t v[8])
{
    static const struct {
        uint8_t v[6], type;
    } nxp[] = {
        {{0x03, 0x01, 0x01, 0x00, 0x0B, 0x03}, NT_UL11},  {{0x03, 0x02, 0x01, 0x00, 0x0B, 0x03}, NT_UL11},
        {{0x03, 0x01, 0x01, 0x00, 0x0E, 0x03}, NT_UL21},  {{0x03, 0x02, 0x01, 0x00, 0x0E, 0x03}, NT_UL21},
        {{0x03, 0x01, 0x02, 0x00, 0x0B, 0x03}, NT_NANO},  {{0x04, 0x01, 0x01, 0x00, 0x0B, 0x03}, NT_210},
        {{0x04, 0x01, 0x02, 0x00, 0x0B, 0x03}, NT_210},   {{0x04, 0x02, 0x02, 0x00, 0x0B, 0x03}, NT_210},
        {{0x04, 0x01, 0x01, 0x00, 0x0E, 0x03}, NT_212},   {{0x04, 0x02, 0x01, 0x00, 0x0F, 0x03}, NT_213},
        {{0x04, 0x04, 0x01, 0x00, 0x0F, 0x03}, NT_213},   {{0x04, 0x02, 0x01, 0x01, 0x0F, 0x03}, NT_213},
        {{0x04, 0x02, 0x03, 0x00, 0x0F, 0x03}, NT_213},   {{0x04, 0x02, 0x01, 0x00, 0x11, 0x03}, NT_215},
        {{0x04, 0x02, 0x01, 0x00, 0x13, 0x03}, NT_216},   {{0x04, 0x04, 0x01, 0x00, 0x13, 0x03}, NT_216},
        {{0x04, 0x05, 0x02, 0x01, 0x13, 0x03}, NT_I2C1K}, {{0x04, 0x05, 0x02, 0x01, 0x15, 0x03}, NT_I2C2K},
        {{0x04, 0x05, 0x02, 0x02, 0x13, 0x03}, NT_I2CP1K}, {{0x04, 0x05, 0x02, 0x02, 0x15, 0x03}, NT_I2CP2K},
    };
    static const struct {
        uint8_t v[8], type;
    } other[] = {
        {{0x00, 0x34, 0x21, 0x01, 0x01, 0x00, 0x0E, 0x03}, NT_MIKRON},
        {{0x00, 0x53, 0x04, 0x02, 0x01, 0x00, 0x0F, 0x03}, NT_FEIJU213},
        {{0x00, 0x05, 0x34, 0x02, 0x01, 0x00, 0x11, 0x03}, NT_FEIJU215},
    };

    for (uint32_t i = 0; i < sizeof nxp / sizeof nxp[0]; i++) {
        if (!v[0] && v[1] == 0x04 && !memcmp(v + 2, nxp[i].v, 6))
            return (nt_type_t)nxp[i].type;
    }
    for (uint32_t i = 0; i < sizeof other / sizeof other[0]; i++) {
        if (!memcmp(v, other[i].v, 8))
            return (nt_type_t)other[i].type;
    }
    return NT_UNKNOWN;
}

/* ---- what a card in memory says ---- */

static const nt_info_t *info_of(const card_t *c)
{
    return &nt_types[c->nt.type < NT_TYPES ? c->nt.type : NT_UNKNOWN];
}

bool nt_page_known(const card_t *c, uint32_t page)
{
    for (uint32_t i = 0; i < 4; i++) {
        if (!card_byte_known(c, page * 4 + i))
            return false;
    }
    return true;
}

uint32_t nt_pages_read(const card_t *c)
{
    uint32_t n = 0;

    for (uint32_t p = 0; p < c->nt.pages; p++)
        n += nt_page_known(c, p);
    return n;
}

int nt_auth0(const card_t *c)
{
    const nt_info_t *t = info_of(c);
    uint32_t page, byte;

    if (c->nt.type == NT_ULC)
        page = 42, byte = 0;
    else if (c->nt.type == NT_I2CP1K || c->nt.type == NT_I2CP2K)
        page = 227, byte = 3;
    else if (t->cfg)
        page = t->cfg, byte = 3;
    else
        return -1;
    return card_byte_known(c, page * 4 + byte) ? c->data[page * 4 + byte] : -1;
}

bool nt_locked(const card_t *c)
{
    uint32_t dyn = info_of(c)->dyn;

    for (uint32_t i = 10; i < 12; i++) {
        if (card_byte_known(c, i) && c->data[i])
            return true;
    }
    for (uint32_t i = 0; dyn && i < 3; i++) {
        if (card_byte_known(c, dyn * 4 + i) && c->data[dyn * 4 + i])
            return true;
    }
    return false;
}

bool nt_mirror_on(const card_t *c)
{
    const nt_info_t *t = info_of(c);

    if (!(t->flags & NT_MIRROR) || !card_byte_known(c, t->cfg * 4) || !card_byte_known(c, t->cfg * 4 + 2))
        return false;
    return (c->data[t->cfg * 4] >> 6) && c->data[t->cfg * 4 + 2] > 3;
}

const char *nt_password(const card_t *c)
{
    const nt_info_t *t = info_of(c);
    int first = nt_auth0(c);

    if (first >= 0) {
        if ((uint32_t)first >= c->nt.pages)
            return T("none");
        if (c->nt.type == NT_ULC)
            return T("set");
        uint32_t access = (t->cfg ? t->cfg + 1u : 228u) * 4;
        if (!card_byte_known(c, access))
            return T("set");
        return c->data[access] & 0x80 ? T("read and write") : T("for writing");
    }
    if (t->pwd || c->nt.type == NT_ULC) {
        for (uint32_t p = 0; p < c->nt.pages && p < ULC_PAGES + (t->pwd ? NT_PAGES_MOST : 0); p++) {
            if (p != t->pwd && p != t->pwd + 1u && !nt_page_known(c, p))
                return T("protected");
        }
    }
    return !t->pwd && c->nt.type != NT_ULC && c->nt.type != NT_UNKNOWN ? T("none") : T("unknown");
}

/* byte at of the user memory, -1 past it or unknown */
static int user_byte(const card_t *c, uint32_t at)
{
    uint32_t last = info_of(c)->user_last ? info_of(c)->user_last : c->nt.pages ? c->nt.pages - 1u : 0;
    uint32_t i = NT_USER_FIRST * 4 + at;

    return i < (last + 1u) * 4 && card_byte_known(c, i) ? c->data[i] : -1;
}

bool nt_ndef(const card_t *c, char *out, size_t size)
{
    static const char *const prefixes[] = {"", "http://www.", "https://www.", "http://", "https://", "tel:", "mailto:"};
    uint32_t at = 0, len = 0;
    int tag;

    /* TLVs: 00 nothing, 01 and 02 control, 03 the message */
    for (uint32_t i = 0; i < 8; i++) {
        tag = user_byte(c, at++);
        if (tag == 0)
            continue;
        int n = user_byte(c, at++);
        if (tag < 0 || n < 0 || (tag != 1 && tag != 2 && tag != 3))
            return false;
        len = (uint32_t)n;
        if (n == 0xFF) {
            int h = user_byte(c, at), l = user_byte(c, at + 1);
            if (h < 0 || l < 0)
                return false;
            len = (uint32_t)h << 8 | (uint32_t)l;
            at += 2;
        }
        if (tag == 3)
            break;
        at += len;
    }
    if (tag != 3 || len < 4)
        return false;
    int head = user_byte(c, at), type_len = user_byte(c, at + 1);
    if (head < 0 || (head & 7) != 1 || type_len != 1) /* a well known type */
        return false;
    uint32_t p = at + 2, payload = 0;
    for (uint32_t i = 0; i < (head & 0x10 ? 1u : 4u); i++) { /* short record or not */
        int b = user_byte(c, p++);
        if (b < 0)
            return false;
        payload = payload << 8 | (uint32_t)b;
    }
    int id = head & 0x08 ? user_byte(c, p++) : 0;
    int type = user_byte(c, p++);
    if (id < 0 || !payload || payload > 4096)
        return false;
    p += (uint32_t)id;
    int first = user_byte(c, p);
    size_t o;
    if (type == 'T' && first >= 0 && !(first & 0x80) && (uint32_t)(first & 0x3F) < payload) { /* UTF-8 */
        uint32_t skip = 1u + (uint32_t)(first & 0x3F);
        o = (size_t)ok_snprintf(out, size, T("Text: "));
        p += skip;
        payload -= skip;
    } else if (type == 'U' && first >= 0 && first < (int)(sizeof prefixes / sizeof prefixes[0])) {
        o = (size_t)ok_snprintf(out, size, T("Link: %s"), prefixes[first]);
        p++;
        payload--;
    } else {
        return false;
    }
    for (uint32_t i = 0; i < payload && o + 1 < size; i++) {
        int b = user_byte(c, p + i);
        if (b < 0)
            break;
        out[o++] = b >= 0x20 && b < 0x7F ? (char)b : '?';
    }
    out[o < size ? o : size - 1] = 0;
    return true;
}

const char *nt_fixed(const card_t *c, uint32_t page)
{
    const nt_info_t *t = info_of(c);
    uint32_t last = t->user_last ? t->user_last : c->nt.pages > 16 ? 15u : c->nt.pages ? c->nt.pages - 1u : 0;

    if (page >= c->nt.pages)
        return T("no such page");
    if (page < 2)
        return T("the UID is not changed");
    if (page == 2)
        return T("lock bytes are not edited");
    if (page == 3)
        return T("page 3 is not edited");
    if (page == t->dyn && t->dyn)
        return T("lock bytes are not edited");
    if (page > last)
        return T("configuration is not edited");
    return NULL;
}

const char *nt_edit_page(card_t *c, uint32_t page, const uint8_t data[4])
{
    if (c->kind != CARD_ULTRALIGHT)
        return T("this card has no pages");
    const char *why = nt_fixed(c, page);
    if (!why)
        card_put(c, page * 4, data, 4);
    return why;
}

void nt_text(const card_t *c, bool from_reader, char *out, size_t size)
{
    char hex[3 * ISO_UID_MAX + 1], ndef[24]; /* one line of the card page */
    size_t n;

    card_hex(hex, c->id.uid, c->id.uid_len, ' ');
    n = (size_t)ok_snprintf(out, size, T("%s\nUID %s\n"), info_of(c)->name, hex);
    if (from_reader && n < size)
        n += (size_t)ok_snprintf(out + n, size - n, T("Side: %s\n"), card_side_name(c->side));
    if (n < size)
        n += (size_t)ok_snprintf(out + n, size - n, T("\nPages read: %lu of %u\nPassword: %s\nLocked: %s"),
                              (unsigned long)nt_pages_read(c), c->nt.pages, nt_password(c),
                              nt_locked(c) ? T("yes") : "no");
    if (nt_ndef(c, ndef, sizeof ndef) && n < size)
        ok_snprintf(out + n, size - n, "\n%s", ndef);
}

void nt_status(const card_t *c, bool from_reader, void (*print)(const char *))
{
    char s[100], hex[2 * ISO_UID_MAX + 1];

    ok_snprintf(s, sizeof s, T("type %s"), info_of(c)->name);
    print(s);
    card_hex(hex, c->id.uid, c->id.uid_len, 0);
    ok_snprintf(s, sizeof s, T("uid %s"), hex);
    print(s);
    card_hex(hex, c->id.atqa, 2, 0);
    ok_snprintf(s, sizeof s, T("atqa %s"), hex);
    print(s);
    ok_snprintf(s, sizeof s, T("sak %02X"), c->id.sak);
    print(s);
    if (from_reader) {
        ok_snprintf(s, sizeof s, T("side %s"), card_side_name(c->side));
        print(s);
    }
    ok_snprintf(s, sizeof s, T("pages %lu of %u read"), (unsigned long)nt_pages_read(c), c->nt.pages);
    print(s);
    if (c->nt.has & NT_HAS_VERSION) {
        card_hex(hex, c->nt.version, 8, 0);
        ok_snprintf(s, sizeof s, T("version %s"), hex);
        print(s);
    }
    print(c->nt.has & NT_HAS_SIGNATURE ? T("signature yes") : T("signature no"));
    for (uint32_t i = 0; i < 3; i++) {
        if (c->nt.counter[i]) {
            ok_snprintf(s, sizeof s, T("counter %lu %lu"), (unsigned long)i, (unsigned long)c->nt.counter[i]);
            print(s);
        }
    }
    ok_snprintf(s, sizeof s, T("password %s"), nt_password(c));
    print(s);
    print(nt_locked(c) ? T("locked yes") : T("locked no"));
    memcpy(s, "ndef ", 5);
    if (nt_ndef(c, s + 5, sizeof s - 5))
        print(s);
}

/* ---- the field ---- */

int nt_field_step(nt_field_t *f, uint32_t now, uint32_t reader, const iso_id_t *id)
{
    switch (f->stage) {
    case 0:
        fm_power(reader, false);
        f->t = now;
        f->stage = 1;
        break;
    case 1:
        if (now - f->t >= FM_OFF_MS) {
            fm_power(reader, true);
            f->t = now;
            f->stage = 2;
        }
        break;
    case 2: {
        fm_boot_t b = fm_boot_step(reader, now, f->t, NULL);
        if (b == FM_UP) {
            fm_config(reader);
            f->t = now;
            f->stage = 3;
        } else if (b == FM_ABSENT) {
            fm_power(reader, false);
            f->stage = 0;
            return -1;
        }
        break;
    }
    default:
        if (now - f->t < FM_FIELD_MS)
            break;
        f->stage = 0;
        return !id || iso_reselect(reader, id) ? 1 : -1;
    }
    return 0;
}

/* ---- the password ---- */

static struct {
    bool valid, refused;
    uint8_t uid[ISO_UID_MAX], uid_len, pwd[4];
    int authlim; /* of the card it came with, -1 not known */
} hint;

void ntag_init(void)
{
    memset(&hint, 0, sizeof hint);
}

void ntag_keep(const card_t *c)
{
    const nt_info_t *t;

    if (c->kind != CARD_ULTRALIGHT || !(t = info_of(c))->pwd || !t->cfg || !nt_page_known(c, t->pwd)) {
        hint.valid = false;
        return;
    }
    const uint8_t *pwd = c->data + t->pwd * 4u;
    /* the same one again stays refused */
    bool same = hint.uid_len == c->id.uid_len && !memcmp(hint.uid, c->id.uid, c->id.uid_len) && !memcmp(hint.pwd, pwd, 4);
    hint.refused = same && hint.refused;
    hint.valid = true;
    hint.uid_len = c->id.uid_len;
    memcpy(hint.uid, c->id.uid, sizeof hint.uid);
    memcpy(hint.pwd, pwd, 4);
    uint32_t access = (t->cfg + 1u) * 4;
    hint.authlim = card_byte_known(c, access) ? c->data[access] & 7 : -1;
}

/* the one password there is may go to this card: never where wrong ones are counted */
static bool may_try(const ntag_t *n, const card_t *c)
{
    const nt_info_t *t = info_of(c);

    if (!hint.valid || hint.refused || n->authed || !t->cfg || !(t->flags & NT_WRITE))
        return false;
    if (hint.uid_len != c->id.uid_len || memcmp(hint.uid, c->id.uid, c->id.uid_len))
        return false;
    uint32_t access = (t->cfg + 1u) * 4;
    if (card_byte_known(c, access))
        return !(c->data[access] & 7);
    return hint.authlim <= 0; /* one try when the tag does not tell */
}

static bool auth(ntag_t *n, card_t *c)
{
    const nt_info_t *t = info_of(c);
    uint8_t pack[4] = {0};

    n->authed = iso_nt_auth(n->reader, hint.pwd, pack);
    if (!n->authed) {
        hint.refused = true;
        return false;
    }
    card_put(c, t->pwd * 4u, hint.pwd, 4);
    card_put(c, (t->pwd + 1u) * 4, pack, 4);
    return true;
}

/* ---- reading ---- */

enum { P_FIRST, P_VERSION, P_ULC, P_P38, P_P44, P_P48, P_NOT, P_TYPED, P_PAGES, P_UNLOCK, P_AUTH, P_SIG, P_COUNT };

bool ntag_like(const iso_id_t *id)
{
    return !id->sak && id->uid_len == 7;
}

void ntag_begin(ntag_t *n, card_t *card, bool selected)
{
    memset(n, 0, sizeof *n);
    n->reader = card->side;
    n->id = card->id;
    n->type = NT_UNKNOWN;
    n->reviving = !selected;
    card->kind = CARD_ULTRALIGHT;
    card->nt.type = NT_UNKNOWN;
}

void ntag_identify(ntag_t *n, uint32_t reader, const iso_id_t *id)
{
    memset(n, 0, sizeof *n);
    n->reader = (uint8_t)reader;
    n->id = *id;
    n->type = NT_UNKNOWN;
    n->identify = n->reviving = true;
}

static void revive(ntag_t *n, uint8_t phase)
{
    n->phase = phase;
    n->reviving = true;
    n->field.stage = 0;
}

static void go(ntag_t *n, uint8_t phase)
{
    n->phase = phase;
    n->tries = 0;
}

static mfc_result_t typed(ntag_t *n, card_t *c, nt_type_t type, bool silent)
{
    n->type = (uint8_t)type;
    if (c) {
        c->nt.type = (uint8_t)type;
        c->nt.pages = nt_types[type].pages;
    }
    go(n, P_TYPED);
    if (silent)
        revive(n, P_TYPED);
    return MFC_MORE;
}

/* a command got no good answer: once more, then it counts as refused; either way the field again */
static bool refused(ntag_t *n)
{
    bool yes = ++n->tries >= TRIES;

    revive(n, n->phase);
    return yes;
}

static void refused_go(ntag_t *n, uint8_t next)
{
    go(n, next); /* the field is cycled before it */
    n->field.stage = 0;
}

/* READ, its first page only: the others may have rolled over */
static bool read_page(const ntag_t *n, uint32_t page, uint8_t out[16])
{
    return iso_read(n->reader, (uint8_t)page, out);
}

static uint32_t read_end(const card_t *c)
{
    if (c->nt.type == NT_ULC)
        return ULC_PAGES;
    return c->nt.pages ? c->nt.pages : NT_PAGES_MOST;
}

static void pages_over(ntag_t *n, card_t *c)
{
    if (!c->nt.pages)
        c->nt.pages = n->page;
    go(n, P_AUTH);
}

mfc_result_t ntag_step(ntag_t *n, card_t *c, uint32_t now)
{
    uint8_t d[34], cmd[2];

    if (n->reviving) {
        int r = nt_field_step(&n->field, now, n->reader, &n->id);
        if (r < 0)
            n->away = true;
        if (r <= 0)
            return n->away ? MFC_GONE : MFC_MORE;
        n->reviving = n->away = false;
        if (n->authed) { /* the field was off: once more */
            n->authed = false;
            if (!auth(n, c))
                revive(n, n->phase);
        }
        return MFC_MORE;
    }
    switch (n->phase) {
    case P_FIRST: /* a READ of page 0: what does not answer this is hardly one */
        if (read_page(n, 0, d)) {
            n->first = true;
            go(n, P_VERSION);
        } else if (refused(n)) {
            refused_go(n, P_VERSION);
        }
        break;
    case P_VERSION:
        cmd[0] = 0x60;
        if (iso_nt(n->reader, cmd, 1, d, sizeof d) == 8) {
            if (c) {
                memcpy(c->nt.version, d, 8);
                c->nt.has |= NT_HAS_VERSION;
            }
            return typed(n, c, nt_of_version(d), false);
        }
        if (refused(n)) /* one that answered nothing: with the field on again for whoever asks next */
            refused_go(n, n->first ? P_ULC : P_NOT);
        break;
    case P_ULC: /* only asked: the authentication is not gone on with */
        cmd[0] = 0x1A;
        cmd[1] = 0;
        if (iso_nt(n->reader, cmd, 2, d, sizeof d) == 9 && d[0] == 0xAF)
            return typed(n, c, NT_ULC, true);
        if (refused(n))
            refused_go(n, P_P38);
        break;
    case P_P38:
        if (read_page(n, 38, d)) {
            go(n, P_P44);
        } else if (refused(n)) {
            return typed(n, c, NT_UL, false);
        }
        break;
    case P_NOT:
        return MFC_UNSUPPORTED;
    case P_P44:
        if (read_page(n, 44, d)) {
            go(n, P_P48);
        } else if (refused(n)) {
            return typed(n, c, NT_203, false);
        }
        break;
    case P_P48:
        if (read_page(n, 48, d))
            return typed(n, c, NT_FM11, false);
        if (refused(n))
            return typed(n, c, NT_UNKNOWN, false);
        break;
    case P_TYPED:
        if (n->identify)
            return MFC_DONE;
        n->page = 0;
        go(n, P_PAGES);
        break;
    case P_PAGES: {
        const nt_info_t *t = info_of(c);
        if (n->page >= read_end(c)) {
            pages_over(n, c);
            break;
        }
        if (read_page(n, n->page, d)) {
            /* password and PACK read as 00: they are not known from that */
            if (!t->pwd || (n->page != t->pwd && n->page != t->pwd + 1u))
                card_put(c, n->page * 4u, d, 4);
            n->page++;
            n->tries = 0;
        } else if (refused(n)) { /* the field is cycled next, whatever follows */
            if (may_try(n, c))
                go(n, P_UNLOCK);
            else
                pages_over(n, c);
        }
        break;
    }
    case P_UNLOCK:
        go(n, P_PAGES); /* from the same page: refused again is the end */
        if (!auth(n, c))
            revive(n, P_PAGES);
        break;
    case P_AUTH: { /* protected for writing only: the password is checked so that it can be kept */
        int first = nt_auth0(c);
        go(n, P_SIG);
        if (first >= 0 && (uint32_t)first < c->nt.pages && may_try(n, c) && !auth(n, c))
            revive(n, P_SIG);
        break;
    }
    case P_SIG:
        cmd[0] = 0x3C;
        cmd[1] = 0;
        if (!(info_of(c)->flags & NT_SIG)) {
            go(n, P_COUNT);
        } else if (iso_nt(n->reader, cmd, 2, d, sizeof d) == 32) {
            memcpy(c->nt.signature, d, 32);
            c->nt.has |= NT_HAS_SIGNATURE;
            go(n, P_COUNT);
        } else if (refused(n)) {
            refused_go(n, P_COUNT);
        }
        break;
    default: {
        const nt_info_t *t = info_of(c);
        uint32_t i = n->counter;
        if (t->flags & NT_CNT1) { /* only if it is on and not behind the password */
            uint32_t at = (t->cfg + 1u) * 4;
            if (i || !card_byte_known(c, at) || !(c->data[at] & 0x10) || ((c->data[at] & 0x08) && !n->authed))
                return MFC_DONE;
            i = 2;
        } else if (!(t->flags & NT_CNT3) || i > 2) {
            return MFC_DONE;
        }
        cmd[0] = 0x39;
        cmd[1] = (uint8_t)i;
        if (iso_nt(n->reader, cmd, 2, d, sizeof d) == 3) {
            c->nt.counter[i] = (uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16;
            n->counter++;
            n->tries = 0;
        } else if (refused(n)) {
            n->counter++;
            n->tries = 0;
        }
        break;
    }
    }
    return MFC_MORE;
}

uint32_t ntag_percent(const ntag_t *n, const card_t *c)
{
    if (n->phase < P_PAGES)
        return 0;
    uint32_t end = read_end(c);

    return n->phase > P_UNLOCK || n->page >= end ? 99u : n->page * 99u / end;
}
