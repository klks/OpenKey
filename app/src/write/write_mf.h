/* SPDX-License-Identifier: MIT */
/* What the files of the Mifare part of WRITE share: write.c and write_mf_*.c. */
#ifndef OK_APP_WRITE_MF_H
#define OK_APP_WRITE_MF_H

#include "blank.h"
#include "iso14443a.h"
#include "memcard.h"
#include "mfc.h"
#include "write.h"
#include "write_int.h"

#define FAILS    3u /* one item with the blank still there */

/* where a key comes from: a line of mfc_keys, or the trailer of this sector in memory */
#define SRC_MEM_A (MFC_KEYS + 0u)
#define SRC_MEM_B (MFC_KEYS + 1u)
#define SRC_OLD_A (MFC_KEYS + 2u) /* ERASE: a trailer of the card in memory */
#define SRC_OLD_B (MFC_KEYS + 3u)
#define SRC_USER  0x100u        /* from here on key (src - SRC_USER) of keylist.h */
#define SRC_NONE  0xFFFFu
#define SRC_80    0xFFFEu /* the 80 login, no key */
#define F_ACCESS 0x01u /* acc[] was read from the blank */
#define F_DIFF   0x04u /* the trailer differs from the one wanted */
#define F_B_DATA 0x02u /* its key B is data */
#define F_LOCKED 0x08u /* its trailer cannot be made the wanted one */
#define F_BLIND  0x10u /* a block of it cannot be read back */
#define F_SHUT   0x20u /* a data block cannot be written as the access bits stand */

typedef enum {
    L_OFF, L_BOOT, L_CONFIG, L_WAKE, L_FIND, L_SECOND, L_SIZE, L_QL88, L_SECTOR, L_KEY, L_TRAILER, L_DATA, L_MPLUS,
    G_OFF, G_BOOT, G_CONFIG, G_FIND,
    W_SECTOR, W_BLOCK, W_PUT, W_VERIFY, W_TCHECK, W_TREAD, W_TCHECK_B, W_TPUT, W_UTRY, W_UPUT,
    W_BLOCK0, W_BLOCK0_SEND, W_BLOCK0_READ, W_ASK,
    C_SECTOR, C_DATA, C_PLAIN, C_PLAIN_LOGIN, C_OFF, C_ANEW, L_WAKE20,
    S_OFF, S_BOOT, S_CONFIG, S_FIND, S_SECOND, K_READ, K_WRITE, K_CHECK
} step_t;

typedef struct {
    step_t step;
    uint32_t t, lost_at, retry_at;
    bool lost, selected, woken;
    uint8_t reader, fails;
    uint8_t missing; /* step 1: bits of the readers without a chip */
    iso_id_t id; /* of the blank, as it answers now */
    iso_find_t find;
    uint8_t anew;    /* after the comparison: ANEW_*; ANEW_SEEN: id has the SAK and ATQA of a new field */
    bool gen1a, smaller, holds_data; /* gen1a: written after a wake-up */
    uint8_t wake_asked;              /* step 1: 1: 40 sent, 2: all wake-ups sent */
    uint8_t w40, w20;                /* what iso_gen1a_wake() and iso_wake20() said */
    uint8_t cfg[2];                  /* iso_cfg_t after 40 and after 20 */
    uint8_t config[2][16];
    bool asked80, has80;
    uint8_t nt80[4];
    bool by80;                       /* GDM: blocks are written after the 80 login */
    uint8_t no80;                    /* failed 80 logins in a row */
    bool b0_80, b0_done80;           /* block 0: sent after the 80 login; that way is used up */
    bool a8_done;                    /* M1-7B: the hidden block has gone out */
    bool sector17, precheck, stale, b0_same; /* stale: the blank was away since the check */
    uint8_t checks;
    uint8_t wake, kind, mplus, probe; /* kind: blank_t */
    uint8_t calc_line;                /* the calculated key that opens sector 0 */
    uint8_t sectors;              /* of the card in memory */
    uint16_t key[CARD_SECTORS][2]; /* sources that open the blank */
    uint8_t acc[CARD_SECTORS][3], gpb[CARD_SECTORS];
    uint8_t flag[CARD_SECTORS];
    uint8_t equal[32];            /* step 1: blocks that need no write; later: read back */
    uint8_t calc[MFC_CALC][6];    /* from the UID the blank had in step 1 */
    /* where we are */
    uint8_t s;
    uint16_t b; /* a 4K ends at block 255 */
    uint16_t cand;
    uint8_t slot;
    uint8_t logged, logged_slot;  /* sector, SRC and slot of the login; SRC_NONE: none */
    uint16_t logged_src;
    bool temp, verify, stopped, compared, refused_sector;
    bool key_refused; /* step 1: to be believed once the blank answers again */
    step_t resume;    /* after the field has come up again; 0: find the blank */
    uint8_t refused, round, puts;
    bool block0_silent, other_uid;
    bool block0, block0_sent, uid_changed, uid_stays_bound;
    bool dirty;                   /* sector s was written, its trailer is not yet the wanted one */
    uint8_t stays;                /* why the UID stays: see STAY_* */
    uint16_t total, good;
    uint8_t type, skip[5]; /* ERASE: of the blank; the sectors that stay */
    uint32_t list;         /* keylist_generation() of the look */
    uint8_t own0[16];      /* uid_only: the block 0 to write */
    uint8_t mlock;         /* MLOCK_*, as at the look */
    bool locking, lock0;   /* lock0: block 0 is read only now */
    uint8_t locked[5], unlocked[5]; /* M+ lock: sectors with read only data; that could not be locked */
    bool sealing;          /* the seal was asked for */
    uint8_t seal, phase;   /* sealed_t; of the seal job */
} wm_t;

