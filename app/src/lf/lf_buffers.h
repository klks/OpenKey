/* SPDX-License-Identifier: MIT */
/* The 125 kHz side's buffers, one user at a time: a read job, or a write. Both are stepped from the
 * main loop and refuse to start beside the other; a decoder is begun anew before each use. */
#ifndef OK_APP_LF_BUFFERS_H
#define OK_APP_LF_BUFFERS_H

#include "card.h"
#include "em4100.h"
#include "em4305.h"
#include "hitags.h"
#include "lf_fdxb.h"
#include "lf_hid.h"
#include "lf_id.h"
#include "t5577.h"

/* used one after the other: the listening, then the words of a T5577 as they come */
typedef union {
    struct { /* at 125 kHz both listen */
        em4100_t em;
        lf_hid_t hid;
        lfid_t id;
    } at;
    lf_fdxb_t fdx;
    uint32_t t55[T55_WORDS];
    hts_run_t hts;
    struct {
        em4305_job_t job;
        uint16_t raw[EM4305_RAW];
    } em4305;
    /* a write's alone: its listening and its Hitag sessions */
    t55_rx_t t55_rx;
    hts_write_t hts_write;
} rd_lfm_t;

extern rd_lfm_t rd_lfm;

#endif
