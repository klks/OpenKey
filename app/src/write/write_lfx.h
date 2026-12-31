/* SPDX-License-Identifier: MIT */
/* The 125 kHz writes beside write_lf.c: the look at other carriers, and ID8265/ID8210.
 * write.c calls these; all they do not take over goes to write_lf.c. docs/WRITE.md */
#ifndef OK_APP_WRITE_LFX_H
#define OK_APP_WRITE_LFX_H

#include "write_int.h"

void lfx_look(uint32_t now);
/* the same, the other carriers only for a tag heard at 125 */
void lfx_look_near(uint32_t now);
/* the look begun anew, at this carrier only, for a K8678 or ID8211 and nothing else */
void lfx_look_only(uint32_t khz, uint32_t now);
bool lfx_only(void); /* such a look: write_lf_prove() is answered at 125 kHz too */
const char *lfx_go(uint32_t now);
void lfx_step(uint32_t now);
void lfx_abort(void);
bool lfx_held(void); /* as write_lf_held(), also of an ID8265/ID8210 */
void lfx_lines(write_line_t line, void *ctx);
/* step 1: a tag heard at this other carrier is a K8678, or is left alone; 0: none */
uint32_t lfx_far_khz(void);
void lfx_finish_lines(write_line_t line, void *ctx);
uint32_t lfx_percent(void);

/* write_lf.c, after its step 1 found no T5577 and no Hitag. anything: a tag was heard at 125 kHz.
 * unclear: a Hitag was, and could not be made out; with nothing proven elsewhere that stands.
 * True: the other carriers are searched from here on; nothing heard comes back by
 * write_lf_far_none(). */
bool lfx_far_look(bool anything, bool unclear, uint32_t now);
void write_lf_far_none(uint32_t now);
/* heard elsewhere and unproven: true if it sends a number at 125 and is no Hitag anywhere; then
 * write_lf_far_none() */
bool write_lf_far_password(void);
/* before that: no number heard at 125, no Hitag. write_lf_relook() listens there once more, asks
 * for a T5577 and ends in lfx_relooked(); heard: a number or a T5577, write_lf.c has the tag */
bool write_lf_unheard(void);
void write_lf_relook(uint32_t now);
void lfx_relooked(bool heard, uint32_t now);
/* at 500 kHz a K8678 was selected and cannot be checked; before lfx_far_proved(false) */
void lfx_far_unchecked(void);
bool lfx_unchecked(void);
/* write_lf_prove() is done. True: write_lf.c has the tag from here on */
void lfx_far_proved(bool proven, uint32_t now);
/* the same look before a frame, the field off now. 0: under way; 1: nothing there; -1: a tag */
void lfx_far_begin(uint32_t now);
int lfx_far_asked(uint32_t now);

/* write_lf.c: the number of a blank that may also be an ID8265 or ID8210, NULL: it may not */
const uint8_t *write_lf_unasked(void);

#endif
