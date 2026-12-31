/* SPDX-License-Identifier: MIT */
/* The serial port's answers, when the PC reads slowly or not at all. */
#ifndef OK_APP_SERIAL_OUT_H
#define OK_APP_SERIAL_OUT_H

#include <stdbool.h>
#include <stdint.h>

#define SERIAL_WAIT_MS 200u /* for the PC to take an answer, in one round of the main loop */

/* the USB serial port, or the test's */
typedef struct {
    uint32_t (*write)(const char *s, uint32_t len); /* into the FIFO; returns what fitted */
    void (*flush)(void);
    bool (*ready)(void);
    void (*task)(void);
    uint32_t (*millis)(void);
} serial_port_t;

void serial_out_write(const serial_port_t *port, const char *s, uint32_t len);
void serial_out_taken(void); /* the PC has taken a packet */
void serial_out_retry(void); /* a command has come: its answer gets a wait of its own */
void serial_out_round(void); /* the main loop goes round: a new wait budget */

#endif
