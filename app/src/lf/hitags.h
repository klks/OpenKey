/* SPDX-License-Identifier: MIT */
/* A blank of the Hitag S kind (K8678, ID8211): frames, answers and the order of one session.
 * docs/spec/k8678.md. At 125 to 500 kHz. Write-form frames: the login, and pages 4 and 5 behind the lock below.
 * No function takes another page. */
#ifndef OK_APP_HITAGS_H
#define OK_APP_HITAGS_H

#include <stdbool.h>
#include <stdint.h>

#include "lf_frame.h"

#define HTS_CRC_START   0xFFu
#define HTS_PASSWORD    0xBBDD3399u /* of a new blank */
#define HTS_PASSWORD_2  0xAAAAAAAAu /* of some */
#define HTS_WAIT        400u        /* periods of carrier before the first frame */
#define HTS_WAIT_LEAST  280u
#define HTS_WAIT_MOST   520u
#define HTS_WARM_US     100000u     /* option warm: carrier this long, */
#define HTS_GAP_US      5000u       /* then off, for the tag to start again */
#define HTS_NONE_US     40000u      /* option none: listened from carrier on */
#define HTS_REPEAT      5u          /* UID requests until one is decoded */
#define HTS_REPEAT_MOST 8u
#define HTS_BREAK       8u          /* periods; 6 to 10 may be tried */
#define HTS_BREAK_LEAST 6u
#define HTS_BREAK_MOST  10u
#define HTS_PAGES       64u
#define HTS_PROOF_K8678  0x680439E0u /* page 43 */
#define HTS_PROOF_ID8211 0x680639E0u
#define HTS_WRITE_REPEAT HTS_REPEAT  /* UID requests of a writing session */
#define HTS_RAW         24u         /* distances kept of each answer */
/* us from the end of a frame to its answer at PB5, 38 us earlier than the tag sends */
#define HTS_ANSWER_AT   1622u       /* 204 to 212 periods */
#define HTS_DATA_AT     5728u       /* after a data frame, the programming time: 716 to 726 */

/* CRC-8, polynomial 1D, over the n lowest bits of v, the highest first */
uint8_t hts_crc(uint8_t crc, uint64_t v, uint32_t n);

/* ---- frames ---- */

void hts_uid_frame(lf_frame_t *f);
void hts_select_frame(uint32_t uid, lf_frame_t *f);
bool hts_read_frame(uint32_t page, lf_frame_t *f); /* false: no such page */
void hts_login_frame(lf_frame_t *f);               /* "write page 64" */
/* the data after it; false for anything but the two known passwords */
bool hts_password_frame(uint32_t password, lf_frame_t *f);
/* a break of so many periods; a whole 0 stays 20, a whole 1 28 */
void hts_timing(uint32_t breaks, lf_timing_t *t);
/* the same at 175 to 500 kHz, k8678.md "Other carriers"; the periods before the first frame there */
void hts_carrier_timing(uint32_t khz, uint32_t breaks, lf_timing_t *t);
uint16_t hts_carrier_wait(uint32_t khz); /* 0: no such carrier */

/* ---- answers ---- */

/* e: edges as plat_lf_edges() gives them, the first timed from the end of the frame. */
/* AC at 64 periods, start mark three 1: the 32 bits of a UID */
bool hts_decode_ac(const volatile uint16_t *e, uint32_t n, uint32_t *uid);
/* something answered a UID request in that coding, decoded or not */
bool hts_ac_answered(const volatile uint16_t *e, uint32_t n);
/* Manchester at 32 periods, start mark six 1: the bits after it, 1 to 40. at: HTS_ANSWER_AT or
 * HTS_DATA_AT */
bool hts_decode_manchester(const volatile uint16_t *e, uint32_t n, uint32_t at, uint32_t bits, uint64_t *out);

/* ---- a session ---- */

typedef enum { HTS_UID, HTS_SELECT, HTS_LOGIN, HTS_PASS, HTS_PAGE, HTS_STEPS } hts_step_t;
typedef enum { HTS_GOING, HTS_DONE, HTS_FAILED, HTS_NEEDS_LOGIN } hts_end_t;

typedef struct {
    bool sent, good;      /* good: decoded, and for a login "01" */
    uint16_t edges, first; /* how many; us from the end of the frame to the first */
    uint16_t raw[HTS_RAW]; /* the distances after it */
} hts_heard_t;

typedef struct {
    int8_t page;             /* < 0: UID and SELECT only */
    int8_t last;             /* < 0: the one page; else all from page to here */
    bool login, high;        /* high: PB3 */
    bool load, warm, none;   /* PB4 high; carried off and on first; no frame */
    uint8_t breaks, repeat;
    uint16_t wait;           /* periods */
    uint16_t khz;            /* of the carrier */
} hts_opt_t;
#define HTS_OPT_USUAL ((hts_opt_t){.page = -1, .last = -1, .breaks = HTS_BREAK, .repeat = HTS_REPEAT, .wait = HTS_WAIT, .khz = 125})

