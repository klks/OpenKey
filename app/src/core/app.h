/* SPDX-License-Identifier: MIT */
/* The app's state and what keys and commands can do with it. No hardware of its own. */
#ifndef OK_APP_APP_H
#define OK_APP_APP_H

#include <stdbool.h>
#include <stdint.h>

#include "reading.h"

#define APP_GOOD_AFTER_MS 5000u
#define APP_EMPTY_MS 3000u /* "Battery empty" is read this long */

typedef enum { REPORT_NONE, REPORT_INSTALLED, REPORT_RETURNED } report_t;
typedef enum { DRIVE_NONE, DRIVE_READY, DRIVE_UNREADABLE } drive_state_t;
typedef enum { ACTION_NONE, ACTION_REBOOT, ACTION_RECOVERY, ACTION_OFF } action_t;

void app_init(void);
/* works: UI, USB and SPI flash are up, which lets the app mark itself good. */
void app_step(uint32_t now, bool works);

bool app_layout(void);
drive_state_t app_drive(uint32_t *free_kb);
void app_drive_look(void); /* read the free space again, if the PC is quiet */

/* the PC's side of the drive */
bool app_medium_present(void);
bool app_medium_changed(void); /* true once after the firmware changed the drive */
bool app_medium_stale(void);   /* that is still to be told */
void app_medium_refused(void); /* the PC was told there is none */
bool app_usb_write(uint32_t lba, const uint8_t *sector);

/* what saved cards need to know about the drive */
bool app_pc_quiet(uint32_t ms);  /* the PC has not written for this long */
uint32_t app_write_count(void);  /* sectors the PC has written */
void app_drive_written(void);    /* the firmware changed it */

/* NULL on success, else why not */
const char *app_setup(void);
const char *app_format(void);
/* one pass each */
const char *app_detect(read_where_t where);
const char *app_read(read_where_t where);
const char *app_read_found(uint32_t i); /* of the last detect */
const char *app_write_look(void);        /* step 1 of WRITE */
const char *app_write_look_phone(uint32_t which); /* write_look_phone() */
const char *app_write_look_at(uint32_t khz); /* one carrier, for a script (write.h) */
const char *app_mf_magic(void); /* write_magic() */
const char *app_write_seal(void); /* the page's "Seal this blank?" was answered yes */
const char *app_erase_look(void);        /* step 1 of ERASE */
/* where the keys look; kept until switched off */
read_where_t app_where(void);
void app_set_where(read_where_t where);
const char *app_update_confirm(void);
/* a job, a test, a write or an action has the unit */
bool app_busy(void);

/* what runs, for app_running(); each start names the ones it waits for */
typedef enum {
    RUN_ACTION = 1u << 0, /* switching off or restarting */
    RUN_JOB = 1u << 1,    /* setup, format, the report's turn at the drive */
    RUN_UPDATE = 1u << 2, /* an update arriving */
    RUN_CARDS = 1u << 3,  /* a saved card loaded, saved, renamed or deleted */
    RUN_SCAN = 1u << 4,   /* the saved cards being listed */
    RUN_REPORT = 1u << 5,
    RUN_READ = 1u << 6,   /* DETECT or READ */
    RUN_CHECK = 1u << 7,  /* a check or measurement of the readers, finding keys */
    RUN_WRITE = 1u << 8,  /* WRITE or ERASE */
    RUN_SIM = 1u << 9,
    RUN_FREQ = 1u << 10,
    RUN_TEST = 1u << 11,
    RUN_WIFI = 1u << 12,
} run_t;
#define RUN_DRIVE (RUN_JOB | RUN_UPDATE | RUN_CARDS | RUN_REPORT)                     /* change the drive */
#define RUN_RADIO (RUN_READ | RUN_CHECK | RUN_WRITE | RUN_SIM | RUN_FREQ | RUN_TEST) /* the readers or the LF part */
#define RUN_ALONE (RUN_ACTION | RUN_DRIVE | RUN_RADIO) /* for a job that runs beside nothing */
bool app_running(uint32_t what); /* any of what */

report_t app_report(void);
void app_report_done(void);

/* happens a moment later, so that the answer still gets out */
void app_later(action_t a);
action_t app_pending(void);
bool app_battery_empty(void); /* that is why it switches off */

#endif
