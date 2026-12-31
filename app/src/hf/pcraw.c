/* SPDX-License-Identifier: MIT */
/* One job: field, select, the exchange. The field stays on only for "keep". */
#include "pcraw.h"

#include <string.h>

#include "app.h"
#include "reading.h"
#include "text.h"


enum { IDLE, OFF, BOOT, FIELD, FIND, RUN, HELD };

static pcraw_job_t job;
static pcraw_result_t res;
static iso_find_t find;
static uint8_t state;
static uint32_t at, started;

void pcraw_init(void)
{
    state = IDLE;
}

static void off(void)
{
    iso_lock_close();
    fm_power(job.reader, false);
    state = IDLE;
}

void pcraw_stop(void)
{
    if (state == IDLE)
        return;
    if (state != HELD)
        res.why = T("stopped");
    off();
}

bool pcraw_busy(void)
{
    return state != IDLE && state != HELD;
}

bool pcraw_held(void)
{
    return state == HELD;
}

const pcraw_job_t *pcraw_job(void)
{
    return &job;
}

const pcraw_result_t *pcraw_result(void)
{
    return &res;
}

const char *pcraw_start(uint32_t now, const pcraw_job_t *j)
{
    if (pcraw_busy() || app_running(RUN_ACTION | RUN_JOB | RUN_RADIO)) /* finding keys is a check */
        return T("busy");
    /* a kept field is used as it is: no new select */
    bool kept = state == HELD && j->op == PCRAW_FRAME && j->reader == job.reader;
    if (!kept)
        reading_stop(); /* ends a kept field too */
    job = *j;
    memset(&res, 0, sizeof res);
    started = at = now;
    if (kept) {
        state = RUN;
    } else {
        fm_power(job.reader, false);
        state = OFF;
    }
    return NULL;
}

static void fail(const char *why)
{
    res.why = why;
    off();
}

static void block_job(void)
{
    const uint8_t *uid4 = res.id.uid + res.id.uid_len - 4;

    if (!iso_login(job.reader, job.slot, job.block, job.key, uid4)) {
        res.why = T("login refused");
    } else if (job.op == PCRAW_READ) {
        if (!iso_read(job.reader, job.block, res.data))
            res.why = T("read refused");
    } else {
        iso_plan_t plan = {.reader = job.reader, .uid_len = res.id.uid_len};
        memcpy(plan.uid, res.id.uid, res.id.uid_len);
        plan.blocks[job.block / 8] |= (uint8_t)(1u << (job.block % 8));
        iso_lock_open(&plan);
        if (!job.block && !iso_lock_block0(job.data)) {
            res.why = T("bad check byte");
        } else {
            iso_write_t w = iso_write(job.reader, job.block, job.data);
            res.why = w == ISO_WRITTEN ? NULL : w == ISO_REFUSED ? T("write refused")
                      : w == ISO_SILENT  ? T("no answer to the write")
                                         : T("not sent: access bits that contradict themselves");
        }
    }
    off();
}

/* the backdoor: also a card that no longer selects */
static void gen1a_job(void)
{
    if (res.selected)
        iso_halt(job.reader);
    iso_lock_look(job.reader);
    if (!iso_gen1a_wake(job.reader))
        res.why = T("no answer to the Gen1a wake-up");
    else if (!iso_read(job.reader, job.block, res.data))
        res.why = T("read refused");
    off();
}

void pcraw_step(uint32_t now)
{
    if (state == IDLE)
        return;
    if (state == HELD) {
        if (now - at >= PCRAW_KEEP_MS)
            off();
        return;
    }
    if (now - started >= PCRAW_JOB_MS) {
        fail(T("time is up"));
        return;
    }
    switch (state) {
    case OFF:
        if (now - at >= FM_RESET_MS) {
            fm_power(job.reader, true);
            at = now;
            state = BOOT;
        }
        break;
    case BOOT: {
        fm_boot_t b = fm_boot_step(job.reader, now, at, NULL);
        if (b == FM_UP) {
            fm_config(job.reader);
            at = now;
            state = FIELD;
        } else if (b == FM_ABSENT) {
            fail(T("The reader does not answer."));
        }
        break;
    }
    case FIELD:
        if (now - at < FM_FIELD_MS)
            break;
        if (job.op == PCRAW_FRAME && job.nosel) {
            state = RUN;
        } else {
            iso_find_begin(&find, job.reader, true);
            state = FIND;
        }
        break;
    case FIND: {
        iso_found_t found = iso_find_step(&find);
        if (found == ISO_MORE)
            break;
        res.selected = found == ISO_CARD;
        if (res.selected)
            res.id = find.id;
        if (res.selected || job.op == PCRAW_GEN1A)
            state = RUN;
        else
            fail(found == ISO_MANY ? T("several cards") : T("no card"));
        break;
    }
    default:
        if (job.op == PCRAW_GEN1A) {
            gen1a_job();
        } else if (job.op != PCRAW_FRAME) {
            block_job();
        } else {
            res.io.tx = job.tx;
            res.io.tx_len = job.len;
            res.io.tx_bits = job.bits;
            res.io.tx_crc = job.crc;
            res.io.wait = true;
            res.end = iso_pc_frame(job.reader, &res.io, job.ok);
            at = now;
            if (job.keep)
                state = HELD;
            else
                off();
        }
    }
}