typedef struct {
    hts_opt_t opt;
    uint8_t step, end;           /* hts_step_t of the next frame, hts_end_t */
    bool config_right, data_right; /* their CRC */
    uint32_t uid, config, data;
    hts_heard_t heard[HTS_STEPS]; /* of the UID requests, the last one */
    uint8_t before;               /* UID requests before it, none decoded */
    struct {
        uint16_t edges, first;
    } tried[HTS_REPEAT_MOST - 1];
    /* several pages: those done, and of each the word, whether decoded, whether its CRC fits */
    uint8_t at;
    bool again; /* this one has failed once */
    uint8_t got[HTS_PAGES / 8], right[HTS_PAGES / 8];
    uint32_t words[HTS_PAGES];
} hts_run_t;

void hts_begin(hts_run_t *r, const hts_opt_t *opt);
/* the next frame and how long to listen after it; false: the session is over */
bool hts_next(hts_run_t *r, lf_frame_t *f, uint32_t *listen_us);
/* what came in that time; with none, what came from carrier on, kept as the first step's */
void hts_answer(hts_run_t *r, const volatile uint16_t *e, uint32_t n);

/* ---- an EM4100 number onto a blank (docs/WRITE.md) ---- */

/* a configuration of this family that sends pages 4 and 5 as they have to be sent */
bool hts_config_blank(uint32_t config);  /* byte 0 says 2048 bit */
bool hts_config_locked(uint32_t config); /* pages 4 and 5 */
bool hts_config_sends(uint32_t config);  /* pages 4 and 5, Manchester, 64 periods */

/* at 500 kHz PB5 loses the pages: nothing is read there, and the tag is taken by its configuration
 * and login alone. What it sends by itself is the read back (write_lf.c) */
#define HTS_CONFIG_K8678 0xDAA40000u /* a blank K8678 */
static inline bool hts_blind(uint32_t khz)
{
    return khz == 500;
}

/* what may be written: two words that are an EM4100 frame, onto the tag that showed this UID,
 * configuration and page 43 at this carrier. Closed until opened, and then only WRITE's. */
bool hts_lock_open(uint32_t uid, uint32_t config, uint32_t proof, uint32_t page4, uint32_t page5, uint32_t khz);
void hts_lock_close(void);

typedef enum { HTW_UID, HTW_SELECT, HTW_LOGIN, HTW_PASS, HTW_PROOF, HTW_OLD, HTW_CMD, HTW_DATA, HTW_BACK } htw_step_t;
typedef enum {
    HTW_GOING,
    HTW_DONE,      /* looked; or both pages read back as locked */
    HTW_NO_TAG,    /* no UID */
    HTW_OTHER,     /* not the tag the lock was opened for, or the lock closed */
    HTW_NOT_BLANK, /* the configuration is of another kind */
    HTW_SILENT,    /* an answer missing or not decoded */
    HTW_PASSWORD,  /* refused */
    HTW_REFUSED,   /* a page: no "01", or it does not read back */
} htw_end_t;

typedef struct {
    bool write, second;       /* second: the other known password */
    uint8_t step, end, page;  /* page: 0 for page 4, 1 for page 5 */
    uint8_t before;           /* UID requests without answer */
    bool sent;                /* data of a page went out */
    bool unheard;             /* no "01" to the password: elsewhere than at 125, page 43 tells */
    bool login;               /* the login's "01" was heard */
    bool answered;            /* a UID answer, not decoded */
    uint32_t uid, config, proof;
    uint16_t khz;             /* of the carrier, 125 unless set before the first frame */
    uint32_t old[2];          /* pages 4 and 5 as found: looking elsewhere than at 125 */
    uint8_t reads;            /* of this page that did not do */
    bool good;                /* the last answer was what it had to be */
} hts_write_t;

/* the answers of the sessions that wrote, the last HTS_TRACE of those about the pages and of those
 * that did not do, kept until cleared */
#define HTS_TRACE     16u /* both pages of a write, with some reads asked again */
#define HTS_TRACE_RAW 16u
typedef struct {
    uint8_t session, step, page; /* htw_step_t; page 4 or 5 */
    bool good;
    uint16_t edges, first, raw[HTS_TRACE_RAW];
} hts_trace_t;
void hts_trace_clear(void);
const hts_trace_t *hts_trace(uint32_t i); /* 0: the oldest; NULL: no more */

/* write: needs the lock; else it ends after page 43, elsewhere than at 125 after page 5. Blind: a
 * look ends at the login, a writing session after the data of page 5, nothing read */
void hts_write_begin(hts_write_t *w, bool write, bool second);
bool hts_write_next(hts_write_t *w, lf_frame_t *f, uint32_t *listen_us);
void hts_write_answer(hts_write_t *w, const volatile uint16_t *e, uint32_t n);

#endif
