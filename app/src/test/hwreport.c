/* SPDX-License-Identifier: MIT */
#include "hwreport.h"

#include <stdio.h>

#include "app.h"
#include "ff.h"
#include "hwtest.h"
#include "journal.h"
#include "keymem.h"
#include "plat.h"
#include "session.h"
#include "text.h"
#include "volume.h"

#define SETTLE_LIMIT_MS 5000u /* a PC that does not ask is not waited for */

enum { P_NONE, P_WAIT, P_BEGIN, P_OPEN, P_WRITE, P_CLOSE, P_COMMIT, P_APPLY, P_HIDE };

static struct {
    uint8_t phase, line;
    uint32_t at;
    const char *text;
} r;

static FIL file;

void report_init(void)
{
    r.phase = P_NONE;
    r.text = NULL;
}

bool report_busy(void)
{
    return r.phase != P_NONE;
}

const char *report_text(void)
{
    return r.text;
}

const char *report_start(void)
{
    if (!app_layout())
        return T("no drive");
    if (app_running(RUN_ACTION | RUN_DRIVE | RUN_WRITE | RUN_FREQ | RUN_TEST))
        return T("busy");
    r.phase = P_WAIT;
    r.at = plat_millis();
    r.text = T("Saving...");
    return NULL;
}

static void release(const char *text)
{
    session_end(SESSION_REPORT);
    session_show(); /* a PC that did not ask, or a change that failed */
    r.phase = P_NONE;
    r.text = text;
    job_release();
    app_drive_written(); /* the PC reads it again */
}

static void fail(const char *why)
{
    journal_abort();
    volume_unmount();
    release(why);
}

/* one line of the file; false when there are no more */
static bool line_of(uint32_t i, char *out, size_t size)
{
    uint32_t v = plat_version();

    if (i == 0)
        ok_snprintf(out, size, "OpenKey %u.%u.%u hardware test\r\n", (unsigned)(v >> 24), (unsigned)(v >> 16 & 0xFF),
                 (unsigned)(v & 0xFFFF));
    else if (i == 1)
        ok_snprintf(out, size, "processor %08lx\r\n", (unsigned long)plat_chip_id());
    else if (i == 2)
        ok_snprintf(out, size, "serial %s\r\n", plat_serial());
    else if (i - 3 < T_COUNT) {
        hwtest_line((hwtest_t)(i - 3), out, size - 2);
        size_t n = 0;
        while (out[n])
            n++;
        ok_snprintf(out + n, size - n, "\r\n");
    } else {
        return false;
    }
    return true;
}

void report_step(uint32_t now)
{
    char text[128];
    UINT done;
    size_t n;
    FRESULT res;

    switch (r.phase) {
    case P_WAIT:
        if (!app_running(RUN_JOB | RUN_CARDS) && session_quiet()) {
            keymem_yield();
            job_hold(JOB_REPORT);
            session_begin(SESSION_REPORT, now);
            r.at = now;
            r.phase = P_BEGIN;
        } else if (now - r.at >= SESSION_WAIT_MS) {
            r.phase = P_NONE;
            r.text = T("Not saved: PC is busy");
        }
        break;
    case P_BEGIN:
        if (!volume_mount() || !journal_begin()) {
            fail(T("Not saved: drive error"));
            break;
        }
        res = f_mkdir("logs");
        if (res != FR_OK && res != FR_EXIST)
            fail(T("Not saved: drive error"));
        else
            r.phase = P_OPEN;
        break;
    case P_OPEN:
        if (f_open(&file, "logs/test.txt", FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) {
            fail(T("Not saved: drive error"));
        } else {
            r.line = 0;
            r.phase = P_WRITE;
        }
        break;
    case P_WRITE:
        if (!line_of(r.line, text, sizeof text)) {
            r.phase = P_CLOSE;
            break;
        }
        for (n = 0; text[n]; n++) {
        }
        if (f_write(&file, text, (UINT)n, &done) != FR_OK || done != n)
            fail(T("Not saved: drive full"));
        r.line++;
        break;
    case P_CLOSE:
        if (f_close(&file) != FR_OK)
            fail(T("Not saved: drive full"));
        else
            r.phase = P_COMMIT;
        break;
    case P_COMMIT:
        if (!journal_commit())
            fail("Not saved: flash error");
        else
            r.phase = P_APPLY;
        break;
    case P_APPLY:
        if (!journal_apply_step()) {
            fail("Not saved: flash error");
        } else if (!journal_pending()) {
            volume_unmount();
            session_end(SESSION_REPORT);
            r.phase = P_HIDE;
        }
        break;
    case P_HIDE: /* until the PC has noticed that the drive was gone */
        session_step(now);
        if (!session_hidden() || now - r.at >= SETTLE_LIMIT_MS)
            release(T("Saved logs/test.txt"));
        break;
    default:
        break;
    }
}
