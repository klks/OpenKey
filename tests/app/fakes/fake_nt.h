/* SPDX-License-Identifier: MIT */
/* A model of an Ultralight or NTAG behind fake_rf.c, from docs/spec/ntag.md. */
#ifndef OK_FAKE_NT_H
#define OK_FAKE_NT_H

#include <stdbool.h>
#include <stdint.h>

#include "ntag.h"

/* changeable copies, ntag.md section 7; 0: a genuine tag */
enum { FAKE_GENUINE, FAKE_DIRECT, FAKE_USCUID, FAKE_21X, FAKE_PWD, FAKE_GEN1A, FAKE_GEN1B, FAKE_UL5, FAKE_KINDS };

typedef struct {
    bool on;
    uint8_t type, pages;
    uint8_t mem[256 * 4];
    bool has_version, has_signature, ulc_answers, locked_all;
    uint8_t kind;
    uint8_t version[8], signature[32];
    uint32_t counter[3];
    uint8_t rats[80], rats_len;
    /* faults */
    int lie_page;      /* says A and stores nothing, -1 none */
    int refuse_page;   /* says no, -1 none */
    int tear_page;     /* stores two bytes and leaves, -1 none */
    uint32_t garble;   /* every n-th answer is wrong, 0 never */
    /* what happened */
    bool authed, woken /* by 40: this frame */, used /* a UL-5's page 0 */;
    uint32_t limited;   /* passwords to a tag that counts wrong ones */
    uint32_t uid_writes; /* of pages 0..2, taken */
    uint32_t answers, auths, wrong, failed, page_writes;
} fake_nt_t;

extern fake_nt_t fake_nt;

void fake_nt_reset(void);
/* a delivered tag of this type, on fake_card's side with its UID */
void fake_ntag(nt_type_t type, uint32_t side);
/* a changeable tag of this kind with another UID (a UL-5: type NT_MIKRON) */
void fake_changeable(nt_type_t type, uint8_t kind, uint32_t side);
/* the check byte the tag holds for this level; a changeable one sends it as it is */
bool fake_nt_bcc(uint32_t level, uint8_t *bcc);
void fake_nt_wake(void); /* woken again: not authenticated */
/* 1: out holds *bits of an answer; 0: none. *deaf: silent until the field has been off.
 * *programs: the answer comes after programming */
int fake_nt_command(const uint8_t *f, uint32_t n, uint8_t *out, uint32_t *bits, bool *deaf, bool *programs);
/* a command that changes nothing for good */
bool fake_nt_harmless(const uint8_t *f, uint32_t n);
uint8_t *fake_nt_page(uint32_t page);

#endif
