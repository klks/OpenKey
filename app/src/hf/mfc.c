/* SPDX-License-Identifier: MIT */
/* Keys: docs/spec/reader_hf.md section 6 and ql88_huid.md. Layout and access bits: MF1S50.
 * A failed exchange counts only once the card has been selected again, so that a card that was
 * taken away is not mistaken for one that refuses. */
#include "mfc.h"

#include <stdio.h>
#include <string.h>

#include "iso14443a.h"
#include "keylist.h"
#include "text.h"

#define LOSSES 3u /* a step that loses the card this often has failed */
#define TRIES  2u
/* list keys above which a sector takes seconds: the backdoor is tried before them */
#define DOOR_LIST 100u
#define DOOR_BLOCKS 64u /* of a 1K */

const mfc_key_t mfc_keys[MFC_KEYS] = {
    {{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, KEY_ANY, KEY_PUBLIC, "factory"},
    {{0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, KEY_ANY, KEY_PUBLIC, "zeros"},
    {{0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5}, KEY_ANY, KEY_PUBLIC, "MAD A"},
    {{0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5}, KEY_ANY, KEY_PUBLIC, "common B"},
    {{0x01, 0x02, 0x03, 0x04, 0x05, 0x06}, KEY_ANY, KEY_PUBLIC, "123456"},
    {{0xCE, 0xD0, 0xCF, 0xC1, 0xBB, 0xBF}, KEY_ANY, KEY_VENDOR, "vendor"},
    {{0x26, 0x12, 0xC6, 0xDE, 0x84, 0xCA}, KEY_18, KEY_PUBLIC, "QL88 17 A"},
    {{0x70, 0x7B, 0x11, 0xFC, 0x14, 0x81}, KEY_18, KEY_PUBLIC, "QL88 17 B"},
    {{0x75, 0xCC, 0xB5, 0x9C, 0x9B, 0xED}, KEY_18, KEY_PUBLIC, "EV1 17 A"},
    {{0x4B, 0x79, 0x1B, 0xEA, 0x7B, 0xCC}, KEY_18, KEY_PUBLIC, "EV1 17 B"},
    {{0x5C, 0x8F, 0xF9, 0x99, 0x0D, 0xA2}, KEY_18, KEY_PUBLIC, "EV1 16 A"},
    {{0xD0, 0x1A, 0xFE, 0xEB, 0x89, 0x0A}, KEY_18, KEY_PUBLIC, "EV1 16 B"},
    {{0x15, 0x85, 0x92, 0x81, 0x29, 0x05}, KEY_CALC, KEY_VENDOR, "from UID"},
    {{0x44, 0x3A, 0x4B, 0xCC, 0xDC, 0x8E}, KEY_CALC, KEY_VENDOR, "HUID"},
    {{0x33, 0xA3, 0xB4, 0x66, 0xCD, 0xE8}, KEY_CALC, KEY_VENDOR, "QL88"},
};

const mfc_type_t mfc_types[MFC_TYPES] = {
    {"4K", 40, 255}, {"2K", 32, 127}, {"1K, 18 sectors", 18, 71}, {"1K", 16, 63}, {"Mini", 5, 19}};

const uint8_t mfc_maker_keys[MFC_MAKER_KEYS][6] = {
    {0xA3, 0x96, 0xEF, 0xA4, 0xE2, 0x4F},
    {0xA3, 0x16, 0x67, 0xA8, 0xCE, 0xC1},
    {0x51, 0x8B, 0x33, 0x54, 0xE7, 0x60},
    {0x73, 0xB9, 0x83, 0x6C, 0xF1, 0x68}, /* not verified */
};

const char *const mfc_chip_names[MFC_CHIPS] = {"", "FM11RF08S", "FM11RF08 AV", "FM11RF08S-7B", "FM11RF08",
                                              "FM11RF08-7B", "FM11RF32N"};

mfc_chip_t mfc_chip(const uint8_t b[16], uint8_t sak)
{
    if (sak == 0x18)
        return !memcmp(b + 5, "\x18\x02\x00" "FDS70V01", 11) ? CHIP_32N : CHIP_NONE;
    if (sak != 0x08)
        return CHIP_NONE;
    if (b[5] == 0x08 && b[6] == 0x04 && !b[7]) {
        if (b[15] == 0x90 && b[8] >= 3 && b[8] <= 5)
            return CHIP_08S;
        if (b[15] == 0x91 && (b[8] == 3 || b[8] == 4))
            return CHIP_08_AV;
        if (b[15] == 0x98 && (b[8] == 4 || b[8] == 5))
            return CHIP_08S;
        if (b[15] == 0x1D && b[8] >= 1 && b[8] <= 3)
            return CHIP_08;
    }
    if (!memcmp(b + 5, "\x00\x03\x00\x10", 4) && b[15] == 0x90)
        return CHIP_08S_7B;
    if (!memcmp(b + 5, "\x00\x01\x00\x10", 4) && b[15] == 0x1D)
        return CHIP_08_7B;
    return CHIP_NONE;
}

/* result bit 7 first: which input bit goes there */
static uint8_t exchange_bits(uint8_t v, const uint8_t from[8])
{
    uint8_t out = 0;

    for (uint32_t i = 0; i < 8; i++)
        out = (uint8_t)(out << 1 | ((v >> from[i]) & 1));
    return out;
}

void mfc_uid_key(const uint8_t uid4[4], const uint8_t fixed[6], uint8_t key[6])
{
    static const uint8_t p04[8] = {6, 7, 4, 5, 2, 3, 0, 1}, p1[8] = {6, 4, 2, 0, 7, 5, 3, 1},
                         p235[8] = {7, 2, 1, 0, 3, 6, 5, 4};
    static const uint8_t *const p[6] = {p04, p1, p235, p235, p04, p235};
    uint8_t m[6] = {uid4[0], uid4[1], uid4[2], uid4[3], 0, 0}, k = 0;

    m[4] = (uint8_t)(uid4[0] ^ uid4[1] ^ uid4[2] ^ uid4[3]);
    for (uint32_t i = 0; i < 6; i++) {
        k ^= (uint8_t)(exchange_bits(m[i], p[i]) ^ fixed[i]);
        key[i] = k;
    }
}

uint32_t mfc_first_block(uint32_t s)
{
    return s < 32 ? s * 4 : 128 + (s - 32) * 16;
}

uint32_t mfc_blocks(uint32_t s)
{
    return s < 32 ? 4 : 16;
}

bool mfc_access(const uint8_t b[3], uint8_t cond[4])
{
    uint32_t c1 = b[1] >> 4, c2 = b[2] & 0xFu, c3 = b[2] >> 4;

    if (!mfc_trailer_ok(b))
        return false;
    for (uint32_t g = 0; g < 4; g++)
        cond[g] = (uint8_t)(((c1 >> g) & 1) << 2 | ((c2 >> g) & 1) << 1 | ((c3 >> g) & 1));
    return true;
}

/* trailer conditions 000, 001, 010: key B can be read, so it is data */
static bool b_is_data(uint8_t cond)
{
    return cond <= 2;
}

static uint32_t trailer_at(uint32_t s)
{
    return (mfc_first_block(s) + mfc_blocks(s) - 1) * 16;
}

static uint32_t sector_count(const card_t *c)
{
    return c->kind == CARD_CLASSIC ? mfc_types[c->type].sectors : 0;
}

static bool sector_read(const card_t *c, uint32_t s)
{
    uint32_t first = mfc_first_block(s) * 16, trailer = trailer_at(s);

    for (uint32_t i = first; i < trailer; i++) {
        if (!card_byte_known(c, i))
            return false;
    }
    return card_byte_known(c, trailer + 6);
}

uint32_t mfc_sectors_read(const card_t *c)
{
    uint32_t n = 0;

    for (uint32_t s = 0; s < sector_count(c); s++)
        n += sector_read(c, s);
    return n;
}

uint32_t mfc_keys_found(const card_t *c)
{
    uint32_t n = 0;

    for (uint32_t s = 0; s < sector_count(c); s++)
        n += (c->found[s] & 1u) + (c->found[s] >> 1 & 1u);
    return n;
}

uint32_t mfc_keys_readable(const card_t *c)
{
    uint32_t n = 0;

    for (uint32_t s = 0; s < sector_count(c); s++)
        n += c->readable_b[s];
    return n;
}

uint32_t mfc_maker_sectors(const card_t *c)
{
    uint32_t n = 0;

    for (uint32_t s = 0; s < sector_count(c); s++)
        n += mfc_by_maker(c, s);
    return n;
}

uint32_t mfc_maker_unkeyed(const card_t *c)
{
    uint32_t n = 0;

    for (uint32_t s = 0; s < sector_count(c); s++)
        n += mfc_by_maker(c, s) && !((c->found[s] & 1u) && ((c->found[s] & 2u) || c->readable_b[s]));
    return n;
}

static bool marked(const uint8_t *bits, uint32_t s)
{
    return bits[s / 8] >> (s % 8) & 1;
}

/* bits: one per sector, n of them */
static void list_sectors(const uint8_t *bits, uint32_t n, char out[MFC_LIST])
{
    uint32_t o = 0;

    out[0] = 0;
    for (uint32_t i = 0; i < n && o + 8 < MFC_LIST; i++) {
        if (!marked(bits, i))
            continue;
        uint32_t k = i;
        while (k + 1 < n && marked(bits, k + 1))
            k++;
        o += (uint32_t)ok_snprintf(out + o, MFC_LIST - o, k > i ? "%s%u-%u" : "%s%u", o ? " " : "", (unsigned)i,
                                (unsigned)k);
        i = k;
    }
}

void mfc_maker_list(const card_t *c, char out[MFC_LIST])
{
    list_sectors(c->maker, sector_count(c), out);
}

void mfc_gen1a_list(const card_t *c, char out[MFC_LIST])
{
    uint32_t n = sector_count(c);

    list_sectors(c->gen1a, n < 8 * sizeof c->gen1a ? n : 8 * sizeof c->gen1a, out);
}

void mfc_keys_from_trailer(card_t *c, uint32_t s)
{
    uint32_t t = trailer_at(s);
    uint8_t cond[4];
    bool data = card_byte_known(c, t + 6) && card_byte_known(c, t + 7) && card_byte_known(c, t + 8) &&
                mfc_access(c->data + t + 6, cond) && b_is_data(cond[3]);

    c->found[s] = c->readable_b[s] = 0;
    for (uint32_t slot = 0; slot < 2; slot++) {
        uint32_t at = t + (slot ? 10 : 0), n = 0;
        while (n < 6 && card_byte_known(c, at + n))
            n++;
        if (n < 6)
            continue;
        if (slot && data) {
            c->readable_b[s] = 1;
        } else {
            memcpy(c->key[s][slot], c->data + at, 6);
            c->found[s] |= (uint8_t)(1u << slot);
        }
    }
}

void mfc_keys_from_trailers(card_t *c)
{
    for (uint32_t s = 0; s < sector_count(c); s++)
        mfc_keys_from_trailer(c, s);
}

/* ---- reading ---- */

enum { PHASE_PROBE, PHASE_KEYS, PHASE_DATA, PHASE_MAKER, PHASE_DOOR, PHASE_DOOR_END };

static const uint8_t *key_of(mfc_t *m, uint32_t line)
{
    if (line >= MFC_KEYS) {
        if (!keylist_key(line - MFC_KEYS, m->user_key))
            memset(m->user_key, 0xFF, sizeof m->user_key);
        return m->user_key;
    }
    return mfc_keys[line].use == KEY_CALC ? m->calc[line - MFC_SOURCE_LINE] : mfc_keys[line].key;
}

static void add_line(mfc_t *m, uint32_t line)
{
    for (uint32_t i = 0; i < m->count; i++) {
        if (m->order[i] == line)
            return;
    }
    m->order[m->count++] = (uint16_t)line;
}

static uint32_t cand_count(const mfc_t *m)
{
    return (uint32_t)m->count + m->user;
}

static uint32_t cand_line(const mfc_t *m)
{
    return m->cand < m->count ? m->order[m->cand] : MFC_KEYS + m->cand - m->count;
}

/* a key of the list that was moved to the front */
static bool cand_tried(const mfc_t *m)
{
    for (uint32_t i = 0; m->cand >= m->count && i < m->count; i++) {
        if (m->order[i] == cand_line(m))
            return true;
    }
    return false;
}

static void data_begin(mfc_t *m)
{
    m->phase = PHASE_DATA;
    m->block = m->tried = m->tries = 0;
    m->in = false;
}

/* keys that opened something first; the 18-sector keys only there, first on sectors 16 and 17 */
static void sector_begin(mfc_t *m, const card_t *c)
{
    bool eighteen = mfc_types[c->type].sectors == 18;

    m->count = 0;
    for (uint32_t i = 0; i < m->n_found; i++)
        add_line(m, m->found[i]);
    for (uint32_t pass = 0; pass < 2; pass++) {
        uint8_t use = eighteen && (m->sector >= 16) == (pass == 0) ? KEY_18 : KEY_ANY;
        for (uint32_t i = 0; i < MFC_KEYS; i++) {
            if (mfc_keys[i].use == use)
                add_line(m, i);
        }
    }
    /* calculated last; the two blanks only have 4-byte UIDs */
    if (c->id.uid_len == 4 && eighteen)
        add_line(m, MFC_QL88_LINE);
    add_line(m, MFC_SOURCE_LINE);
    if (c->id.uid_len == 4) {
        add_line(m, MFC_HUID_LINE);
        add_line(m, MFC_QL88_LINE);
    }
    m->phase = PHASE_KEYS;
    m->cand = m->slot = m->block = m->tried = m->tries = 0;
    m->in = false;
    if ((c->found[m->sector] | (c->readable_b[m->sector] ? 2u : 0u)) == 3) /* both from the backdoor */
        data_begin(m);
}

void mfc_begin(mfc_t *m, card_t *card)
{
    memset(m, 0, sizeof *m);
    m->selected = true;
    m->logged = -1;
    m->user = (uint16_t)keylist_count();
    for (uint32_t i = 0; i < MFC_CALC; i++)
        mfc_uid_key(card->id.uid + card->id.uid_len - 4, mfc_keys[MFC_SOURCE_LINE + i].key, m->calc[i]);
}

/* ---- what is left, with the chip maker's key: one login a card to find it ---- */

/* the first sector from m->sector on that is not read; none: the end */
static void maker_sector(mfc_t *m, const card_t *c, mfc_result_t *r)
{
    while (m->sector < mfc_types[c->type].sectors && sector_read(c, m->sector))
        m->sector++;
    if (m->sector >= mfc_types[c->type].sectors)
        *r = MFC_DONE;
    m->block = m->tries = 0;
    m->in = m->selected = false;
}

static bool all_read(const card_t *c)
{
    return mfc_sectors_read(c) == mfc_types[c->type].sectors;
}

/* a 1K with a 4-byte UID, once a pass */
static bool door_due(const mfc_t *m, const card_t *c)
{
    return !m->door_tried && mfc_types[c->type].sectors == 16 && c->id.uid_len == 4;
}

static void door_begin(mfc_t *m, bool early)
{
    m->phase = PHASE_DOOR;
    m->door_tried = true;
    m->door_early = early;
    m->door_open = false;
    m->block = 0;
}

/* the key search is over: what is left */
static void rest_begin(mfc_t *m, const card_t *c, mfc_result_t *r)
{
    if (all_read(c)) {
        *r = MFC_DONE;
    } else if (door_due(m, c)) {
        door_begin(m, false);
    } else {
        m->phase = PHASE_MAKER;
        m->maker = m->sector = m->block = m->tries = 0;
        m->in = false;
    }
}

static void next_sector(mfc_t *m, const card_t *c, mfc_result_t *r)
{
    if (++m->sector < mfc_types[c->type].sectors)
        sector_begin(m, c);
    else
        rest_begin(m, c, r);
}

/* the backdoor is done with: on with what was interrupted */
static void door_over(mfc_t *m, const card_t *c, mfc_result_t *r)
{
    m->tries = 0;
    if (!m->door_early || all_read(c)) {
        rest_begin(m, c, r);
        return;
    }
    m->phase = PHASE_KEYS; /* at the same key */
    if ((c->found[m->sector] | (c->readable_b[m->sector] ? 2u : 0u)) == 3)
        data_begin(m);
}

/* the wake-up, or one block; false: no answer */
static bool door_step(mfc_t *m, card_t *c)
{
    uint8_t data[16];

    if (!m->door_open) {
        iso_halt(c->side);
        uint32_t woken = iso_backdoor(c->side);
        m->door_open = woken == 1;
        if (woken == 2) /* a Gen1b: the field again, nothing else first */
            m->phase = PHASE_DOOR_END;
        return woken != 0;
    }
    if (m->block >= DOOR_BLOCKS) {
        m->phase = PHASE_DOOR_END;
        return true;
    }
    if (!iso_read(c->side, m->block, data))
        return false;
    uint32_t s = m->block / 4u;
    if (!sector_read(c, s))
        c->gen1a[s / 8] |= (uint8_t)(1u << (s % 8));
    card_put(c, m->block * 16u, data, 16);
    if (m->block % 4 == 3) /* stored keys, A too */
        mfc_keys_from_trailer(c, s);
    m->losses = m->tries = 0;
    m->block++;
    return true;
}

static void maker_mark(card_t *c, uint32_t s)
{
    c->maker[s / 8] |= (uint8_t)(1u << (s % 8));
}

/* one login or one read; false: the card refused or did not answer */
static bool maker_step(mfc_t *m, card_t *c, mfc_result_t *r)
{
    uint32_t s = m->sector, n = mfc_blocks(s), first = mfc_first_block(s);
    uint8_t data[16];

    if (!m->in) {
        uint32_t nt;
        m->in = iso_soft_login(c->side, &m->soft, false, ISO_MAKER, (uint8_t)first, mfc_maker_keys[m->maker],
                               c->id.uid + c->id.uid_len - 4, &nt) == ISO_SOFT_OK;
        return m->in;
    }
    if (!m->maker_works) { /* block 0 first: it names the chip */
        if (!iso_soft_read(c->side, &m->soft, 0, data))
            return false;
        m->maker_works = true;
        m->losses = m->tries = 0;
        c->chip = (uint8_t)mfc_chip(data, c->id.sak);
        if (!card_byte_known(c, 0)) {
            card_put(c, 0, data, 16);
            maker_mark(c, 0);
        }
        if (sector_read(c, 0))
            maker_sector(m, c, r);
        return true;
    }
    for (; m->block < n; m->block++) {
        uint32_t at = (first + m->block) * 16;
        if (!card_byte_known(c, m->block == n - 1 ? at + 6 : at))
            break;
    }
    if (m->block >= n) {
        m->sector++;
        maker_sector(m, c, r);
        return true;
    }
    if (!iso_soft_read(c->side, &m->soft, (uint8_t)(first + m->block), data))
        return false;
    if (m->block == n - 1) /* the keys come as zeros: only the access bits are kept */
        card_put(c, (first + m->block) * 16 + 6, data + 6, 4);
    else
        card_put(c, (first + m->block) * 16, data, 16);
    maker_mark(c, s);
    m->losses = m->tries = 0;
    m->block++;
    return true;
}

/* the next key slot that is still open */
static void next_slot(mfc_t *m, const card_t *c)
{
    uint32_t done = c->found[m->sector] | (c->readable_b[m->sector] ? 2u : 0u);

    do {
        if (++m->slot > 1) {
            m->slot = 0;
            m->cand++;
        }
    } while (m->cand < cand_count(m) && ((done >> m->slot & 1) || cand_tried(m)));
    if (done == 3 || m->cand >= cand_count(m))
        data_begin(m);
}

static void found_key(mfc_t *m, card_t *c, uint32_t line)
{
    uint32_t s = m->sector, i;

    memcpy(c->key[s][m->slot], key_of(m, line), 6);
    c->found[s] |= (uint8_t)(1u << m->slot);
    card_put(c, trailer_at(s) + (m->slot ? 10 : 0), c->key[s][m->slot], 6);
    for (i = 0; i < m->n_found && m->found[i] != line; i++) {
    }
    if (i == m->n_found && i < MFC_LINES - MFC_KEYS) /* order[] keeps room for the built in ones */
        m->found[m->n_found++] = (uint16_t)line;
}

/* the access bits, and key B where it is data; the zeros in place of the keys are never kept */
static void trailer_in(mfc_t *m, card_t *c, const uint8_t t[16])
{
    uint8_t cond[4];
    uint32_t at = trailer_at(m->sector);

    card_put(c, at + 6, t + 6, 4);
    if (mfc_access(t + 6, cond) && b_is_data(cond[3])) {
        c->readable_b[m->sector] = 1;
        c->found[m->sector] &= 1;
        card_put(c, at + 10, t + 10, 6);
    }
}

static void probe_next(mfc_t *m, card_t *c, bool exists, mfc_result_t *r)
{
    m->tries = 0;
    if (!m->probe) {
        if (exists)
            m->probe = 1;
        else
            *r = MFC_UNSUPPORTED;
    } else if (exists) {
        c->kind = CARD_CLASSIC;
        c->type = (uint8_t)(m->probe - 1);
        m->sector = 0;
        sector_begin(m, c);
    } else if (++m->probe > MFC_TYPES) {
        *r = MFC_UNSUPPORTED;
    }
}

/* the card refused: it has been selected again since */
static void refused(mfc_t *m, card_t *c, mfc_result_t *r)
{
    m->losses = 0;
    switch (m->phase) {
    case PHASE_PROBE:
        if (++m->tries >= TRIES)
            probe_next(m, c, false, r);
        break;
    case PHASE_KEYS:
        if (m->in) { /* logged in but no trailer: once more */
            m->in = false;
            if (++m->tries < TRIES)
                break;
            if (!m->slot) /* a key A still counts, a key B that is data does not */
                found_key(m, c, cand_line(m));
        }
        m->tries = 0;
        next_slot(m, c);
        break;
    case PHASE_MAKER:
        if (!m->maker_works) { /* one login a key */
            m->in = false;
            if (++m->maker >= MFC_MAKER_KEYS)
                *r = MFC_DONE;
        } else if (++m->tries >= TRIES) {
            m->tries = 0;
            if (m->in) { /* a block that is not given */
                m->block++;
            } else { /* no login to this sector */
                m->sector++;
                maker_sector(m, c, r);
            }
            m->in = false;
        } else {
            m->in = false;
        }
        break;
    case PHASE_DOOR:
        if (!m->door_open && !m->block && !m->tries) /* no Gen1a: nothing more is sent */
            door_over(m, c, r);
        else if (++m->tries >= TRIES) /* it was woken: the field again */
            m->phase = PHASE_DOOR_END;
        break;
    default:
        if (++m->tries >= TRIES) {
            m->tried |= (uint8_t)(1u << m->logged);
            m->tries = 0;
        }
        m->logged = -1;
    }
}

/* one login or one read; false: the card refused or did not answer */
static bool data_step(mfc_t *m, card_t *c, mfc_result_t *r)
{
    uint32_t s = m->sector, n = mfc_blocks(s), block = mfc_first_block(s) + m->block;
    const uint8_t *uid4 = c->id.uid + c->id.uid_len - 4;
    uint32_t at = block * 16, allowed = c->found[s];
    uint8_t cond[4];

    if (m->block >= n - 1) {
        m->selected = false; /* no login is carried into the next sector */
        m->logged = -1;
        next_sector(m, c, r);
        return true;
    }
    uint32_t t = trailer_at(s);
    if (card_byte_known(c, t + 6) && mfc_access(c->data + t + 6, cond)) {
        uint8_t k = cond[n == 4 ? m->block : m->block / 5];
        allowed &= k == 7 ? 0u : k == 3 || k == 5 ? 2u : 3u;
    }
    allowed &= ~(uint32_t)m->tried;
    if (card_byte_known(c, at) || !allowed) {
        m->block++;
        m->tried = m->tries = 0;
        return true;
    }
    int slot = m->logged >= 0 && (allowed >> m->logged & 1) ? m->logged : (allowed & 1 ? 0 : 1);
    if (m->logged != slot) {
        if (m->logged >= 0) { /* select again before the other key */
            m->selected = false;
            m->logged = -1;
            return true;
        }
        m->logged = (int8_t)slot; /* on failure: the slot that did */
        return iso_login(c->side, (uint32_t)slot, (uint8_t)(mfc_first_block(s) + n - 1), c->key[s][slot], uid4);
    }
    uint8_t data[16];
    if (!iso_read(c->side, (uint8_t)block, data))
        return false;
    card_put(c, at, data, 16);
    m->losses = 0;
    m->block++;
    m->tried = m->tries = 0;
    return true;
}

mfc_result_t mfc_step(mfc_t *m, card_t *c)
{
    mfc_result_t r = MFC_MORE;
    bool ok = true;

    if (!m->selected) {
        if (!iso_reselect(c->side, &c->id)) {
            if (m->phase == PHASE_DOOR_END && !m->block && !m->tries)
                m->phase = PHASE_DOOR; /* no 43 because the card left: woken again when it is back */
            /* the last failure may have been the card leaving: try it again, but not for ever */
            if (m->failed && ++m->losses < LOSSES) {
                m->failed = false;
                m->in = false;
                m->logged = -1;
            }
            return MFC_GONE;
        }
        m->selected = true;
        if (m->failed) {
            m->failed = false;
            refused(m, c, &r);
            if (m->phase == PHASE_DOOR_END) {
                m->selected = false;
                return MFC_CYCLE;
            }
        } else {
            m->logged = -1;
            if (m->phase == PHASE_MAKER)
                m->in = false; /* selecting ends its session */
        }
        m->door_open = false; /* and the backdoor */
        return r;
    }

    if (m->phase == PHASE_PROBE) {
        uint8_t block = m->probe ? mfc_types[m->probe - 1].last_block : 0;
        ok = iso_block_exists(c->side, block);
        if (ok) {
            m->losses = 0;
            m->selected = false;
            probe_next(m, c, true, &r);
        }
    } else if (m->phase == PHASE_DOOR) {
        ok = door_step(m, c);
        if (m->phase == PHASE_DOOR_END) {
            m->selected = false;
            return MFC_CYCLE;
        }
    } else if (m->phase == PHASE_DOOR_END) { /* selected again: the same UID */
        door_over(m, c, &r);
    } else if (m->phase == PHASE_KEYS && !m->in && m->user > DOOR_LIST && m->cand >= m->count && door_due(m, c) &&
               !c->found[m->sector] && !c->readable_b[m->sector]) {
        door_begin(m, true);
    } else if (m->phase == PHASE_KEYS) {
        uint32_t line = cand_line(m), trailer = mfc_first_block(m->sector) + mfc_blocks(m->sector) - 1;
        if (!m->in) {
            ok = iso_login(c->side, m->slot, (uint8_t)trailer, key_of(m, line),
                           c->id.uid + c->id.uid_len - 4);
            m->in = ok;
        } else {
            uint8_t t[16];
            ok = iso_read(c->side, (uint8_t)trailer, t);
            if (ok) {
                m->losses = m->tries = 0;
                m->in = false;
                m->selected = false;
                found_key(m, c, line);
                trailer_in(m, c, t);
                next_slot(m, c);
            }
        }
    } else if (m->phase == PHASE_DATA) {
        ok = data_step(m, c, &r);
    } else {
        ok = maker_step(m, c, &r);
    }
    if (!ok) {
        m->failed = true;
        m->selected = false;
    }
    return r;
}

uint32_t mfc_percent(const mfc_t *m, const card_t *c)
{
    if (c->kind != CARD_CLASSIC)
        return 0;
    bool amid = m->door_early && (m->phase == PHASE_DOOR || m->phase == PHASE_DOOR_END);
    if (m->phase >= PHASE_MAKER && !amid)
        return 99;
    uint32_t in = 0; /* of the sector: a long list takes its time */
    if (m->user)
        in = m->phase == PHASE_KEYS || amid ? m->cand * 100u / cand_count(m) : 100u;
    uint32_t done = (m->sector * 100u + in) / mfc_types[c->type].sectors;
    return done < 99 ? done : 99; /* the maker's phase may follow */
}
