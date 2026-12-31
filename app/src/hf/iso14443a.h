/* SPDX-License-Identifier: MIT */
/* ISO 14443-A and Mifare Classic. Everything but writing goes past one list of allowed commands.
 * Writing and WRITE's Gen1a wake-up have functions of their own, behind a lock that is closed
 * unless a WRITE has opened it. docs/WRITE.md. READ's wake-up (iso_backdoor) opens nothing. */
#ifndef OK_APP_ISO14443A_H
#define OK_APP_ISO14443A_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "crypto1.h"
#include "fm17580.h"

#define ISO_UID_MAX 10u

typedef struct {
    uint8_t uid[ISO_UID_MAX], uid_len;
    uint8_t atqa[2], sak;
} iso_id_t;

typedef enum { ISO_MORE, ISO_NONE, ISO_CARD, ISO_MANY } iso_found_t; /* MANY: cards that cannot be told apart */

/* wake, anticollision and select of one card, one exchange a step */
typedef struct {
    uint8_t reader, phase, level;
    uint8_t known;   /* bits of this level */
    uint8_t part[5]; /* UID bytes of this level and check byte */
    bool all, collided, atqa_mixed;
    bool once; /* REQA or WUPA is sent once, not again when unanswered; set after begin */
    iso_id_t id;
} iso_find_t;

/* all: also halted cards */
void iso_find_begin(iso_find_t *f, uint32_t reader, bool all);
iso_found_t iso_find_step(iso_find_t *f); /* ISO_CARD: f->id, and that card is selected */
void iso_halt(uint32_t reader);           /* the selected card */
/* a find after iso_halt() that brought the first card again, which ignores HALT: no second card */
static inline bool iso_same_card(const iso_find_t *f, const iso_id_t *first)
{
    if (f->collided || f->id.uid_len != first->uid_len)
        return false;
    for (uint32_t i = 0; i < first->uid_len; i++) {
        if (f->id.uid[i] != first->uid[i])
            return false;
    }
    return true;
}
/* wake and select the card with this UID; false: it is not there */
bool iso_reselect(uint32_t reader, const iso_id_t *id);
/* login command without a key: does the block exist? The card must be selected again after it. */
bool iso_block_exists(uint32_t reader, uint8_t block);
/* slot 0 = key A, 1 = key B; uid4 = last four UID bytes */
bool iso_login(uint32_t reader, uint32_t slot, uint8_t block, const uint8_t key[6], const uint8_t uid4[4]);
bool iso_read(uint32_t reader, uint8_t block, uint8_t out[16]);
/* READ's Gen1a wake-up, to a halted card: 40, then 43 only if A came. 0: no answer to 40; 1: both
 * answered, iso_read() needs no login; 2: 40 alone (a Gen1b), the field must go off. */
uint32_t iso_backdoor(uint32_t reader);
bool iso_in_backdoor(void); /* 40 and 43 are on the list only then */

/* true if this frame may be sent; bits: in the last byte, 0 = 8 */
bool iso_allowed(const uint8_t *frame, uint32_t len, uint8_t bits, bool login);

/* ---- logins with Crypto1 on this side, for finding keys (docs/KEYS.md). Only logins and reads go out. ---- */

/* with a slot of the software logins: the chip maker's login, 64 or 65 (docs/spec/attacks.md section 7) */
#define ISO_MAKER 2u

/* the card's number for a login, in clear; select again after it */
bool iso_nonce(uint32_t reader, uint32_t slot, uint8_t block, uint32_t *nt);

typedef enum { ISO_SOFT_OK, ISO_SOFT_SILENT /* no number */, ISO_SOFT_REFUSED /* no or a wrong answer */ } iso_soft_t;

/* a whole login; nested: inside the session in c. c: the new session; nt: the card's number */
iso_soft_t iso_soft_login(uint32_t reader, crypto1_t *c, bool nested, uint32_t slot, uint8_t block,
                          const uint8_t key[6], const uint8_t uid4[4], uint32_t *nt);
/* a block inside the session, decrypted; false: refused, no answer or a wrong CRC */
bool iso_soft_read(uint32_t reader, crypto1_t *c, uint8_t block, uint8_t out[16]);
/* a login inside the session, only asked: the card's number encrypted, and its parity bits as
 * received, bit k for byte k. Select again after it. */
