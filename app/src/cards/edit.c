/* SPDX-License-Identifier: MIT */
/* Layout and access conditions: MF1S50 and MF1S70 data sheets. */
#include "edit.h"
#include "lf_id.h"

#include <stdio.h>
#include <string.h>

#include "mfc.h"
#include "sim_lf.h"
#include "text.h"

#define UID_4_MARK 0x88u /* a 4-byte UID cannot start with it: it announces a longer one */

const char edit_final[] = "the access bits could never be changed again";

static uint32_t sectors(const card_t *c)
{
    return mfc_types[c->type].sectors;
}

static uint32_t blocks(const card_t *c)
{
    return mfc_first_block(sectors(c) - 1) + mfc_blocks(sectors(c) - 1);
}

static uint32_t trailer_block(uint32_t s)
{
    return mfc_first_block(s) + mfc_blocks(s) - 1;
}

static bool known(const card_t *c, uint32_t at, uint32_t n)
{
    while (n && card_byte_known(c, at))
        at++, n--;
    return !n;
}

void edit_access_bytes(const uint8_t cond[4], uint8_t out[3])
{
    uint32_t c1 = 0, c2 = 0, c3 = 0;

    for (uint32_t g = 0; g < 4; g++) {
        c1 |= (cond[g] >> 2 & 1u) << g;
        c2 |= (cond[g] >> 1 & 1u) << g;
        c3 |= (cond[g] & 1u) << g;
    }
    out[0] = (uint8_t)((~c2 & 15u) << 4 | (~c1 & 15u));
    out[1] = (uint8_t)(c1 << 4 | (~c3 & 15u));
    out[2] = (uint8_t)(c3 << 4 | c2);
}

bool edit_is_final(uint32_t cond)
{
    return cond != 1 && cond != 3 && cond != 5;
}

void edit_words(uint32_t cond, bool trailer, char *out, size_t size)
{
    /* data blocks: read, write, increment, decrement */
    static const char *const data[8][4] = {
        {"A|B", "A|B", "A|B", "A|B"}, {"A|B", "-", "-", "A|B"}, {"A|B", "-", "-", "-"}, {"B", "B", "-", "-"},
        {"A|B", "B", "-", "-"},       {"B", "-", "-", "-"},     {"A|B", "B", "B", "A|B"}, {"-", "-", "-", "-"}};
    /* trailer: write key A, read access, write access, read key B, write key B */
    static const char *const tail[8][5] = {
        {"A", "A", "-", "A", "A"},   {"A", "A", "A", "A", "A"},   {"-", "A", "-", "A", "-"},
        {"B", "A|B", "B", "-", "B"}, {"B", "A|B", "-", "-", "B"}, {"-", "A|B", "B", "-", "-"},
        {"-", "A|B", "-", "-", "-"}, {"-", "A|B", "-", "-", "-"}};

    cond &= 7u;
    if (trailer) {
        const char *const *t = tail[cond];
        ok_snprintf(out, size, T("key A: write %s\naccess: read %s, write %s\nkey B: read %s, write %s"), t[0], t[1],
                 t[2], t[3], t[4]);
    } else {
        const char *const *d = data[cond];
        ok_snprintf(out, size, T("read %s, write %s\nadd %s, subtract %s"), d[0], d[1], d[2], d[3]);
    }
}

