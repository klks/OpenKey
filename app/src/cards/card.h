/* SPDX-License-Identifier: MIT */
/* The card in memory. What was not read is marked unknown. */
#ifndef OK_APP_CARD_H
#define OK_APP_CARD_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "em4100.h"
#include "iso14443a.h"
#include "iso14443b.h"
#include "lf_hid.h"

#define CARD_BYTES   4096u
#define CARD_SECTORS 40u

typedef enum { CARD_NONE, CARD_UNTYPED, CARD_CLASSIC, CARD_OTHER, CARD_EM4100, CARD_T5577, CARD_FDXB, CARD_HID, CARD_ULTRALIGHT,
               CARD_SID, CARD_GID, CARD_NSC, CARD_14443B, CARD_FELICA } card_kind_t;

/* the words of a T5577: page 1 blocks 1 and 2, then page 0 blocks 0..7 */
#define T55_WORDS  10u
#define T55_PAGE0  2u
#define T55_TERMINATOR 0x8000u /* its answers carry it */

/* Ultralight and NTAG: the pages are data[4 * page ..] */
#define NT_HAS_VERSION   0x01u
#define NT_HAS_SIGNATURE 0x02u

typedef struct {
    uint8_t type, has; /* line in nt_types */
    uint16_t pages;    /* the tag has */
    uint8_t version[8], signature[32];
    uint32_t counter[3];
} card_nt_t;

/* FeliCa, docs/spec/felica.md. A Lite-S keeps block n at data[16 n]; a Standard card the blocks of each open
 * service one after the other, from data[16 first]. The table of services grows down from the end of data[]; its
 * bytes are never marked known. Only through card_fel_service() and card_fel_set() */
#define FEL_ID          8u
#define FEL_SYSTEMS     4u
#define FEL_SERVICES    160u  /* open and locked, of all systems */
#define FEL_BLOCKS      (CARD_BYTES / 16u) /* without the table: card_fel_room() */
#define FEL_LITE_BLOCKS 0xA1u /* Lite-S: up to CRC_CHECK */
#define FEL_LITE_USER   14u   /* S_PAD0 to 13 */
#define FEL_LITE_REG    0x0Eu
#define FEL_LITE_MC     0x88u
enum { FEL_IC_OTHER, FEL_IC_LITE_S };
#define FEL_SV_OPEN 0x01u /* readable without a key */
#define FEL_SV_CUT  0x02u /* more blocks than were kept */
#define FEL_SV_FAIL 0x04u /* the reading stopped at an error */

typedef struct {
    uint16_t code, first, blocks; /* first: in data[], in blocks */
    uint8_t system, flags;        /* system: index into sys[] */
} card_fel_service_t;
_Static_assert(sizeof(card_fel_service_t) == 8, "a service in the table");
_Static_assert(16u * FEL_LITE_BLOCKS + FEL_SERVICES * sizeof(card_fel_service_t) <= CARD_BYTES,
               "the blocks of a Lite-S reach the table");

typedef struct {
    uint8_t idm[FEL_ID], pmm[FEL_ID];
    uint8_t ic, systems, services;
    bool more;          /* services found beyond FEL_SERVICES */
    uint16_t sys[FEL_SYSTEMS];
    uint8_t sys_idm[FEL_SYSTEMS][FEL_ID];
} card_fel_t;

typedef struct {
    card_kind_t kind;
    uint8_t type; /* line in mfc_types */
    uint8_t side; /* reader: 0 back, 1 front */
    iso_id_t id;
    uint8_t data[CARD_BYTES];
    uint8_t known[CARD_BYTES / 8];      /* bit per byte */
    uint8_t key[CARD_SECTORS][2][6];
    uint8_t found[CARD_SECTORS];        /* bit per key slot: it works */
    uint8_t readable_b[CARD_SECTORS];   /* key B is data in the trailer, not a key */
    uint8_t chip;                       /* mfc_chip_t, told by block 0 after the maker's login */
    uint8_t maker[CARD_SECTORS / 8];    /* bit per sector: read with the chip maker's key */
    uint8_t gen1a[2];                   /* bit per sector of a 1K: read through the Gen1a backdoor */
    uint8_t em_id[EM4100_ID]; /* EM4100 and NSC */
    uint16_t khz, periods;      /* EM4100: khz is what it is made for */
    uint16_t khz_low, khz_high; /* where it answered, 0: not measured */
    uint32_t t55[T55_WORDS];
    uint16_t t55_known; /* bit per word, and T55_TERMINATOR */
    uint64_t fdx_number; /* FDX-B: national number, 38 bits */
    uint16_t fdx_country;
    bool fdx_animal;
    uint16_t fdx_reserved; /* bits 48..62 of the number, as read */
    uint32_t fdx_app;      /* the 24 application bits */
    uint64_t hid;          /* HID: the 44 bits */
    card_nt_t nt;
    iso_b_t b; /* ISO 14443-B; id.uid is the PUPI */
    card_fel_t fel; /* FeliCa; id.uid is the IDm */
} card_t;