bool iso_soft_ask(uint32_t reader, crypto1_t *c, uint32_t slot, uint8_t block, uint32_t *ent, uint8_t *par);

/* darkside, after iso_nonce(): 8 bytes as the reader's number and answer, parity bit k for byte k.
 * True if the card sent 4 bits, in nack. Select again after it. docs/spec/attacks.md section 4 */
bool iso_dark(uint32_t reader, const uint8_t data[8], uint8_t par, uint8_t *nack);

/* ---- Ultralight and NTAG, docs/spec/ntag.md ---- */

/* true for GET_VERSION, READ_CNT, READ_SIG, the question to an Ultralight C and RATS */
bool iso_nt_allowed(const uint8_t *frame, uint32_t len);
/* one of those; returns the bytes of a good answer, 0 if there was none */
uint32_t iso_nt(uint32_t reader, const uint8_t *cmd, uint32_t len, uint8_t *out, uint32_t most);
/* PWD_AUTH. Wrong ones are counted by some tags for good: ntag.c and write_nt.c decide */
bool iso_nt_auth(uint32_t reader, const uint8_t pwd[4], uint8_t pack[2]);

/* ---- for a PC's single steps (pcraw.c) ---- */

/* true if a frame with this start may change a card */
bool iso_pc_writes(const uint8_t *frame, uint32_t len, uint8_t bits);
/* any frame, past the list and the lock. ok: without it such a frame is not sent, FM_DEAD */
fm_end_t iso_pc_frame(uint32_t reader, fm_io_t *io, bool ok);
/* ISO 14443-3 annex B; low byte first on air */
uint16_t iso_crc_a(const uint8_t *p, uint32_t n);
/* the same in pieces, the first from ISO_CRC_A_START */
#define ISO_CRC_A_START 0x6363u
uint16_t iso_crc_a_on(uint16_t so_far, const uint8_t *p, uint32_t n);
/* the last two bytes are the CRC_A of those before */
bool iso_crc_ok(const uint8_t *p, uint32_t n);

/* ---- the lock ---- */

#define ISO_PLAN_BYTES 32u /* a bit per block */

typedef struct {
    uint8_t reader;
    uint8_t uid[ISO_UID_MAX], uid_len; /* of the blank */
    bool gen1a, gen1b; /* gen1b: woken by 40 alone, gen1a too */
    bool by20;   /* gen1a, woken by 20 and 23 */
    bool hidden; /* M1-7B: the 7-byte UID goes to hidden block 0 */
    bool by80;   /* the 80 login is open */
    uint8_t blocks[ISO_PLAN_BYTES];    /* what may be written; block 0 is never in here */
} iso_plan_t;

void iso_lock_close(void);
/* step 1: the Gen1a wake-up on this reader, nothing else */
void iso_lock_look(uint32_t reader);
void iso_lock_open(const iso_plan_t *plan);
/* block 0 with exactly these bytes, once; a Gen1a as often as wanted. False: the lock is not
 * open, or the check byte does not fit a 4-byte UID. */
bool iso_lock_block0(const uint8_t data[16]);

/* 40 and 43; for a blank woken by 20 and 23 those (1). 0: no answer to 40; 1: both answered; 2: 40 alone (a Gen1b). While writing, the blank
 * must be the selected card: it is halted first, and a Gen1b gets no 43. */
uint32_t iso_gen1a_wake(uint32_t reader);

/* ---- USCUID and the 80 login, docs/spec/mifare_blanks.md ---- */

/* the look only. 20 and 23. 0: no answer to 20; 1: both answered; 2: 20 alone */
uint32_t iso_wake20(uint32_t reader);
/* CFG_SWAPPED: a 4-bit ACK, a PFUID that now waits to be written */
typedef enum { CFG_NONE, CFG_BYTES, CFG_SWAPPED, CFG_REFUSED } iso_cfg_t;
/* E0 00 after a wake-up of the look. The field is off when it returns, whatever came. */
iso_cfg_t iso_config(uint32_t reader, uint8_t out[16]);
/* the look only: 80 00 to the selected card. Select again after it. */
bool iso_ask80(uint32_t reader, uint8_t nt[4]);
/* writing only, plan->by80: the login 80 with key 00..00 */
bool iso_login80(uint32_t reader, uint8_t block, const uint8_t uid4[4]);

