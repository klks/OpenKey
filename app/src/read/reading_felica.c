/* SPDX-License-Identifier: MIT */
/* FeliCa in a pass, on the back after ISO 14443-A and B, and `felica` for a script. docs/READ.md */
#include "reading_int.h"

#include <string.h>

#include "cardmode.h"
#include "felica.h"
#include "plat.h"
#include "write.h"

#define C_LIMIT_MS 2000u /* all of a `felica` command */

uint8_t rd_back_version;     /* of reader 1 at its last start in a pass */
static fel_poll_t back;      /* what answered there */
static fel_job_t job;
static read_fel_t fel_check; /* of `felica` */
static read_fel_ask_t fel_ask;

/* once a pass, only with an FM17550 on the back and nothing else found there */
bool rd_felica_due(void)
{
    if (rd.f_done || rd.round < FM_READERS || rd.missing[0] || !fel_able(rd_back_version))
        return false;
    if (rd.chosen)
        return rd_wanted.kind == FOUND_FELICA;
    if ((rd.where != WHERE_ALL && rd.where != WHERE_BACK) || (!rd.detect && rd_listed))
        return false;
    for (uint32_t i = 0; i < rd_listed; i++) {
        if (!rd_list[i].side)
            return false;
    }
    return rd_listed < READ_FOUND_MAX;
}

void rd_felica_begin(uint32_t now)
{
    rd.f_done = true;
    rd.reader = FEL_READER;
    fm_power(FEL_READER, false);
    rd.t = now;
    rd.step = S_F_LOW;
}

static void over(void)
{
    fm_power(FEL_READER, false);
    if (rd.chosen)
        rd_finish(END_NOT_FOUND);
    else
        rd.step = S_NEXT;
}

static void found(void)
{
    if (rd.chosen && memcmp(back.idm, rd_wanted.id.uid, FEL_ID)) {
        over();
        return;
    }
    rd.nsc_done = true; /* the first kind that answers on the back wins */
    if (rd.detect) {
        read_found_t *f = rd_add(FOUND_FELICA);
        f->id.uid_len = FEL_ID;
        memcpy(f->id.uid, back.idm, FEL_ID);
        over();
        return;
    }
    rd_new_card(CARD_FELICA);
    card_t *c = memcard_writable();
    c->side = FEL_READER;
    c->id.uid_len = FEL_ID;
    memcpy(c->id.uid, back.idm, FEL_ID);
    memcpy(c->fel.idm, back.idm, FEL_ID);
    memcpy(c->fel.pmm, back.pmm, FEL_ID);
    if (back.has_req) {
        c->fel.systems = 1;
        c->fel.sys[0] = (uint16_t)(back.req[0] << 8 | back.req[1]);
    }
    fel_job_begin(&job, FEL_READER, c);
    rd.lost = false;
    rd.cycle = 0;
    rd.step = S_CARD;
}

void rd_felica_step(uint32_t now)
{
    switch (rd.step) {
    case S_F_LOW:
        if (now - rd.t >= FM_RESET_MS) {
            fm_power(FEL_READER, true);
            rd.t = now;
            rd.step = S_F_BOOT;
        }
        break;
    case S_F_BOOT: {
        uint8_t v = 0;
        fm_boot_t b = fm_boot_step(FEL_READER, now, rd.t, &v);
        if (b == FM_UP && fel_able(v)) {
            fm_config(FEL_READER);
            fel_enter(FEL_READER, FEL_212);
            rd.t = now;
            rd.step = S_F_FIELD;
        } else if (b != FM_BOOTING) {
            over();
        }
        break;
    }
    default: { /* S_F_FIELD */
        fel_rx_t rx;
        if (now - rd.t < FEL_FIELD_MS)
            break;
        if (fel_polling(FEL_READER, FEL_SYS_ANY, 1, 0, &back, &rx) == FEL_OK)
            found();
        else
            over();
    }
    }
}

mfc_result_t rd_felica_card(void)
{
    fel_job_end_t r = fel_job_step(&job, memcard_writable());

    return r == FJ_DONE ? MFC_DONE : r == FJ_GONE ? MFC_GONE : MFC_MORE;
}

uint32_t rd_felica_percent(void)
{
    return fel_job_percent(&job);
}

const fel_poll_t *reading_found_fel(void)
{
    return &back;
}

/* ---- `felica` ---- */

static bool taken(void)
{
    return reading_active() || write_busy() || plat_lf_held();
}

bool reading_felica(uint32_t now, const read_fel_ask_t *a)
{
    if (taken())
        return false;
    reading_stop();
    memset(&fel_check, 0, sizeof fel_check);
    fel_ask = *a;
    fel_check.end = FEL_NONE;
    rd.ok = true;
    rd.reader = FEL_READER;
    rd.started = now;
    rd.t = now;
    rd.measure = 0;
    fm_power(FEL_READER, false);
    rd.step = F_RUN;
    return true;
}

static void check_over(void)
{
    rd_all_off();
    rd.step = S_IDLE;
}

void rd_felica_check_step(uint32_t now)
{
    read_fel_t *f = &fel_check;

    if (now - rd.started >= C_LIMIT_MS + (fel_ask.listen ? READ_LISTEN_MS : 0u)) {
        check_over();
        return;
    }
    switch (rd.measure) {
    case 0:
        if (now - rd.t >= FM_RESET_MS) {
            fm_power(FEL_READER, true);
            rd.t = now;
            rd.measure = 1;
        }
        break;
    case 1: {
        fm_boot_t b = fm_boot_step(FEL_READER, now, rd.t, &f->version);
        if (b == FM_UP && fel_ask.listen) {
            f->chip = f->version == FEL_CHIP && cm_setup();
            if (!f->chip) {
                check_over();
                break;
            }
            rd_card_mode = true;
            cm_listen_start(&fel_ask.receive);
            rd.t = now;
            rd.measure = 4;
        } else if (b == FM_UP && fel_able(f->version)) {
            f->chip = true;
            if (fel_ask.tune)
                *fel_tuning() = fel_ask.tuning;
            f->tuning = *fel_tuning();
            fm_config(FEL_READER);
            fel_enter(FEL_READER, fel_ask.speed);
            rd.t = now;
            rd.measure = 2;
        } else if (b != FM_BOOTING) {
            check_over();
        }
        break;
    }
    case 2:
        if (now - rd.t < FEL_FIELD_MS)
            break;
        f->end = fel_polling(FEL_READER, fel_ask.system, 1, 0, &f->poll, &f->rx);
        if (f->end == FEL_OK && fel_ask.blocks)
            rd.measure = 3;
        else
            check_over();
        break;
    case 4:
        if (now - rd.t >= READ_LISTEN_MS)
            check_over();
        break;
    default: {
        fel_card_t c = {FEL_READER, {0}, {0}};
        memcpy(c.idm, f->poll.idm, FEL_ID);
        memcpy(c.pmm, f->poll.pmm, FEL_ID);
        f->read_end = fel_read(&c, fel_ask.service, fel_ask.block, fel_ask.blocks, f->data, f->status);
        f->read = true;
        check_over();
    }
    }
}

const read_fel_t *reading_felica_result(void)
{
    return rd.ok ? &fel_check : NULL;
}

const read_fel_ask_t *reading_felica_asked(void)
{
    return &fel_ask;
}
