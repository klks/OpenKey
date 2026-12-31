/* SPDX-License-Identifier: MIT */
/* The module as docs/spec/wifi.md, section 7 has it. Used while fake_wm.on. */
#ifndef FAKE_WIFI_H
#define FAKE_WIFI_H

#include <stdbool.h>
#include <stdint.h>

typedef enum { FAKE_JOIN_OK, FAKE_JOIN_WRONG, FAKE_JOIN_SILENT, FAKE_JOIN_NO_EVENTS } fake_join_t;

typedef struct {
    bool on, fitted;
    bool echo;          /* comes back after each reset */
    bool transparent;   /* left in it: hears nothing before "+++" */
    bool deaf;          /* a banner, then no answer */
    uint32_t scan_error;
    uint32_t scan_delay; /* ms of silence before a scan answers */
    uint32_t row_ms;     /* between two rows, 0: 200 */
    uint32_t busy;      /* that many scans and joins answer "busy" */
    fake_join_t join;
    const char *password; /* the right one */
    /* what the module stores */
    uint32_t mask, autoconn, status;
    bool radio;
    /* seen */
    uint32_t resets;
    char log[2048]; /* every line sent, each with "\n" */
} fake_wm_t;

extern fake_wm_t fake_wm;

void fake_wm_reset(void); /* off again */
void fake_wm_start(void); /* fitted and on */
void fake_wm_open(void);
void fake_wm_power(bool on);
void fake_wm_nrst(bool low);
void fake_wm_send(const char *s);
int fake_wm_read(void);
bool fake_wm_sent(const char *part);

#endif
