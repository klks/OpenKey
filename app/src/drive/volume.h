/* SPDX-License-Identifier: MIT */
/* What the firmware does with the drive's file system: first setup, format, free space. */
#ifndef OK_APP_VOLUME_H
#define OK_APP_VOLUME_H

#include <stdbool.h>
#include <stdint.h>

/* REPORT: hwreport.c has the drive; it is not stepped here */
typedef enum { JOB_NONE, JOB_SETUP, JOB_FORMAT, JOB_REPORT } job_t;

void job_reset(void); /* no job, nothing mounted */
/* SETUP erases the whole SPI flash and writes the layout header last. */
void job_start(job_t kind);
void job_hold(job_t kind); /* the drive is taken, nothing is erased or forgotten */
void job_release(void);
/* One small step; call while job_running() is not JOB_NONE. */
void job_step(void);
job_t job_running(void);
uint32_t job_percent(void);
const char *job_error(void); /* of the last job, NULL if it succeeded */

/* The one mounted volume of the app; false if the drive cannot be read as a volume. */
bool volume_mount(void);
void volume_unmount(void);
uint32_t volume_generation(void); /* changes when what was open is no longer valid */
const void *volume_fs(void);      /* the FATFS */

/* False if the drive cannot be read as a volume. */
bool volume_free(uint32_t *free_kb);

#endif
