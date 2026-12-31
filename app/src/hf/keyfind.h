/* SPDX-License-Identifier: MIT */
/* Collecting what a PC needs to find Mifare Classic keys; reading only. docs/KEYS.md
 * It runs as a check of reading.c, on the reader and card in memory. */
#ifndef OK_APP_KEYFIND_H
#define OK_APP_KEYFIND_H

#include <stdbool.h>
#include <stdint.h>

#define KEYS_LIMIT_MS 30000u
#define KEYS_DARK_MS  600000u /* darkside */
#define KEYS_ROUNDS   8u /* darkside */
#define KEYS_NONCES   8u
#define KEYS_SAMPLES  3u /* nested; static nested takes 2 */
#define KEYS_LIST     23u /* keys of one "keys any": a command line */
#define KEYS_MAKER    (2u * 40u) /* a sample a sector and key */

typedef enum { KEYS_IDLE, KEYS_RUNNING, KEYS_DONE, KEYS_FAILED, KEYS_STOPPED } keys_state_t;
typedef enum { KJ_KIND, KJ_CHECK, KJ_TRY, KJ_STATIC, KJ_NESTED, KJ_ANY, KJ_MAKER, KJ_DARK } keys_job_t;
typedef enum { KIND_UNKNOWN, KIND_STATIC, KIND_WEAK, KIND_HARD } keys_kind_t;

typedef struct {
    uint32_t first;     /* the card's number of the login in clear */
    uint32_t enc;       /* of the login on the target, as received */
    uint32_t nt, ks;    /* its number as reckoned, and enc XOR nt */
    uint8_t par;        /* parity bits as received, bit k for byte k */
    bool fits;          /* the first three parity bits agree with nt and ks */
    uint8_t cands;      /* nested: numbers in the window that fit; nt is the one nearest the middle */
} keys_sample_t;

typedef struct {
    uint8_t state, job, kind;
    const char *why;    /* FAILED */
    uint8_t uid[4];
    uint8_t known_block, known_slot, target_block, target_slot;
    uint8_t key[6];     /* KJ_TRY */
    bool good;          /* KJ_CHECK, KJ_TRY */
    uint32_t nt[KEYS_NONCES]; /* KJ_KIND, KJ_CHECK: the numbers in clear */
    uint8_t nts, off;   /* off: not from the 16-bit register */
    keys_sample_t sample[KEYS_SAMPLES];
    uint8_t samples;
    uint16_t low, high;   /* KJ_NESTED: the distances measured */
    uint16_t from, to;    /* and the window tried */
    uint16_t mid;         /* their average */
    uint8_t measured;
    uint16_t fails;       /* rounds without a result */
    uint8_t tried;        /* KJ_ANY: keys refused; good: key is the one that opened */
    /* KJ_MAKER: by sector * 2 + slot; err: parity error bits, bit k for byte k */
    uint8_t sectors, maker, chip; /* maker: line of mfc_maker_keys that opened block 0 */
    uint32_t clear[KEYS_MAKER], inside[KEYS_MAKER];
    uint8_t err[KEYS_MAKER];
    uint8_t have[KEYS_MAKER / 8];
    /* KJ_DARK: the card's number, for each round the parity bits that brought the 4-bit answer
     * (bit k for byte k) and that answer XOR 5; sent: the 8 bytes of the last round */
    uint32_t dark_nt;
    uint8_t rounds, dark_par[KEYS_ROUNDS], dark_ks[KEYS_ROUNDS], sent[8];
} keys_result_t;

/* NULL, or why not. key: for KJ_TRY only */
const char *keys_start(uint32_t now, keys_job_t job, uint32_t known_block, uint32_t known_slot,
                       uint32_t target_block, uint32_t target_slot, const uint8_t key[6]);
/* n keys, 6 bytes each, tried one after the other with a login to block */
const char *keys_start_any(uint32_t now, uint32_t block, uint32_t slot, const uint8_t *keys, uint32_t n);
void keys_stop(void);
bool keys_busy(void);
const keys_result_t *keys_result(void);

/* for reading.c: one short step; false when it is over */
bool keys_job_step(uint32_t now);

#endif
