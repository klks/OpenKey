/* SPDX-License-Identifier: MIT */
/* WRITE: the card in memory onto a blank, stepped from the main loop. docs/WRITE.md */
#ifndef OK_APP_WRITE_H
#define OK_APP_WRITE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "card.h"

#define WRITE_REMOVED_MS 5000u
#define WRITE_ASK_MS     60000u /* for the answer about block 0 */

typedef enum {
    WRITE_IDLE,    /* nothing looked at yet */
    WRITE_LOOKING, /* step 1 */
    WRITE_READY,   /* the blank is shown; nothing is on */
    WRITE_WRITING,
    WRITE_ASKING,  /* change the UID? */
    WRITE_DONE     /* a result, or why there is none */
} write_state_t;

typedef enum { WRITE_NONE, WRITE_COMPLETE, WRITE_DATA_ONLY, WRITE_UNFINISHED } write_result_t;

/* the two writes of "Copy to phone/wristband", docs/PHONE.md */
enum { PHONE_CARD = 1, PHONE_IMAGE = 2 };
/* NULL if the card in memory can go onto a phone, else why not */
const char *phone_check(void);
/* step 1 of the write of PHONE_CARD or PHONE_IMAGE; go, answer and stop as for WRITE */
const char *write_look_phone(uint32_t which, uint32_t now);
/* which of them the job is, 0: a plain WRITE */
uint32_t write_phone(void);
/* PHONE_IMAGE: what answers already has keys of the card, so it may be the original */
bool write_phone_has_keys(void);

/* 125 kHz, EM4100: the blank may be an ID8265 or ID8210, which only the user can say.
 * write_as() is false if there is no choice. */
bool write_as_offered(void);
bool write_as(bool id82);

/* each NULL, or why not */
const char *write_look(uint32_t now);
/* for a script: what a Mifare blank answers to the wake-ups and to 80 00. Nothing is written and no
 * card in memory is needed. */
const char *write_magic(uint32_t now);
/* what it heard, once write_busy() is false */
void write_magic_lines(void (*line)(void *ctx, const char *s, bool red), void *ctx);
/* for a script: step 1 at this one carrier, and only a K8678 or ID8211 proven there is written
 * (125, 175, 250, 300, 375 or 500 kHz; an EM4100 card) */
const char *write_look_at(uint32_t khz, uint32_t now);
/* uid: of the blank as write_blank_uid() gives it; NULL from the page */
const char *write_go(uint32_t now, const char *uid);
const char *write_answer(uint32_t now, const char *uid); /* NULL uid: keep the old one */

/* Ultralight and NTAG: what a tag answers that tells its kind. Writes nothing, sends no password.
 * write_busy() until write_probe_say() has all of it */
const char *write_probe(uint32_t now);
/* NULL: the lines went to print; else why there are none */
const char *write_probe_say(void (*print)(const char *));

void write_stop(void); /* after the block in work */
/* a deliberate end: at once, but a 125 kHz frame in work only asks to stop; busy until then */
void write_abort(void);
bool write_held(void);
void write_kill(void); /* the time limit of the above */
void write_drop(void); /* another job starts: a look or result is forgotten, a busy job is left */
void write_step(uint32_t now);
bool write_busy(void);  /* a field may be on, or an answer is awaited */

write_state_t write_state(void);
write_result_t write_result(void);
bool write_stopping(void);
uint32_t write_percent(void);
const char *write_blank_uid(void); /* "11223344", "lf" at 125 kHz, "" if there is no blank */
/* 125 kHz has the one field of the back, the step 1 of it takes a moment longer */
bool write_lf(void);

typedef void (*write_line_t)(void *ctx, const char *line, bool red);
/* the blank, the plan, one line for each point that needs saying, and the result; red: forbids */
void write_lines(write_line_t line, void *ctx);
/* the same for the page and `write`, FeliCa included */
void write_page_lines(write_line_t line, void *ctx);
/* what the question about block 0 says */
void write_question(char *to, size_t size);
/* the next press only confirms: "Is this the original?" */
bool write_confirming(void);
bool write_allowed(void);

/* after a complete copy onto a UFUID or PFUID; never done unasked, and for good */
bool write_seal_offered(void);
/* uid: of the blank as write_blank_uid() gives it; NULL from the page. NULL, or why not */
const char *write_seal(uint32_t now, const char *uid);
/* what is asked before */
void write_seal_question(char *to, size_t size);

#endif
