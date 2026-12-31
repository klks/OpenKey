/* SPDX-License-Identifier: MIT */
/* The kinds of Mifare Classic blanks: one table line each. docs/WRITE.md */
#ifndef OK_APP_BLANK_H
#define OK_APP_BLANK_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    BLANK_PLAIN, /* ordinary card, CUID, a used FUID: not told apart */
    BLANK_PFUID, BLANK_M17B, BLANK_UFUID, BLANK_USCUID,
    BLANK_GEN1A, BLANK_GEN1B, BLANK_QL88, BLANK_HUID, BLANK_MPLUS, BLANK_MPLUS7, BLANK_FUID, BLANK_GDM,
    BLANK_KINDS
} blank_t;

/* how the blank is written and compared: after a wake-up without login, or with its keys; ACCESS_80:
 * written after the 80 login, else with keys */
typedef enum { ACCESS_KEYS, ACCESS_WAKE, ACCESS_WAKE_40, ACCESS_80 } blank_access_t;
typedef enum { UID_UNKNOWN, UID_ONCE, UID_AGAIN } blank_uid_t;

/* what step 1 learned, only by select, login, read, the wake-ups, E0 00 and 80 00 */
typedef struct {
    uint32_t wake;         /* 0: none, 1: 40 and 43, 2: 40 alone, 3: 20 and 23 */
    const uint8_t *config; /* the 16 bytes read after the wake-up, NULL: none */
    bool swapped;          /* E0 00 answered ACK: a PFUID */
    bool ask80;            /* 80 00 answered */
    const uint8_t *uid;
    uint32_t uid_len;
    bool sector17_public;  /* block 68 opens with key B of the QL88 */
    bool key_ql88, key_huid; /* the calculated key opens sector 0 */
    uint32_t mplus;          /* block 255: what blank_mplus() says */
} blank_seen_t;

typedef struct {
    const char *name;
    bool (*detect)(const blank_seen_t *seen);
    uint8_t access; /* blank_access_t */
    uint8_t uid;    /* blank_uid_t */
    bool keep17;    /* sector 17 is never written */
    bool uid7;      /* takes a 7-byte UID */
    bool recheck;   /* writes may be temporary: compared after the field was off */
} blank_kind_info_t;

extern const blank_kind_info_t blank_table[BLANK_KINDS];

blank_t blank_of(const blank_seen_t *seen);
/* block 255 of an M+: 4 or 7, the UID length it is for; 0 if it is not one */
uint32_t blank_mplus(const uint8_t block255[16]);

#endif