extern wm_t wm;

enum { STAY_NOT, STAY_LENGTH, STAY_BOUND, STAY_REFUSED, STAY_CHOSEN, STAY_UNKNOWN, STAY_ACCESS, STAY_SILENT,
       STAY_SEVEN, STAY_SETTINGS };

enum { ANEW_NOT, ANEW_SEEN, ANEW_FAILED };

typedef enum { SEALED_NOT, SEALED_UNCHECKED, SEALED_DONE, SEALED_STILL, SEALED_DIFFERS } sealed_t;

/* ---- the card in memory, block by block ---- */
static inline const card_t *mem(void)
{
    return memcard();
}

static inline uint32_t sector_of(uint32_t block)
{
    return block < 128 ? block / 4 : 32 + (block - 128) / 16;
}

/* ERASE: the block of an empty card, block 0 is none */
extern const uint8_t erase_zero[16], erase_trailer[16];

static inline uint32_t wm_type(void)
{
    return wr.erase ? wm.type : wr.uid_only ? MFC_TYPES - 1u : mem()->type; /* uid_only: any blank is big enough */
}

static inline uint32_t first_of(uint32_t s)
{
    return mfc_first_block(s);
}

static inline uint32_t trailer_of(uint32_t s)
{
    return mfc_first_block(s) + mfc_blocks(s) - 1;
}

/* step 1 of a phone copy without a wake-up: nothing is written before block 0 has been taken */
static inline bool uid_first(void)
{
    return wr.phone == PHONE_CARD && !wm.gen1a;
}

/* all 16 bytes are there: it can be written */
static inline bool planned(uint32_t block)
{
    if (wr.phone == PHONE_IMAGE && !block) /* a phone keeps its block 0 */
        return false;
    if (wr.erase)
        return block != 0;
    if (wr.uid_only)
        return block == 0;
    for (uint32_t i = 0; i < 16; i++) {
        if (!card_byte_known(mem(), block * 16 + i))
            return false;
    }
    return true;
}

static inline const uint8_t *data_of(uint32_t block)
{
    if (wr.erase)
        return block == trailer_of(sector_of(block)) ? erase_trailer : erase_zero;
    if (wr.uid_only)
        return wm.own0;
    if (wr.phone == PHONE_CARD && block) /* factory trailers, no content */
        return block == trailer_of(sector_of(block)) ? erase_trailer : erase_zero;
    return mem()->data + block * 16;
}

static inline bool bit(const uint8_t *map, uint32_t i)
{
    return map[i / 8] >> (i % 8) & 1;
}

static inline void set_bit(uint8_t *map, uint32_t i, bool v)
{
    if (v)
        map[i / 8] |= (uint8_t)(1u << (i % 8));
    else
        map[i / 8] &= (uint8_t)~(1u << (i % 8));
}

/* the sectors that are written at all: never the last one of a QL88 */
static inline bool target(uint32_t s)
{
    return s < wm.sectors && !(blank_table[wm.kind].keep17 && s == 17) && !(wm.skip[s / 8] >> (s % 8) & 1);
}

const uint8_t *wm_key_bytes(uint32_t src, uint32_t s);
bool wm_src_known(uint32_t src, uint32_t s);
bool wm_has_key(uint32_t s, uint32_t slot);
int wm_data_slot(uint32_t s, uint32_t block, bool write);
int wm_trailer_slot(uint32_t s, bool key_a, bool access, bool key_b);
bool wm_uid_bound(uint32_t s);
bool wm_keep_access(uint32_t s);
int wm_unlock_slot(uint32_t s);
bool wm_can_unlock(uint32_t s);
bool wm_unlocks(uint32_t s);
void wm_open_trailer(uint32_t s, const uint8_t now[16], uint8_t t[16]);
void wm_wanted(uint32_t s, uint8_t t[16]);
void wm_temp_trailer(uint32_t s, uint8_t t[16]);
void wm_judge_kind(void);
void wm_ways(void);
void wm_reset_login(void);
void wm_look_reader(uint32_t now, uint32_t r);
bool wm_field_step(uint32_t now, step_t base);
bool wm_before_block0(void);
bool wm_ready(uint32_t now);
bool wm_need_login(uint32_t s, uint32_t slot, uint32_t src, bool *failed);
void wm_trailer_diff(uint32_t s, const uint8_t *want, bool *key_a, bool *access, bool *key_b);
void wm_look_step(uint32_t now);
uint32_t wm_percent(void); /* of step 1 or 2 by sectors; wm.sectors not 0 */
void wm_again_step(uint32_t now);
const uint8_t *wm_memory_uid(void);
bool wm_same_uid(void);
uint32_t wm_block0_stays(void);
bool wm_block0_wanted(void);
bool wm_sector_opens(uint32_t s);
bool wm_forbidden(void);
void wm_go_step(uint32_t now);
void wm_precheck_begin(void);
void wm_begin_compare(void);
void wm_compare_step(uint32_t now);
void wm_write_part(uint32_t now);
bool wm_held(void); /* between two frames, a stop from outside waits */
void wm_ranges(const uint8_t *map, uint32_t n, char *to, size_t size, bool *several);

/* write_mf_after.c */
bool wm_lock_set(void);
bool wm_lock_due(void);
bool wm_lock_data(uint32_t s);
bool wm_lock_shows_b(uint32_t s);
bool wm_lock_loses(uint32_t s);
void wm_lock_begin(void);
void wm_seal_compared(uint32_t now);
void wm_after_step(uint32_t now);

/* erase.c */
void erase_size_step(uint32_t now);
void erase_hf_ready(void); /* step 1 is through: what stays, then 125 kHz */

#endif