void edit_new(card_t *c, edit_new_t kind)
{
    static const uint8_t uid[4] = {1, 2, 3, 4};
    static const uint8_t trailer[16] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x07,
                                        0x80, 0x69, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    static const uint8_t zeros[16];

    memset(c, 0, sizeof *c);
    if (kind == NEW_EM4100) {
        c->kind = CARD_EM4100;
        c->khz = 125;
        c->periods = 64;
        return;
    }
    if (kind == NEW_HID) {
        c->kind = CARD_HID;
        c->hid = hid_26(0, 0);
        return;
    }
    if (kind == NEW_FDXB) {
        c->kind = CARD_FDXB;
        return;
    }
    if (kind == NEW_NSC) {
        c->kind = CARD_NSC;
        return;
    }
    if (kind == NEW_SID || kind == NEW_GID) {
        lfid_new(c, kind == NEW_SID ? CARD_SID : CARD_GID);
        return;
    }
    c->kind = CARD_CLASSIC;
    c->type = (uint8_t)(kind == NEW_4K ? MFC_4K : MFC_1K);
    memcpy(c->id.uid, uid, sizeof uid);
    c->id.uid_len = 4;
    c->id.sak = kind == NEW_4K ? 0x18 : 0x08;
    c->id.atqa[0] = kind == NEW_4K ? 0x02 : 0x04;
    for (uint32_t s = 0; s < sectors(c); s++) {
        for (uint32_t b = mfc_first_block(s); b < trailer_block(s); b++)
            card_put(c, b * 16, zeros, 16);
        card_put(c, trailer_block(s) * 16, trailer, 16);
    }
    /* a Gen1a answers with the SAK and ATQA of block 0 */
    uint8_t first[8] = {1, 2, 3, 4, 1 ^ 2 ^ 3 ^ 4, c->id.sak, c->id.atqa[0], c->id.atqa[1]};
    card_put(c, 0, first, sizeof first);
    mfc_keys_from_trailers(c);
}

bool edit_has_uid_keys(const card_t *c)
{
    if (c->kind != CARD_CLASSIC)
        return false;
    for (uint32_t i = 0; i < MFC_CALC; i++) {
        uint8_t key[6];
        mfc_uid_key(c->id.uid + c->id.uid_len - 4, mfc_keys[MFC_SOURCE_LINE + i].key, key);
        for (uint32_t s = 0; s < sectors(c); s++) {
            if (((c->found[s] & 1) && !memcmp(c->key[s][0], key, 6)) ||
                ((c->found[s] & 2) && !memcmp(c->key[s][1], key, 6)))
                return true;
        }
    }
    return false;
}

static const char *not_13(const card_t *c)
{
    return c->kind == CARD_CLASSIC || c->kind == CARD_OTHER ? NULL : T("this card has none");
}

const char *edit_uid(card_t *c, const uint8_t *uid, uint32_t n)
{
    if (not_13(c))
        return not_13(c);
    if (n != c->id.uid_len)
        return T("the UID keeps its length");
    if (n == 4 && uid[0] == UID_4_MARK)
        return T("88 announces a longer UID");
    memcpy(c->id.uid, uid, n);
    /* block 0 follows, where it is known */
    if (c->kind == CARD_CLASSIC && known(c, 0, n)) {
        memcpy(c->data, uid, n);
        if (n == 4 && card_byte_known(c, 4))
            c->data[4] = (uint8_t)(uid[0] ^ uid[1] ^ uid[2] ^ uid[3]);
    }
    return NULL;
}

/* a whole trailer into the card: the keys follow */
static void trailer_put(card_t *c, uint32_t s, const uint8_t data[16])
{
    card_put(c, trailer_block(s) * 16, data, 16);
    mfc_keys_from_trailer(c, s);
}

static uint32_t sector_of(uint32_t block)
{
    return block < 128 ? block / 4 : 32 + (block - 128) / 16;
}

const char *edit_block(card_t *c, uint32_t block, const uint8_t data[16], bool ok)
{
    if (c->kind != CARD_CLASSIC || block >= blocks(c))
        return T("no such block");
    uint32_t s = sector_of(block);
    if (block == trailer_block(s)) {
        uint8_t cond[4];
        if (!mfc_access(data + 6, cond))
            return T("the access bits contradict themselves");
        if (edit_is_final(cond[3]) && !ok)
            return edit_final;
        trailer_put(c, s, data);
        return NULL;
    }
    if (!block) {
        uint32_t n = c->id.uid_len;
        if (n == 4) {
            if (data[0] == UID_4_MARK)
                return T("88 announces a longer UID");
            if ((data[0] ^ data[1] ^ data[2] ^ data[3]) != data[4])
                return T("the check byte does not fit the UID");
        }
        memcpy(c->id.uid, data, n);
    }
    card_put(c, block * 16, data, 16);
    return NULL;
}

