/* SPDX-License-Identifier: MIT */
/* READ of a FeliCa card: docs/spec/felica.md section 3 "Finding the open services", and the Lite-S of section 4.
 * One exchange a step; never a write, never Authentication1. */
#include <string.h>

#include "felica.h"

#define MISSES     3u     /* answers missing in a row: the card is looked for */
#define SCAN_CODES 16384u /* service numbers 0 to 3FF, attributes 08 to 17 */
#define ATTRS      16u

enum { L_POLL, L_THERE, L_RESP, L_CHECK, L_DONE };
enum { J_LITE, J_LITE_READ, J_SYS, J_IDM, J_SCAN, J_BLOCKS, J_DONE };

const uint8_t fel_lite_list[] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
                                 0x0C, 0x0D, 0x0E, 0x82, 0x83, 0x84, 0x85, 0x86, 0x88, 0x90, 0x92, 0xA0};
const uint32_t fel_lite_count = sizeof fel_lite_list;

void fel_lite_begin(fel_lite_t *l)
{
    memset(l, 0, sizeof *l);
}

/* an answer missed or garbled: again, up to MISSES */
static bool again(uint8_t *misses)
{
    return ++*misses < MISSES;
}

fel_job_end_t fel_lite_step(fel_lite_t *l, const fel_card_t *c)
{
    fel_poll_t p;
    fel_rx_t rx;
    uint8_t mode, st[2], block[16];
    uint16_t check = FEL_LITE_CHECK;
    fel_end_t e;

    switch (l->step) {
    case L_POLL:
        e = fel_polling(c->reader, FEL_SYS_LITE, 0, 0, &p, &rx);
        if (e == FEL_OK) {
            l->misses = 0;
            l->step = memcmp(p.idm, c->idm, FEL_ID) ? L_DONE : L_RESP;
        } else if (e == FEL_NONE || !again(&l->misses)) {
            l->misses = 0;
            l->step = L_THERE;
        }
        break;
    case L_THERE: /* no 88B4: still there at all? */
        e = fel_polling(c->reader, FEL_SYS_ANY, 0, 0, &p, &rx);
        if (e == FEL_OK && !memcmp(p.idm, c->idm, FEL_ID))
            l->step = L_DONE;
        else if (!again(&l->misses))
            return FJ_GONE;
        break;
    case L_RESP: /* a Lite-S does not answer it */
        e = fel_request_response(c, &mode);
        if (e == FEL_NONE) {
            l->misses = 0;
            l->step = L_CHECK;
        } else if (e == FEL_OK || !again(&l->misses)) {
            l->step = L_DONE;
        }
        break;
    case L_CHECK:
        e = fel_read(c, FEL_LITE_RO, &check, 1, block, st);
        if (e == FEL_OK) {
            l->lite = !st[0];
            l->step = L_DONE;
        } else if (!again(&l->misses)) {
            l->step = L_DONE;
        }
        break;
    default:
        break;
    }
    return l->step == L_DONE ? FJ_DONE : FJ_MORE;
}

void fel_job_begin(fel_job_t *j, uint32_t reader, card_t *c)
{
    memset(j, 0, sizeof *j);
    j->card.reader = reader;
    memcpy(j->card.idm, c->fel.idm, FEL_ID);
    memcpy(j->card.pmm, c->fel.pmm, FEL_ID);
    fel_lite_begin(&j->lite);
    j->step = J_LITE;
}

static void add_service(card_t *c, uint16_t code, uint8_t system)
{
    card_fel_service_t s = {.code = code, .system = system, .flags = code & 1u ? FEL_SV_OPEN : 0};

    if (c->fel.services >= FEL_SERVICES)
        c->fel.more = true;
    else
        card_fel_set(c, c->fel.services++, &s);
}

static void lite_take(card_t *c)
{
    card_fel_t *f = &c->fel;

    c->fel.ic = FEL_IC_LITE_S;
    f->systems = 1;
    f->sys[0] = FEL_SYS_LITE;
    memcpy(f->sys_idm[0], f->idm, FEL_ID);
    f->services = 0;
    add_service(c, FEL_LITE_RW, 0);
    add_service(c, FEL_LITE_RO, 0);
}

/* the next open service from j->service on; false: none */
static bool next_open(fel_job_t *j, const card_t *c)
{
    while (j->service < c->fel.services && !(card_fel_service(c, j->service).flags & FEL_SV_OPEN))
        j->service++;
    if (j->service >= c->fel.services)
        return false;
    memcpy(j->card.idm, c->fel.sys_idm[card_fel_service(c, j->service).system], FEL_ID);
    j->at = 0;
    return true;
}

static fel_job_end_t missed(fel_job_t *j)
{
    if (again(&j->misses))
        return FJ_MORE;
    j->lost = true;
    return FJ_GONE;
}

