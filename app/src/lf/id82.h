/* SPDX-License-Identifier: MIT */
/* The frames that put an EM4100 number onto an ID8265 or ID8210. docs/spec/id8265_id8210.md */
#ifndef OK_APP_ID82_H
#define OK_APP_ID82_H

#include <stdbool.h>
#include <stdint.h>

#include "lf_frame.h"

#define ID82_PASSWORDS 2u
#define ID82_CONFIG    0x05800000u /* Manchester, 64 periods, blocks 0 and 1 */

/* us at 125 kHz: the break, the carrier of 0, 1 and the code violation */
#define ID82_BREAK_US     62u
#define ID82_ZERO_US      103u
#define ID82_ONE_US       183u
#define ID82_VIOLATION_US 233u
#define ID82_WARM_US      3000u /* carrier before the first frame */
#define ID82_GAP_MS       20u   /* carrier after each frame */

/* in the order they are sent: a login, then the three blocks */
typedef enum {
    ID82_LOGIN_0, /* password 00 00 00 00 */
    ID82_LOGIN_1, /* password 9A C4 99 9C */
    ID82_BLOCK_0,
    ID82_BLOCK_1,
    ID82_SETTING,
} id82_op_t;

/* crc: polynomial 1021, start 0, over bits in the order they are sent */
uint16_t id82_crc(const uint8_t *bytes, uint32_t bits);

/* The lock: w0, w1 are the two halves of the EM4100 frame. Closed: no frame at all. */
void id82_lock_open(uint32_t w0, uint32_t w1);
void id82_lock_close(void);
/* The only maker of a frame: there is none for another password, block or content. */
bool id82_frame(id82_op_t op, lf_frame_t *f);

#endif
