/* SPDX-License-Identifier: MIT */
#include "capture_save.h"

#include <stdio.h>

#include "app.h"
#include "capture.h"
#include "ff.h"
#include "journal.h"
#include "keymem.h"
#include "plat.h"
#include "session.h"
#include "text.h"
#include "volume.h"

#define SETTLE_LIMIT_MS 5000u /* a PC that does not ask is not waited for */

enum { P_NONE, P_WAIT, P_BEGIN, P_OPEN, P_WRITE, P_CLOSE, P_COMMIT, P_APPLY, P_HIDE };

static struct {
    uint8_t phase;
    uint32_t line, count, at;
    const char *text;
} r;

static FIL file;

void capture_save_init(void)
{
    r.phase = P_NONE;
    r.text = NULL;
}

bool capture_save_busy(void)
{
    return r.phase != P_NONE;
}

const char *capture_save_text(void)
{
    return r.text;
}

const char *capture_save_start(void)
{
    if (!capture_count())
        return T("no logins");
    if (capture_save_busy())
        return NULL;
    if (!app_layout() && !app_running(RUN_JOB)) /* a setup makes one */
        return r.text = T("Not saved: no drive");
    r.count = capture_count(); /* fixed now, so a late login does not shift the lines */
    r.phase = P_WAIT;
    r.at = plat_millis();
    r.text = T("Saving...");
    return NULL;
}

static void release(const char *text)
{
    session_end(SESSION_REPORT);
    session_show();
    r.phase = P_NONE;
    r.text = text;
    job_release();
    app_drive_written();
}

static void fail(const char *why)
{
    journal_abort();
    volume_unmount();
    release(why);
}

/* one line of the file; false when there are no more. Numbers hex, first byte on air first. */
static bool line_of(uint32_t i, char *out, size_t size)
{
    if (i == 0) {
        ok_snprintf(out, size, "OpenKey captured reader logins\r\n");
    } else if (i == 1) {
        ok_snprintf(out, size, "uid block key nt nr ar\r\n");
    } else if (i - 2 < r.count) {
        const capture_login_t *l = capture_login(i - 2);
        const uint8_t *u = capture_uid(), *nt = l->nt, *nr = l->answer, *ar = l->answer + 4;
        ok_snprintf(out, size,
                    "%02X%02X%02X%02X %02X %c %02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X\r\n",
                    u[0], u[1], u[2], u[3], l->cmd[1], l->cmd[0] == 0x61 ? 'B' : 'A', nt[0], nt[1],
                    nt[2], nt[3], nr[0], nr[1], nr[2], nr[3], ar[0], ar[1], ar[2], ar[3]);
    } else {
        return false;
    }
    return true;
}

void capture_save_step(uint32_t now)
{
    char text[80];
    UINT done;
    size_t n;
    FRESULT res;

    switch (r.phase) {
    case P_NONE:
        break;
    case P_WAIT:
        if (app_running(RUN_JOB | RUN_UPDATE | RUN_CARDS | RUN_WRITE | RUN_FREQ | RUN_TEST)) {
            r.at = now; /* only the PC is waited for with a limit */
        } else if (session_quiet()) {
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
        if (f_open(&file, CAPTURE_FILE, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) {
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
            release(T("Saved " CAPTURE_FILE));
        break;
    default:
        break;
    }
}
