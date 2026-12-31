/* SPDX-License-Identifier: MIT */
/* What the logic needs from the unit: hw.c, usb.c or the test fake. */
#ifndef OK_APP_PLAT_H
#define OK_APP_PLAT_H

#include <stdbool.h>
#include <stdint.h>

#include "hitags.h"
#include "em4305.h"
#include "id82.h"
#include "lf_frame.h"
#include "ok_layout.h"
#include "sim_lf.h"

uint32_t plat_millis(void);
bool plat_usb_power(void);      /* a cable is there; the battery cannot be read then */
uint32_t plat_battery_mv(void); /* last reading, 0 if none */
const char *plat_reset_reason(void);
uint32_t plat_chip_id(void);
const char *plat_serial(void);
uint32_t plat_version(void);    /* of this app: major<<24 | minor<<16 | patch */
uint32_t plat_build_time(void);
void plat_app_header(ok_image_header_t *h); /* of this app, as installed */
void plat_stack(uint32_t *now, uint32_t *worst);

void plat_reboot(void);
void plat_recovery(void);
void plat_off(void);
void plat_hang(void); /* stop feeding the watchdog */
/* between two sector writes: feed the watchdog, serve USB. Only from the main loop. */
void plat_breathe(void);

/* Card readers 0 (back) and 1 (front): reset pin, and one burst with chip select low. */
void plat_rf_npd(uint32_t reader, bool high);
void plat_rf_spi(uint32_t reader, const uint8_t *tx, uint8_t *rx, uint32_t n);

/* 125 kHz side. An edge is the µs since the one before it (at most 0x7FFF) and, in bit 15,
 * the level after it. 0: edges were lost. */
#define LF_HIGH 0x8000u
#define LF_PB3_LOW 0x8000u /* with the 125 kHz: PB3 low, for measuring HID */
#define LF_PB4_HIGH 0x4000u /* with the 125 kHz: PB4 high, for measuring a K8678 */
void plat_lf_on(uint32_t khz); /* 125, LF_FDXB_KHZ (134.2, PB4 high), 175, 250, 300, 375 or 500 */
void plat_lf_off(void);
uint32_t plat_lf_edges(uint16_t *to, uint32_t most);
/* With the 125 kHz carrier on: sends one T5577 read command (t5577.h), timed by hardware, and
 * starts the edges anew, the first one timed from its end. False if page and block are no read.
 * plat_lf_off() ends a command too, carrier off. */
bool plat_lf_read(uint32_t page, uint32_t block);
/* The same for a write, if the lock of t5577.h lets it pass; password NULL: none */
bool plat_lf_write(uint32_t block, uint32_t data, const uint32_t *password);
bool plat_lf_busy(void); /* a command is still going out */
/* The same for a command of em4305.h; a write only what its lock lets pass */
bool plat_lf_em4305(const em4305_cmd_t *c);
/* A frame of id82.h with the 125 kHz carrier on; a login waits until the carrier has been on 3 ms. */
bool plat_lf_id82(id82_op_t op);

/* With no carrier on: the session of hitags.h, carrier on and every frame and pause timed by
 * hardware. r stays the caller's and is filled until plat_lf_hts_busy() is false; the carrier
 * then stays on. plat_lf_off() ends it at once. */
void plat_lf_hts(hts_run_t *r);
bool plat_lf_hts_busy(void);
/* the same for a session of hts_write_t, at its carrier with PB3 low; the carrier is off when it
 * ends, and plat_lf_off() then leaves all as usual.
 * One that may write holds the field: until it ends, plat_lf_off() does nothing, so that no
 * cancel cuts the field while a page is programmed, and plat_lf_on() and plat_sim_start()
 * neither. At most 0.6 s. */
void plat_lf_hts_write(hts_write_t *w);
bool plat_lf_held(void);
void plat_lf_kill(void); /* off all the same: for a session that does not end */

/* Acting as a tag: own carrier off, switches tuned to khz (SIM_FDXB_KHZ: 134.2), then PB4 changes
 * after each distance of w, over and over. high: the level of the first. w stays the caller's. */
void plat_sim_start(const sim_wave_t *w, bool high, uint32_t khz);
/* Imitating NSC: PC9 changes after each of the n distances of d (42 MHz ticks), over and over,
 * high: the level forced for 10 ticks before d[0]; d[0] has the other. After every 9 passes the timer stands while again() runs, in the
 * interrupt. d stays the caller's. plat_sim_stop() and plat_lf_off() end it, PC9 low. */
void plat_nsc_sim_start(const uint8_t *d, uint32_t n, bool high, void (*again)(void));
/* Acting as a 13.56 MHz card: tick() every us microseconds from TIM3's interrupt; plat_sim_stop() and plat_lf_off()
 * end it. plat_hf_us() counts microseconds meanwhile. */
void plat_hf_tick_start(uint32_t us, void (*tick)(void));
uint16_t plat_hf_us(void);
/* PB4 low, timer off, switches low; plat_lf_off() does the same */
void plat_sim_stop(void);
/* since the start: whole frames sent, and edges that came too late */
void plat_sim_counts(uint32_t *frames, uint32_t *late);

/* Reader 1's receive signal at PA8: the times of its edges, 84 MHz counts, into at by DMA.
 * plat_nsc_stop() puts pin, timer and DMA back. */
void plat_nsc_capture(uint16_t *at, uint32_t n);
uint32_t plat_nsc_captured(void); /* so far, at most n */
void plat_nsc_stop(void);

/* to the serial port; gives up after a time limit */
void plat_serial_write(const char *s, uint32_t len);

#endif
