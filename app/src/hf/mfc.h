/* SPDX-License-Identifier: MIT */
/* Mifare Classic: built-in keys, layout, and reading one card step by step. */
#ifndef OK_APP_MFC_H
#define OK_APP_MFC_H

#include <stdbool.h>
#include <stdint.h>

#include "card.h"

typedef enum { KEY_ANY, KEY_18, KEY_CALC } key_use_t; /* KEY_CALC: a fixed key of the calculation */
typedef enum { KEY_PUBLIC, KEY_VENDOR } key_source_t; /* VENDOR: only in the vendor's program */

typedef struct {
    uint8_t key[6];
    uint8_t use, source;
    const char *name;
} mfc_key_t;

#define MFC_KEYS 15u
/* the calculated ones are the last lines: source cards, HUID blank, QL88 blank */
#define MFC_CALC 3u
#define MFC_SOURCE_LINE (MFC_KEYS - 3u)
#define MFC_HUID_LINE   (MFC_KEYS - 2u)
#define MFC_QL88_LINE   (MFC_KEYS - 1u)
extern const mfc_key_t mfc_keys[MFC_KEYS]; /* in the order they are tried */

/* the chip maker's keys, for the logins 64 and 65 only, in the order they are tried */
#define MFC_MAKER_KEYS 4u
extern const uint8_t mfc_maker_keys[MFC_MAKER_KEYS][6];

typedef enum { CHIP_NONE, CHIP_08S, CHIP_08_AV, CHIP_08S_7B, CHIP_08, CHIP_08_7B, CHIP_32N, MFC_CHIPS } mfc_chip_t;
extern const char *const mfc_chip_names[MFC_CHIPS];
/* docs/spec/attacks.md section 7; CHIP_NONE if block 0 has no mark that is listed */
mfc_chip_t mfc_chip(const uint8_t block0[16], uint8_t sak);

typedef struct {
    const char *name;
    uint8_t sectors, last_block;
} mfc_type_t;

enum { MFC_4K, MFC_2K, MFC_18, MFC_1K, MFC_MINI, MFC_TYPES }; /* lines of mfc_types */
extern const mfc_type_t mfc_types[MFC_TYPES]; /* largest first */

/* docs/spec/ql88_huid.md, section 2: key from four UID bytes and a fixed key */
void mfc_uid_key(const uint8_t uid4[4], const uint8_t fixed[6], uint8_t key[6]);

uint32_t mfc_first_block(uint32_t sector);
uint32_t mfc_blocks(uint32_t sector); /* 4 or 16, the trailer last */
/* each access bit of a trailer's bytes 6 to 8 agrees with its inverse */
static inline bool mfc_trailer_ok(const uint8_t b[3])
{
    uint32_t c1 = b[1] >> 4, c2 = b[2] & 0xFu, c3 = b[2] >> 4;

    return (b[0] & 0xFu) == (~c1 & 0xFu) && (uint32_t)(b[0] >> 4) == (~c2 & 0xFu) && (b[1] & 0xFu) == (~c3 & 0xFu);
}

/* false if the three bytes contradict themselves; else C1 C2 C3 of group 0..3 */
bool mfc_access(const uint8_t bytes[3], uint8_t cond[4]);

/* found and readable_b of a card that was not read: from the trailers */
void mfc_keys_from_trailer(card_t *c, uint32_t sector);
void mfc_keys_from_trailers(card_t *c);

/* counts over the card's sectors */
uint32_t mfc_sectors_read(const card_t *c); /* every data block and the access bits */
uint32_t mfc_keys_found(const card_t *c);
uint32_t mfc_keys_readable(const card_t *c);

static inline bool mfc_by_maker(const card_t *c, uint32_t s)
{
    return c->maker[s / 8] >> (s % 8) & 1;
}

/* sectors read with the maker's key; unkeyed: those of them with a key that is not known */
uint32_t mfc_maker_sectors(const card_t *c);
uint32_t mfc_maker_unkeyed(const card_t *c);
#define MFC_LIST 128u
/* "0-3 5" of the sectors read with the maker's key, "" if none */
void mfc_maker_list(const card_t *c, char out[MFC_LIST]);
/* the same for those read through the Gen1a backdoor */
void mfc_gen1a_list(const card_t *c, char out[MFC_LIST]);

typedef enum {
    MFC_MORE,
    MFC_DONE,
    MFC_UNSUPPORTED, /* not a Mifare Classic */
    MFC_GONE,        /* the card did not answer select */
    MFC_CYCLE        /* field off and on before the next step */
} mfc_result_t;

/* a key line from MFC_KEYS on is key (line - MFC_KEYS) of keylist.h */
#define MFC_LINES (MFC_KEYS + 16u) /* built in, and keys of the list that opened something */

typedef struct {
    uint8_t phase, probe, tries, losses;
    bool selected, failed, in;       /* in: login done, the trailer is to be read */
    int8_t logged;                   /* key slot that is logged in, -1 none */
    uint8_t sector, slot, block, tried;
    uint16_t cand, user;              /* user: keys of the list, tried after order[] */
    uint16_t order[MFC_LINES];        /* key lines for this sector */
    uint16_t found[MFC_LINES];        /* lines that opened something, in that order */
    uint8_t count, n_found;
    uint8_t user_key[6];
    uint8_t calc[MFC_CALC][6];
    uint8_t maker;    /* key of mfc_maker_keys tried, or the one that works */
    bool maker_works; /* it has read block 0 */
    crypto1_t soft;   /* the maker's session */
    bool door_tried;  /* the Gen1a backdoor */
    bool door_open;
    bool door_early;  /* before the key search was over */
} mfc_t;

/* the card is selected and card->id is set */
void mfc_begin(mfc_t *m, card_t *card);
/* at most one exchange with the card besides selecting it */
mfc_result_t mfc_step(mfc_t *m, card_t *card);
uint32_t mfc_percent(const mfc_t *m, const card_t *card);

#endif