/* a Lite-S: the blocks of the list, three at a time while they answer together */
static fel_job_end_t lite_read(fel_job_t *j, card_t *c)
{
    uint16_t blocks[FEL_READ_MAX];
    uint8_t out[16 * FEL_READ_MAX], st[2];
    uint32_t n = 0;

    while (n < (j->single ? 1u : FEL_READ_MAX) && j->at + n < fel_lite_count) {
        blocks[n] = fel_lite_list[j->at + n];
        n++;
    }
    fel_end_t e = fel_read(&j->card, FEL_LITE_RO, blocks, n, out, st);
    if (e != FEL_OK)
        return missed(j);
    j->misses = j->refound = 0;
    if (st[0] && n > 1) { /* one of them refused: one at a time, for these */
        j->single = (uint8_t)n;
        return FJ_MORE;
    }
    if (!st[0]) {
        for (uint32_t i = 0; i < n; i++)
            card_put(c, blocks[i] * 16u, out + 16 * i, 16);
        card_fel_service_t s = card_fel_service(c, 1);
        s.blocks = (uint16_t)(s.blocks + n);
        card_fel_set(c, 1, &s);
    }
    j->at = (uint16_t)(j->at + n);
    if (j->single)
        j->single--;
    if (j->at >= fel_lite_count)
        j->step = J_DONE;
    return FJ_MORE;
}

/* Request Service over the next codes of this system */
static fel_job_end_t scan(fel_job_t *j, card_t *c)
{
    uint16_t codes[FEL_SCAN], versions[FEL_SCAN];
    uint32_t n = 0;

    while (n < FEL_SCAN && j->at + n < SCAN_CODES) {
        uint32_t k = j->at + n;
        codes[n++] = (uint16_t)((k / ATTRS) << 6 | (0x08u + k % ATTRS));
    }
    fel_end_t e = fel_request_service(&j->card, codes, n, versions);
    if (e != FEL_OK)
        return missed(j);
    j->misses = j->refound = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (versions[i] != 0xFFFFu)
            add_service(c, codes[i], j->sys);
    }
    j->at = (uint16_t)(j->at + n);
    if (j->at < SCAN_CODES)
        return FJ_MORE;
    if (++j->sys < c->fel.systems) {
        j->step = J_IDM;
    } else {
        j->service = 0;
        j->step = next_open(j, c) ? J_BLOCKS : J_DONE;
    }
    return FJ_MORE;
}

/* the blocks of one open service, until the card says there are no more */
static fel_job_end_t blocks_step(fel_job_t *j, card_t *c)
{
    card_fel_service_t s = card_fel_service(c, j->service);
    uint16_t blocks[FEL_READ_MAX];
    uint8_t out[16 * FEL_READ_MAX], st[2];
    uint32_t n = 0, room = card_fel_room(c) - j->used; /* all services are in the table by now */

    if (!room) {
        do { /* this one and the open ones never reached */
            s.flags |= FEL_SV_CUT;
            card_fel_set(c, j->service++, &s);
            if (!next_open(j, c))
                break;
            s = card_fel_service(c, j->service);
        } while (true);
        j->step = J_DONE;
        return FJ_MORE;
    }
    for (; n < (j->single ? 1u : FEL_READ_MAX) && n < room; n++) /* a group failed: one at a time to its end */
        blocks[n] = (uint16_t)(j->at + n);
    fel_end_t e = fel_read(&j->card, s.code, blocks, n, out, st);
    if (e != FEL_OK)
        return missed(j);
    j->misses = j->refound = 0;
    if (st[0] && n > 1) {
        j->single = 1;
        return FJ_MORE;
    }
    if (st[0]) {
        if (st[1] != FEL_ST_BEYOND) {
            s.flags |= FEL_SV_FAIL;
            card_fel_set(c, j->service, &s);
        }
    } else {
        if (!s.blocks)
            s.first = j->used;
        memcpy(c->data + 16u * j->used, out, 16 * n);
        memset(c->known + 2u * j->used, 0xFF, 2 * n);
        j->used = (uint16_t)(j->used + n);
        s.blocks = (uint16_t)(s.blocks + n);
        card_fel_set(c, j->service, &s);
        j->at = (uint16_t)(j->at + n);
        if (j->at < 0xFFFFu - FEL_READ_MAX)
            return FJ_MORE;
    }
    j->single = 0;
    j->service++;
    j->step = next_open(j, c) ? J_BLOCKS : J_DONE;
    return FJ_MORE;
}

/* the card again after it went: the same IDm, then on where it was */
static fel_job_end_t find_again(fel_job_t *j, card_t *c)
{
    fel_poll_t p;
    fel_rx_t rx;

    if (j->refound >= MISSES ||
        fel_polling(j->card.reader, FEL_SYS_ANY, 0, 0, &p, &rx) != FEL_OK || memcmp(p.idm, c->fel.idm, FEL_ID))
        return FJ_GONE;
    j->refound++;
    j->lost = false;
    j->misses = 0;
    return FJ_MORE;
}