const char *edit_key(card_t *c, uint32_t sector, uint32_t slot, const uint8_t key[6])
{
    if (c->kind != CARD_CLASSIC || sector >= sectors(c) || slot > 1)
        return T("no such key");
    uint32_t at = trailer_block(sector) * 16 + (slot ? 10 : 0);
    card_put(c, at, key, 6);
    mfc_keys_from_trailer(c, sector);
    return NULL;
}

const char *edit_access(card_t *c, uint32_t sector, const uint8_t cond[4], bool ok)
{
    if (c->kind != CARD_CLASSIC || sector >= sectors(c))
        return T("no such sector");
    for (uint32_t g = 0; g < 4; g++) {
        if (cond[g] > 7)
            return T("conditions are 0 to 7");
    }
    if (edit_is_final(cond[3]) && !ok)
        return edit_final;
    uint8_t bytes[3];
    edit_access_bytes(cond, bytes);
    card_put(c, trailer_block(sector) * 16 + 6, bytes, 3);
    mfc_keys_from_trailer(c, sector);
    return NULL;
}

const char *edit_id(card_t *c, const uint8_t id[EM4100_ID])
{
    if (c->kind != CARD_EM4100 && c->kind != CARD_NSC)
        return T("not an EM4100 tag");
    memcpy(c->em_id, id, EM4100_ID);
    return NULL;
}

const char *edit_decimal(card_t *c, uint32_t value)
{
    uint8_t id[EM4100_ID] = {c->em_id[0], (uint8_t)(value >> 24), (uint8_t)(value >> 16), (uint8_t)(value >> 8),
                             (uint8_t)value};
    return edit_id(c, id);
}

const char *edit_number(card_t *c, uint32_t facility, uint32_t number)
{
    if (facility > 255 || number > 65535)
        return T("facility 0 to 255, number 0 to 65535");
    uint8_t id[EM4100_ID] = {c->em_id[0], c->em_id[1], (uint8_t)facility, (uint8_t)(number >> 8), (uint8_t)number};
    return edit_id(c, id);
}

const char *edit_periods(card_t *c, uint32_t periods)
{
    if (c->kind != CARD_EM4100)
        return T("not an EM4100 tag");
    if (periods != 16 && periods != 32 && periods != 64)
        return "16, 32 or 64";
    c->periods = (uint16_t)periods;
    return NULL;
}

const char *edit_hid(card_t *c, uint64_t bits)
{
    if (c->kind != CARD_HID)
        return T("not a HID card");
    if (bits > HID_MOST)
        return T("44 bits");
    c->hid = bits;
    return NULL;
}

static const char *not_26(const card_t *c)
{
    if (c->kind != CARD_HID)
        return T("not a HID card");
    return hid_is_26(c->hid) ? NULL : T("not the 26-bit form");
}

const char *edit_hid_facility(card_t *c, uint32_t facility)
{
    if (not_26(c))
        return not_26(c);
    if (facility > 255)
        return T("facility 0 to 255");
    c->hid = hid_26(facility, hid_number(c->hid));
    return NULL;
}

const char *edit_hid_number(card_t *c, uint32_t number)
{
    if (not_26(c))
        return not_26(c);
    if (number > 65535)
        return T("number 0 to 65535");
    c->hid = hid_26(hid_facility(c->hid), number);
    return NULL;
}

static const char *not_fdxb(const card_t *c)
{
    return c->kind == CARD_FDXB ? NULL : T("not an FDX-B tag");
}

const char *edit_country(card_t *c, uint32_t country)
{
    if (not_fdxb(c))
        return not_fdxb(c);
    if (country > FDXB_COUNTRY_MOST)
        return T("country 0 to 999");
    c->fdx_country = (uint16_t)country;
    return NULL;
}

const char *edit_national(card_t *c, uint64_t number)
{
    if (not_fdxb(c))
        return not_fdxb(c);
    if (number > FDXB_NUMBER_MOST)
        return T("at most 274877906943");
    c->fdx_number = number;
    return NULL;
}

const char *edit_animal(card_t *c, bool animal)
{
    if (not_fdxb(c))
        return not_fdxb(c);
    c->fdx_animal = animal;
    return NULL;
}
