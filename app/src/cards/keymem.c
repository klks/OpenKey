/* SPDX-License-Identifier: MIT */
/* New keys wait in memory; the file is rewritten from them and the key list's copy, through the journal. */
#include "keymem.h"

#include <stdio.h>
#include <string.h>

#include "app.h"
#include "cards.h"
#include "ff.h"
#include "journal.h"
#include "keylist.h"
#include "mfc.h"
#include "plat.h"
#include "session.h"
#include "settings.h"
#include "text.h"
#include "volume.h"

#define PENDING 80u /* every key of a 4K */
#define CHUNK   512u
#define LINE    14u /* 12 digits, CR, LF */
#define PATH    "keys/" KEYMEM_FILE
#define HEAD    "# keys of cards that were read, newest first\r\n"

typedef enum { P_IDLE, P_BEGIN, P_WRITE, P_COMMIT, P_APPLY } phase_t;

static uint8_t pend[PENDING][6];
static uint32_t count;
static bool forget, forgetting; /* asked for; the running change is that one */
static phase_t phase;
static uint32_t next, written; /* next: into pend[], then the copy */
static bool was_on;
static const char *error;
static FIL file;

static bool on(void)
{
    return settings_get(SET_KEYMEM);
}

void keymem_init(void)
{
    count = 0;
    forget = forgetting = false;
    phase = P_IDLE;
    error = NULL;
    was_on = on();
}

static bool built_in(const uint8_t key[6], const uint8_t uid4[4])
{
    for (uint32_t i = 0; i < MFC_KEYS; i++) {
        uint8_t calc[6];
        if (mfc_keys[i].use != KEY_CALC) {
            if (!memcmp(mfc_keys[i].key, key, 6))
                return true;
        } else if (uid4) {
            mfc_uid_key(uid4, mfc_keys[i].key, calc);
            if (!memcmp(calc, key, 6))
                return true;
        }
    }
    return false;
}

static int find(const uint8_t key[6])
{
    for (uint32_t i = 0; i < count; i++) {
        if (!memcmp(pend[i], key, 6))
            return (int)i;
    }
    return -1;
}

void keymem_add(const uint8_t key[6], const uint8_t uid4[4])
{
    if (!on() || built_in(key, uid4))
        return;
    keymem_yield(); /* the file is written again, with this one */
    int at = find(key);
    uint32_t n = at >= 0 ? (uint32_t)at : count < PENDING ? count++ : PENDING - 1; /* full: the oldest goes */
    memmove(pend[1], pend[0], 6 * n);
    memcpy(pend[0], key, 6);
    error = NULL;
}

void keymem_note(const card_t *c)
{
    if (c->kind != CARD_CLASSIC || c->id.uid_len < 4)
        return;
    const uint8_t *uid4 = c->id.uid + c->id.uid_len - 4;
    for (uint32_t i = 2u * mfc_types[c->type].sectors; i-- > 0;) { /* sector 0 ends up first */
        if (c->found[i / 2] >> (i % 2) & 1)
            keymem_add(c->key[i / 2][i % 2], uid4);
    }
}

/* the new keys are the first of the file already, in any order */
static bool known(void)
{
    uint32_t seen = 0, most = keylist_info()->memory;
    uint8_t k[6];

    for (uint32_t i = 0; i < count && i < most; i++)
        seen += keylist_key(i, k) && find(k) >= 0;
    return seen == count;
}

static void finish(const char *why)
{
    if (why)
        journal_abort();
    volume_unmount();
    session_end(SESSION_KEYS);
    phase = P_IDLE;
    error = why;
    if (forgetting)
        forget = false;
    else
        count = 0; /* written, or it cannot be */
    keylist_dirty();
    if (!why)
        app_drive_written();
}

static void begin_change(void)
{
    if (!volume_mount() || !journal_begin()) {
        finish(T("drive error"));
        return;
    }
    if (forgetting) {
        FRESULT r = f_unlink(PATH);
        if (r != FR_OK && r != FR_NO_FILE && r != FR_NO_PATH)
            finish(T("not deleted"));
        else
            phase = P_COMMIT;
        return;
    }
    FRESULT r = f_mkdir("keys");
    UINT n = 0;
    if ((r != FR_OK && r != FR_EXIST) || f_open(&file, PATH, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK ||
        f_write(&file, HEAD, sizeof HEAD - 1, &n) != FR_OK || n != sizeof HEAD - 1) {
        finish(T("not written"));
        return;
    }
    next = written = 0;
    phase = P_WRITE;
}

/* the new keys, then those of the file without them; past the limit the oldest are left out */
static void write_chunk(void)
{
    char text[CHUNK + 1];
    uint32_t len = 0, total = count + keylist_info()->memory;
    uint8_t k[6];
    UINT n = 0;

    for (; next < total && written < KEYMEM_MOST && len + LINE <= CHUNK; next++) {
        if (next < count) {
            memcpy(k, pend[next], 6);
        } else if (!keylist_key(next - count, k)) {
            finish("flash error");
            return;
        } else if (find(k) >= 0) {
            continue;
        }
        card_hex(text + len, k, 6, 0);
        memcpy(text + len + 12, "\r\n", 2);
        len += LINE;
        written++;
    }
    if (len) {
        if (f_write(&file, text, len, &n) != FR_OK || n != len)
            finish(T("drive full"));
    } else if (f_close(&file) != FR_OK) {
        finish(T("drive full"));
    } else {
        phase = P_COMMIT;
    }
}

static void change_step(void)
{
    switch (phase) {
    case P_BEGIN:
        begin_change();
        break;
    case P_WRITE:
        write_chunk();
        break;
    case P_COMMIT:
        if (!journal_commit())
            finish("flash error");
        else
            phase = P_APPLY;
        break;
    default:
        if (!journal_apply_step())
            finish("flash error"); /* finished at the next start or change */
        else if (!journal_pending())
            finish(NULL);
    }
}

void keymem_step(uint32_t now, bool may_start)
{
    if (on() != was_on) { /* the copy takes the file, or leaves it */
        was_on = on();
        keylist_dirty();
        if (!was_on) {
            if (!forgetting)
                keymem_yield();
            count = 0;
        }
    }
    if (phase != P_IDLE) {
        if (!app_running(RUN_READ | RUN_CHECK | RUN_WRITE))
            change_step();
        return;
    }
    if (!may_start || (!forget && !count))
        return;
    if (!forget) {
        if (keylist_stale() || keylist_error())
            return; /* the file as it is now is not known */
        if (known()) {
            count = 0;
            return;
        }
    }
    forgetting = forget;
    cards_unlist(); /* the volume is changed under the list */
    session_begin(SESSION_KEYS, now);
    phase = P_BEGIN;
}

void keymem_yield(void)
{
    if (phase == P_IDLE)
        return;
    if (phase == P_APPLY) { /* committed: it is finished */
        while (journal_pending() && journal_apply_step())
            plat_breathe();
        finish(NULL);
        return;
    }
    if (phase != P_BEGIN)
        journal_abort();
    volume_unmount();
    session_end(SESSION_KEYS);
    phase = P_IDLE;
}

const char *keymem_forget(void)
{
    if (!app_layout())
        return T("no drive");
    keymem_yield();
    forget = true;
    count = 0;
    error = NULL;
    return NULL;
}

void keymem_drop(void)
{
    keymem_yield();
    forget = false;
    count = 0;
}

uint32_t keymem_pending(void)
{
    return count;
}

bool keymem_forgetting(void)
{
    return forget;
}

bool keymem_writing(void)
{
    return phase != P_IDLE;
}

const char *keymem_error(void)
{
    return error;
}
