/* SPDX-License-Identifier: MIT */
/* docs/spec/mifare_blanks.md and ql88_huid.md */
#include "blank.h"

#include <stddef.h>
#include <string.h>

/* CRC-8, polynomial 07, start 33, highest bit first */
static uint8_t crc8(const uint8_t *p, uint32_t n)
{
    uint8_t c = 0x33;

    while (n--) {
        c ^= *p++;
        for (uint32_t i = 0; i < 8; i++)
            c = (uint8_t)(c & 0x80 ? (c << 1) ^ 0x07 : c << 1);
    }
    return c;
}

uint32_t blank_mplus(const uint8_t b[16])
{
    static const uint8_t zero[8], four[4] = {0x20, 0x60, 0xA5, 0x69}, seven[4] = {0x20, 0x40, 0xA5, 0x69};
    const uint8_t sum[3] = {b[0], b[2], b[3]};

    if (memcmp(b + 4, zero, 8) || crc8(sum, 3) != b[1])
        return 0;
    return !memcmp(b + 12, four, 4) ? 4 : !memcmp(b + 12, seven, 4) ? 7 : 0;
}

static bool pfuid(const blank_seen_t *s) { return s->wake && s->swapped; }
static bool m17b(const blank_seen_t *s)
{
    return s->config && s->config[3] == 0x01 && s->config[4] == 0x02 && s->config[5] == 0x01;
}
static bool ufuid(const blank_seen_t *s)
{
    return s->config && s->wake != 3 && s->config[8] == 0xBA && s->config[9] == 0xFA;
}
static bool uscuid(const blank_seen_t *s) { return s->config || s->wake == 3; }
static bool gdm(const blank_seen_t *s) { return !s->wake && s->ask80; }
static bool gen1a(const blank_seen_t *s) { return s->wake == 1; }
static bool gen1b(const blank_seen_t *s) { return s->wake == 2; }
static bool ql88(const blank_seen_t *s) { return s->uid_len == 4 && (s->sector17_public || s->key_ql88); }
static bool huid(const blank_seen_t *s) { return s->uid_len == 4 && s->key_huid; }
static bool mplus(const blank_seen_t *s) { return s->mplus == 4; }
static bool mplus7(const blank_seen_t *s) { return s->uid_len == 7 && s->mplus == 7; }

/* the factory UID of the USCUID kind of FUID: not written yet */
static bool fuid(const blank_seen_t *s)
{
    static const uint8_t factory[4] = {0xAA, 0x55, 0xC3, 0x96};

    return s->uid_len == 4 && !memcmp(s->uid, factory, 4);
}

static bool any(const blank_seen_t *s)
{
    (void)s;
    return true;
}

/* by blank_t; blank_of() asks from line 1 on, the plain one last */
const blank_kind_info_t blank_table[BLANK_KINDS] = {
    [BLANK_PLAIN]  = {"Kind of blank not known", any, ACCESS_KEYS, UID_UNKNOWN, false, false, false},
    [BLANK_PFUID]  = {"PFUID blank", pfuid, ACCESS_WAKE, UID_AGAIN, false, false, true},
    [BLANK_M17B]   = {"M1-7B blank", m17b, ACCESS_WAKE, UID_AGAIN, false, true, true},
    [BLANK_UFUID]  = {"UFUID blank", ufuid, ACCESS_WAKE, UID_AGAIN, false, false, true},
    [BLANK_USCUID] = {"USCUID blank", uscuid, ACCESS_WAKE, UID_AGAIN, false, false, true},
    [BLANK_GEN1A]  = {"Gen1a blank", gen1a, ACCESS_WAKE, UID_AGAIN, false, false, false},
    [BLANK_GEN1B]  = {"Gen1b blank", gen1b, ACCESS_WAKE_40, UID_AGAIN, false, false, false},
    [BLANK_QL88]   = {"QL88 blank", ql88, ACCESS_KEYS, UID_ONCE, true, false, false},
    [BLANK_HUID]   = {"HUID blank", huid, ACCESS_KEYS, UID_ONCE, false, false, false},
    [BLANK_MPLUS]  = {"M+ blank", mplus, ACCESS_KEYS, UID_AGAIN, false, false, false},
    [BLANK_MPLUS7] = {"M+ blank for 7-byte UIDs", mplus7, ACCESS_KEYS, UID_AGAIN, false, true, false},
    [BLANK_FUID]   = {"FUID blank, not written yet", fuid, ACCESS_KEYS, UID_ONCE, false, false, false},
    [BLANK_GDM]    = {"GDM blank", gdm, ACCESS_80, UID_AGAIN, false, false, true},
};

blank_t blank_of(const blank_seen_t *s)
{
    for (uint32_t k = 1; k < BLANK_KINDS; k++) {
        if (blank_table[k].detect(s))
            return (blank_t)k;
    }
    return BLANK_PLAIN;
}