/* Type A names by ATQA and SAK, docs/spec/reader_hf.md section 10 */
static inline bool card_cpu_bit(const iso_id_t *id)
{
    return id->sak & 0x20;
}

/* without Classic sectors; NULL: no name for it */
static inline const char *card_bare_name(const iso_id_t *id)
{
    if (id->atqa[0] == 0x03 && !id->atqa[1])
        return "SM7 card";
    return card_cpu_bit(id) ? "CPU card" : 0;
}

/* behind the name of a Classic */
static inline const char *card_plus_cpu(const iso_id_t *id)
{
    return card_cpu_bit(id) ? " + CPU" : "";
}

/* a CPU or SM7 card: WRITE copies its UID only */
static inline bool card_uid_only(const card_t *c)
{
    return c->kind == CARD_OTHER && card_bare_name(&c->id) && (c->id.uid_len == 4 || c->id.uid_len == 7);
}

static inline bool card_byte_known(const card_t *c, uint32_t at)
{
    return c->known[at / 8] >> (at % 8) & 1;
}

static inline void card_put(card_t *c, uint32_t at, const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++, at++) {
        c->data[at] = p[i];
        c->known[at / 8] |= (uint8_t)(1u << (at % 8));
    }
}

/* service i of a FeliCa card, a copy: data[] is not aligned for it */
static inline card_fel_service_t card_fel_service(const card_t *c, uint32_t i)
{
    card_fel_service_t s;

    memcpy(&s, c->data + CARD_BYTES - (i + 1u) * sizeof s, sizeof s);
    return s;
}

static inline void card_fel_set(card_t *c, uint32_t i, const card_fel_service_t *s)
{
    memcpy(c->data + CARD_BYTES - (i + 1u) * sizeof *s, s, sizeof *s);
}

/* blocks that fit beside the table */
static inline uint32_t card_fel_room(const card_t *c)
{
    return (CARD_BYTES - c->fel.services * (uint32_t)sizeof(card_fel_service_t)) / 16u;
}

/* blocks 1..7 of a T5577 that hold anything, and how many of them were not read */
static inline uint32_t card_t55_used(const card_t *c, uint32_t *unread)
{
    uint32_t used = 0, not_read = 0;

    for (uint32_t i = T55_PAGE0 + 1; i < T55_WORDS; i++) {
        if (!(c->t55_known >> i & 1))
            not_read++;
        else if (c->t55[i])
            used++;
    }
    *unread = not_read;
    return used;
}

/* reader 0 has its antenna on the back, reader 1 by the screen and keys */
static inline const char *card_side_name(uint8_t side)
{
    return side ? "front" : "back";
}

/* EM4100: the lower 32 bits, and the usual facility and number */
static inline uint32_t card_em_decimal(const card_t *c)
{
    return (uint32_t)c->em_id[1] << 24 | (uint32_t)c->em_id[2] << 16 | (uint32_t)c->em_id[3] << 8 | c->em_id[4];
}

static inline uint32_t card_em_number(const card_t *c)
{
    return (uint32_t)c->em_id[3] << 8 | c->em_id[4];
}

#define FDXB_DIGITS 12u

/* as printed on tags; no %llu on the unit */
static inline void card_fdxb_digits(char out[FDXB_DIGITS + 1], uint64_t number)
{
    for (uint32_t i = FDXB_DIGITS; i--; number /= 10)
        out[i] = (char)('0' + number % 10);
    out[FDXB_DIGITS] = 0;
}

/* the 64 bits of the number as they are sent, bit 0 first */
static inline uint64_t card_fdxb_data(const card_t *c)
{
    return c->fdx_number | (uint64_t)(c->fdx_country & 0x3FFu) << 38 | (uint64_t)(c->fdx_reserved & 0x7FFFu) << 48 |
           (uint64_t)c->fdx_animal << 63;
}

static inline void card_fdxb_take(card_t *c, uint64_t data, uint32_t app)
{
    c->fdx_number = data & 0x3FFFFFFFFFull;
    c->fdx_country = (uint16_t)(data >> 38 & 0x3FFu);
    c->fdx_reserved = (uint16_t)(data >> 48 & 0x7FFFu);
    c->fdx_animal = data >> 63;
    c->fdx_app = app;
}

/* n bytes as hex, sep between them (0: none); out: 3 * n + 1 */
static inline void card_hex(char *out, const uint8_t *p, uint32_t n, char sep)
{
    for (uint32_t i = 0; i < n; i++) {
        if (i && sep)
            *out++ = sep;
        *out++ = "0123456789ABCDEF"[p[i] >> 4];
        *out++ = "0123456789ABCDEF"[p[i] & 15];
    }
    *out = 0;
}

/* one hex digit, either case; -1 if it is none */
static inline int card_hex_digit(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c |= 0x20;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

#endif