fel_job_end_t fel_job_step(fel_job_t *j, card_t *c)
{
    if (j->lost)
        return find_again(j, c);
    switch (j->step) {
    case J_LITE: {
        fel_job_end_t r = fel_lite_step(&j->lite, &j->card);
        if (r == FJ_GONE) {
            j->lost = true;
            fel_lite_begin(&j->lite);
            return FJ_GONE;
        }
        if (r == FJ_DONE && j->lite.lite) {
            lite_take(c);
            j->at = j->single = 0;
            j->step = J_LITE_READ;
        } else if (r == FJ_DONE) {
            j->lite.misses = 0;
            j->step = J_SYS;
        }
        return FJ_MORE;
    }
    case J_LITE_READ:
        return lite_read(j, c);
    case J_SYS: {
        uint32_t n;
        fel_end_t e = fel_request_systems(&j->card, c->fel.sys, FEL_SYSTEMS, &n);
        if (e != FEL_OK && again(&j->misses))
            return FJ_MORE;
        j->misses = 0;
        if (e != FEL_OK || !n) { /* the system Polling named, if any */
            if (!c->fel.systems)
                c->fel.sys[0] = FEL_SYS_ANY;
            n = 1;
        }
        c->fel.systems = (uint8_t)n;
        j->systems = (uint8_t)n;
        memcpy(c->fel.sys_idm[0], c->fel.idm, FEL_ID);
        j->sys = 0;
        j->at = 0;
        j->step = J_SCAN;
        return FJ_MORE;
    }
    case J_IDM: { /* each system has its own IDm */
        fel_poll_t p;
        fel_rx_t rx;
        fel_end_t e = fel_polling(j->card.reader, c->fel.sys[j->sys], 0, 0, &p, &rx);
        if (e != FEL_OK)
            return missed(j);
        j->misses = j->refound = 0;
        memcpy(c->fel.sys_idm[j->sys], p.idm, FEL_ID);
        memcpy(j->card.idm, p.idm, FEL_ID);
        memcpy(j->card.pmm, p.pmm, FEL_ID);
        j->at = 0;
        j->step = J_SCAN;
        return FJ_MORE;
    }
    case J_SCAN:
        return scan(j, c);
    case J_BLOCKS:
        return blocks_step(j, c);
    default:
        return FJ_DONE;
    }
}

uint32_t fel_job_percent(const fel_job_t *j)
{
    switch (j->step) {
    case J_LITE_READ:
        return 10u + 85u * j->at / fel_lite_count;
    case J_IDM:
    case J_SCAN:
        return 5u + 80u * (j->sys * SCAN_CODES + j->at) / (SCAN_CODES * (j->systems ? j->systems : 1u));
    case J_BLOCKS:
        return 90u;
    case J_DONE:
        return 99u;
    default:
        return 2u;
    }
}

uint32_t fel_blocks_read(const card_t *c)
{
    uint32_t n = 0;

    if (c->fel.ic == FEL_IC_LITE_S) {
        for (uint32_t i = 0; i < fel_lite_count; i++)
            n += card_byte_known(c, fel_lite_list[i] * 16u);
        return n;
    }
    for (uint32_t i = 0; i < c->fel.services; i++)
        n += card_fel_service(c, i).blocks;
    return n;
}

uint32_t fel_locked(const card_t *c)
{
    uint32_t n = 0;

    for (uint32_t i = 0; i < c->fel.services; i++)
        n += !(card_fel_service(c, i).flags & FEL_SV_OPEN);
    return n;
}

const char *fel_ic_name(const card_t *c)
{
    return c->fel.ic == FEL_IC_LITE_S ? "FeliCa Lite-S" : "FeliCa";
}

bool fel_block_at(const card_t *c, uint32_t k, uint32_t *service, uint32_t *block, const uint8_t **data)
{
    const card_fel_t *f = &c->fel;

    if (f->ic == FEL_IC_LITE_S) {
        for (uint32_t i = 0; i < fel_lite_count; i++) {
            uint32_t at = fel_lite_list[i] * 16u;
            if (card_byte_known(c, at) && !k--) {
                *service = 1; /* 000B */
                *block = fel_lite_list[i];
                *data = c->data + at;
                return true;
            }
        }
        return false;
    }
    for (uint32_t i = 0; i < f->services; i++) {
        card_fel_service_t s = card_fel_service(c, i);
        if (k < s.blocks) {
            *service = i;
            *block = k;
            *data = c->data + 16u * (s.first + k);
            return true;
        }
        k -= s.blocks;
    }
    return false;
}
