/* SPDX-License-Identifier: MIT */
/* What the files of WRITE and ERASE share: write.c, write_*.c and erase.c. */
#ifndef OK_APP_WRITE_INT_H
#define OK_APP_WRITE_INT_H

#include "sound.h"
#include "write.h"

/* why a job ended, where something hangs on it; ERASE says it of the card (write.c) */
typedef enum {
    WHY_OTHER,        /* only the text */
    WHY_STOPPED,
    WHY_STOPPED_LOCK,
    WHY_NOT_MIFARE,
    WHY_CANT_ERASE,
    WHY_UNREADABLE,
    WHY_ONLY_BLANK,
    WHY_NO_BLANK,
    WHY_NO_BLANK_BACK,
    WHY_GONE,         /* nothing written */
    WHY_TAKEN,
    WHY_NF_TAKEN,     /* NF: not finished */
    WHY_NOT_LOOKED,
    WHY_NF_NOT_LOOKED,
    WHY_NF_REFUSED,
    WHY_NO_READER,    /* the reader chip did not boot */
    WHY_COUNT
} write_why_t;

const char *write_why_text(write_why_t code, bool erase);

typedef struct {
    write_state_t state;
    write_result_t result;
    bool lf, nt, stop, confirm, forbidden; /* nt: Ultralight or NTAG */
    bool nsc;                             /* onto an NSCK */
    bool fel;                             /* FeliCa Lite-S onto a Lite-S */
    bool uid_only;                        /* a CPU or SM7 card: block 0 alone, made up */
    bool erase;                           /* an ERASE (erase.h), not a WRITE */
    bool magic;                           /* mf magic: asks a blank, writes nothing */
    uint8_t phone;                        /* PHONE_CARD or PHONE_IMAGE, 0: neither */
    uint32_t generation, edits; /* of the card in memory when it was looked at */
    uint32_t asked_at;          /* WRITE_ASKING of an Ultralight or NTAG */
    const char *why;            /* WRITE_DONE without a result: a whole line */
    uint8_t code;               /* write_why_t of it */
    bool out;                   /* a stop from outside: ends at the next safe point, HF */
} write_t;

extern write_t wr;

/* fields off, lock closed, the sound, and WRITE_DONE */
void write_end(write_result_t result, const char *why);
void write_end_for(write_result_t result, write_why_t code);
/* "Stopped. Not finished.", or what else asked for the stop */
void write_end_stopped(void);
/* stopped half way, the same step again finishes it */
static inline bool write_cut_short(void)
{
    return wr.result == WRITE_UNFINISHED && (wr.code == WHY_STOPPED || wr.code == WHY_STOPPED_LOCK);
}
void write_fields_off(void);
/* a pass, a check or a held LF field has the readers: no write starts */
bool write_readers_taken(void);

/* write_lf.c */
void write_lf_look(uint32_t now);
const char *write_lf_go(uint32_t now);
void write_lf_step(uint32_t now);
void write_lf_abort(void);
/* a frame or session that may write is under way, or block 0 is a stand-in: nothing cuts the field */
bool write_lf_held(void);
void write_lf_lines(write_line_t line, void *ctx);
void write_lf_finish_lines(write_line_t line, void *ctx);
const char *write_lf_uid(void);
uint32_t write_lf_percent(void);
/* before the first frame to a tag that answered no T5577 question: the Hitag question, with the field off now. 0: under way; 1: nothing there; -1: something is */
void write_lf_ask(uint32_t now);
int write_lf_asked(uint32_t now);
/* step 1 at another carrier, where a number id (NULL: none read) was heard: is it a K8678 or
 * ID8211 there? The answer comes by lfx_far_proved(). */
void write_lf_prove(uint32_t khz, const uint8_t *id, uint32_t periods, uint32_t now);

/* write_lf.c: what step 1 found, and its EM4100 number */
/* HITAG: a K8678 or ID8211; the last three: a Hitag tag that is not written */
typedef enum { LFT_OTHER, LFT_T55, LFT_HITAG, LFT_PASSWORD, LFT_KIND, LFT_UNCLEAR, LFT_EM4305 } lf_found_t;
lf_found_t write_lf_found(void);
const uint8_t *write_lf_number(void); /* NULL: none */
bool write_lf_already(void);
/* step 2 opened a T5577 with this password */
bool write_lf_opened(uint32_t *password);

/* erase.c: nothing on the readers, so the 125 kHz look; and its steps */
void erase_lf_begin(uint32_t now);
void erase_lf_step(uint32_t now);
/* erase.c: its look came to an end without a card. NULL: it goes on, else why it ends */
const char *erase_look_ended(write_why_t code, const char *why);

/* write_nt.c */
void write_nt_look(uint32_t now);
void write_nt_probe(uint32_t now);
const char *write_nt_go(uint32_t now);
void write_nt_step(uint32_t now);
bool write_nt_held(void); /* the UID pages may be half written */
void write_nt_lines(write_line_t line, void *ctx);
void write_nt_finish_lines(write_line_t line, void *ctx);
const char *write_nt_uid(void);
uint32_t write_nt_percent(void);
bool write_nt_lost(void);
void write_nt_answer(bool yes); /* to the question about a UID that goes once */

/* write_nsc.c */
void write_nsc_look(uint32_t now);
const char *write_nsc_go(uint32_t now);
void write_nsc_step(uint32_t now);
bool write_nsc_held(void); /* one half of the frame may be out, or the blank is storing */
void write_nsc_lines(write_line_t line, void *ctx);
void write_nsc_finish_lines(write_line_t line, void *ctx);
const char *write_nsc_uid(void);
uint32_t write_nsc_percent(void);
bool write_nsc_lost(void);

/* write_fel.c */
void write_fel_look(uint32_t now);
const char *write_fel_go(uint32_t now);
void write_fel_step(uint32_t now);
bool write_fel_held(void); /* a block sent is not yet read back */
void write_fel_lines(write_line_t line, void *ctx);
void write_fel_finish_lines(write_line_t line, void *ctx);
const char *write_fel_uid(void);
uint32_t write_fel_percent(void);
bool write_fel_lost(void);

/* formatted, to the sink */
void write_say(write_line_t line, void *ctx, bool red, const char *fmt, ...)
#ifdef __GNUC__
    __attribute__((format(printf, 4, 5)))
#endif
    ;

#endif