typedef enum {
    ISO_WRITTEN,
    ISO_REFUSED,  /* the card said no */
    ISO_SILENT,   /* no answer */
    ISO_LOCKED    /* not sent */
} iso_write_t;

/* Ultralight and NTAG: opens for the user pages of the plan (plan->blocks: a bit per page), none
 * below 4 or above last */
void iso_lock_pages(const iso_plan_t *plan, uint32_t last);
/* for a changeable tag, after iso_lock_pages(): pages 0..2 too, as these 12 bytes only; lock bytes 0
 * and both BCCs right, else false. wake_up: 0 none, 1 40 and 43, 2 40 alone. once: page 0 one time */
bool iso_lock_uid(const uint8_t pages[12], uint8_t wake_up, bool once);
iso_write_t iso_write_page(uint32_t reader, uint32_t page, const uint8_t data[4]);

/* ---- NSCK, docs/spec/nsck.md section 4 ---- */

#define NSCK_ATS 5u
extern const uint8_t nsck_ats[NSCK_ATS];
typedef enum {
    RATS_UNSENT, /* the card was not selected */
    RATS_SILENT, /* no answer */
    RATS_BAD,    /* an answer with errors: the chip's error bits, and what came */
    RATS_ATS
} rats_how_t;
typedef struct {
    uint8_t how, errors, len;
    uint8_t ats[FM_RX_MAX];
} iso_rats_t;
/* RATS to the selected card */
void iso_rats(uint32_t reader, iso_rats_t *r);
/* one line or more that say what came, each short enough for the page */
void iso_rats_say(const iso_rats_t *r, void (*say)(void *ctx, const char *s), void *ctx);
/* what came back to a frame of iso_frame_nsck() */
typedef struct {
    uint8_t end, errors, len, bits; /* as iso_answer_t */
    uint8_t crc;                    /* 0: none to check, 1: right, 2: wrong */
    uint8_t data[24];               /* len may be more */
} iso_raw_t;
/* a frame of whole bytes, CRC_A added or not. Sent only where iso_write_nsck() would send:
 * behind the same lock, first byte 30, 51, 54, 60 or E0, a 54 only to pages 00 to 04 and with
 * ok. false: not sent */
#define NSCK_LAST_PAGE 4u
bool iso_frame_nsck(uint32_t reader, const uint8_t *tx, uint32_t len, bool crc, bool ok, iso_raw_t *a);
/* opens for the two halves, to the blank of plan->uid only */
void iso_lock_nsck(const iso_plan_t *plan);
/* what came back to one of them */
typedef struct {
    uint8_t end, errors, len, bits; /* fm_end_t; len and bits (of the last, 0 = 8) of the answer */
    uint8_t data[2];
} iso_answer_t;
/* "A2", "no answer", ... */
void iso_answer_say(const iso_answer_t *a, char *out, size_t size);
/* half 0 or 1. Sent only if the blank is selected and has answered RATS with nsck_ats since */
iso_write_t iso_write_nsck(uint32_t reader, uint32_t half, const uint8_t data[4], iso_answer_t *a);

/* ---- the seal, docs/spec/mifare_blanks.md. For good. ---- */

/* are these 16 bytes the settings of a UFUID (swapped: a PFUID) as delivered? */
bool iso_seal_expects(const uint8_t config[16], bool swapped);
/* allows one iso_seal() on this reader, nothing else */
void iso_lock_seal(uint32_t reader);
typedef enum {
    ISO_SEAL_SENT,     /* the 16 bytes went out, whatever came back */
    ISO_SEAL_ASLEEP,   /* 40 or 43 not answered, or the lock is closed */
    ISO_SEAL_SETTINGS, /* not the expected settings: nothing written */
    ISO_SEAL_REFUSED   /* the write command was not answered A: nothing written */
} iso_seal_t;
/* 40, 43, read the settings, compare, then the sealing block. swapped: a PFUID. The field is off after. */
iso_seal_t iso_seal(uint32_t reader, bool swapped);

/* A8 to hidden block 0, plan->hidden: built from the UID of iso_lock_block0(), once for each */
iso_write_t iso_write_uid7(uint32_t reader, uint8_t sak);

/* A block of the plan, to the selected blank: logged in, or woken if it is a Gen1a */
iso_write_t iso_write(uint32_t reader, uint8_t block, const uint8_t data[16]);

#endif
