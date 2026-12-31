/* SPDX-License-Identifier: MIT */
/* docs/spec/felica.md sections 3 to 5. Runs in an interrupt while the main loop may change the card: an address comes
 * from card_fel_begin()'s numbers only. */
#include "card_fel.h"

#include <string.h>

#include "felica.h"

#define ASK_SYSTEM 1u /* request codes of a Polling */
#define ASK_SPEED  2u
#define SPEED_212  0x01u
#define SERVICES   16u   /* in one read */
#define NODES      32u   /* in one Request Service */
#define LEAST      13u   /* bytes of the shortest read or write: a service, the number of blocks */
#define LITE_LEAST 15u   /* the same for a Lite-S: a block too */
#define WRITE_BLOCKS 2u  /* more do not fit a command */
#define LITE_BLOCKS 4u   /* in one read of a Lite-S */
#define LITE_WRITE  2u   /* in one write: the second is MAC_A */
#define ATTRIBUTE   0x3Fu /* of a service code */
#define RANDOM_RW   0x09u /* no key */
#define RANDOM_RO   0x0Bu
#define NODE_AREA0  0x0000u
#define NODE_SYSTEM 0xFFFFu

/* status flags */
#define NO_ENTRY    0xFFu /* flag 1: not about an entry of a list */
enum { S_SERVICES = 0xA1, S_BLOCKS = 0xA2, S_ORDER = 0xA3, S_LOCKED = 0xA5, S_NO_SERVICE = 0xA6, S_MODE = 0xA7,
       S_BLOCK = FEL_ST_BEYOND, S_REG = 0xA9, S_MACS = 0xB0, S_AUTH = 0xB1, S_NO_RC = 0xB2 };
enum { S_MEMORY = 0x70, S_WORN = 0x71 }; /* with NO_ENTRY: not written; written, a warning */

/* blocks of a Lite-S */
enum { B_RC = 0x80, B_ID = 0x82, B_D_ID = 0x83, B_SER_C = 0x84, B_SYS_C = 0x85, B_CKV = 0x86, B_CK = 0x87,
       B_MC = FEL_LITE_MC, B_MAC = 0x81, B_WCNT = 0x90, B_MAC_A = 0x91, B_STATE = 0x92, B_CHECK = FEL_LITE_CHECK };

typedef struct {
    uint8_t mode, service; /* index into the command's list */
    uint16_t block;
} element_t;

_Static_assert(LEAST + 18 * (WRITE_BLOCKS + 1) > CARD_FEL_COMMAND, "a write of more blocks fits");
_Static_assert((CARD_BYTES - sizeof(card_fel_service_t)) / 16u <= CARD_FEL_ALONE, "a block with that number");

typedef struct {
    uint8_t blocks, list, data; /* where in the command: the first element, what follows the last one */
} request_t;

/* a block of data[] is known; the card may be another by now */
static bool there(const card_t *c, uint32_t block)
{
    return c->kind == CARD_FELICA && c->known[2 * block] == 0xFF && c->known[2 * block + 1] == 0xFF;
}

/* a block with what the reader wrote; NULL: not known */
static const uint8_t *look(const card_fel_side_t *t, uint32_t block)
{
    if (t->c->kind != CARD_FELICA)
        return NULL;
    for (uint8_t i = t->puts; i != t->settled;) {
        const card_fel_put_t *w = &t->put[--i % CARD_FEL_PUTS];
        if (w->block == block || w->twin == block)
            return w->data;
    }
    return there(t->c, block) ? t->c->data + 16 * block : NULL;
}

static uint32_t key_of(const card_fel_side_t *t, uint32_t i)
{
    card_fel_service_t s = card_fel_service(t->c, i);

    return (uint32_t)s.system << 16 | s.code;
}

/* a service of this system; -1: none */
static int find(const card_fel_side_t *t, uint32_t system, uint16_t code)
{
    uint32_t want = system << 16 | code, low = 0, high = t->services;

    while (low < high) {
        uint32_t mid = (low + high) / 2;
        if (key_of(t, t->order[mid]) < want)
            low = mid + 1;
        else
            high = mid;
    }
    return low < t->services && key_of(t, t->order[low]) == want ? t->order[low] : -1;
}

/* not known: as from the factory */
static void take_mc(card_fel_side_t *t)
{
    const uint8_t *mc = t->c->data + 16u * B_MC;
    bool known = there(t->c, B_MC);

    t->rw = known ? (uint16_t)(mc[0] | mc[1] << 8) : 0xFFFF;
    t->system_rw = !known || mc[2] == 0xFF;
    t->key_rw = known && mc[5] == 0x01;
    t->restricted = known ? (uint16_t)(mc[6] | mc[7] << 8) : 0;
    t->mc = known;
    t->by_login = known ? (uint16_t)(mc[8] | mc[9] << 8) : 0;
    t->by_mac = known ? (uint16_t)(mc[10] | mc[11] << 8) : 0;
    if (known && mc[3] == 0x01) {
        t->systems = 2;
        t->sys[1] = FEL_SYS_NDEF;
        memcpy(t->idm[1], t->idm[0], FEL_ID);
    }
}

bool card_fel_takes(const card_t *c)
{
    const uint8_t *mc = c->data + 16u * B_MC;

    if (c->kind != CARD_FELICA)
        return false;
    if (c->fel.ic == FEL_IC_LITE_S)
        return there(c, B_MC) && (mc[2] == 0xFF || (mc[0] & ~mc[8] & ~mc[10]) ||
                                  (mc[1] & ~mc[9] & ~mc[11] & 0x7F));
    for (uint32_t i = 0; i < c->fel.services && i < FEL_SERVICES; i++) {
        card_fel_service_t s = card_fel_service(c, i);
        if ((s.code & ATTRIBUTE) == RANDOM_RW && (s.flags & FEL_SV_OPEN) && s.blocks)
            return true;
    }
    return false;
}

void card_fel_begin(card_fel_side_t *t, card_t *c)
{
    static const uint8_t none[FEL_ID];
    const card_fel_t *f = &c->fel;

    memset(t, 0, sizeof *t);
    t->c = c;
    memcpy(t->pmm, f->pmm, FEL_ID);
    memcpy(t->idm[0], f->idm, FEL_ID);
    t->lite = f->ic == FEL_IC_LITE_S;
    if (t->lite) {
        t->systems = 1;
        t->sys[0] = FEL_SYS_LITE;
        take_mc(t);
        return;
    }
    t->services = f->services < FEL_SERVICES ? f->services : FEL_SERVICES;
    t->room = (uint16_t)((CARD_BYTES - t->services * sizeof(card_fel_service_t)) / 16u);
    for (uint32_t i = 0, k; i < t->services; i++) {
        uint32_t key = key_of(t, i);
        for (k = i; k && key_of(t, t->order[k - 1]) > key; k--)
            t->order[k] = t->order[k - 1];
        t->order[k] = (uint8_t)i;
    }
    t->systems = f->systems < FEL_SYSTEMS ? f->systems : FEL_SYSTEMS;
    for (uint32_t i = 0; i < t->systems; i++) {
        t->sys[i] = f->sys[i];
        if (memcmp(f->sys_idm[i], none, FEL_ID)) {
            memcpy(t->idm[i], f->sys_idm[i], FEL_ID);
        } else { /* not read: the same but for the system number */
            memcpy(t->idm[i], f->idm, FEL_ID);
            t->idm[i][0] = (uint8_t)((f->idm[0] & 0x0F) | i << 4);
        }
    }
}

/* the first system the two bytes fit, FF fits any; -1: none */
static int system_of(const card_fel_side_t *t, const uint8_t asked[2])
{
    for (uint32_t i = 0; i < t->systems; i++) {
        if ((asked[0] == 0xFF || asked[0] == t->sys[i] >> 8) && (asked[1] == 0xFF || asked[1] == (uint8_t)t->sys[i]))
            return (int)i;
    }
    return !t->systems && asked[0] == 0xFF && asked[1] == 0xFF ? 0 : -1;
}

/* the system with this IDm; -1: another card's */
static int own_system(const card_fel_side_t *t, const uint8_t idm[FEL_ID])
{
    for (uint32_t i = 0; i < t->systems || !i; i++) {
        if (!memcmp(t->idm[i], idm, FEL_ID))
            return (int)i;
    }
    return -1;
}

static void add(card_fel_answer_t *a, uint8_t high, uint8_t low)
{
    a->data[a->head++] = high;
    a->data[a->head++] = low;
}

static card_fel_said_t polling(const card_fel_side_t *t, const uint8_t *p, card_fel_answer_t *a)
{
    int i = system_of(t, p + 1);

    if (i < 0)
        return CARD_FEL_SILENT;
    memcpy(a->data + 1, t->idm[i], FEL_ID);
    memcpy(a->data + 1 + FEL_ID, t->pmm, FEL_ID);
    a->head = 1 + 2 * FEL_ID;
    if (p[3] == ASK_SYSTEM && t->systems)
        add(a, (uint8_t)(t->sys[i] >> 8), (uint8_t)t->sys[i]);
    else if (p[3] == ASK_SPEED)
        add(a, 0, SPEED_212);
    a->len = a->head;
    a->after_us = CARD_FEL_SLOT0_US; /* slot 0 is there for any number of slots */
    return CARD_FEL_POLLED;
}

/* key versions are not known: 0000 for what is there */
static card_fel_said_t request_service(const card_fel_side_t *t, uint32_t system, const uint8_t *p, uint32_t n,
                                       card_fel_answer_t *a)
{
    uint32_t count = n > 1u + FEL_ID ? p[1 + FEL_ID] : 0;

    if (!count || count > NODES || n < 2u + FEL_ID + 2 * count)
        return CARD_FEL_SILENT;
    a->nodes = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint16_t node = (uint16_t)(p[2 + FEL_ID + 2 * i] | p[3 + FEL_ID + 2 * i] << 8);
        if (node == NODE_AREA0 || node == NODE_SYSTEM || find(t, system, node) >= 0)
            a->nodes |= 1u << i;
    }
    a->data[a->head++] = (uint8_t)count;
    a->len = (uint8_t)(a->head + 2 * count);
    return CARD_FEL_ANSWER;
}

/* its length */
static uint32_t element(const uint8_t *p, element_t *e)
{
    e->mode = p[0] >> 4 & 7u;
    e->service = p[0] & 0x0Fu;
    e->block = p[1];
    if (p[0] & 0x80)
        return 2;
    e->block |= (uint16_t)(p[2] << 8);
    return 3;
}

/* a block of a Lite-S that MC makes RW */
static bool lite_rw(const card_fel_side_t *t, uint32_t block)
{
    switch (block) {
    case B_RC:
    case B_MAC_A:
    case B_STATE:
        return true;
    case B_ID:
    case B_SER_C:
        return t->system_rw;
    case B_CKV:
    case B_CK:
        return t->system_rw || t->key_rw;
    case B_MC:
        return t->system_rw || t->rw >> 15;
    default:
        return block <= FEL_LITE_REG && t->rw >> block & 1;
    }
}

/* flag 2 for a block of a Lite-S, 0: it can be read. macs: blocks before it that are MAC; first: no others are */
static uint8_t lite_block(const card_fel_side_t *t, uint16_t code, uint32_t block, uint32_t macs, bool first)
{
    if (code == FEL_LITE_RW && !lite_rw(t, block))
        return S_BLOCK;
    switch (block) {
    case B_RC:
    case B_CK:
        return 0;
    case B_MAC: /* over nothing; else it needs the card key */
        return first ? 0 : S_BLOCK;
    case B_MAC_A:
        return macs ? S_MACS : S_NO_RC;
    case B_ID:
    case B_D_ID:
    case B_SER_C:
    case B_SYS_C:
    case B_CKV:
    case B_MC:
    case B_WCNT:
    case B_STATE:
    case B_CHECK:
        break;
    default:
        if (block > FEL_LITE_REG)
            return S_BLOCK;
        if (t->restricted >> block & 1)
            return S_AUTH;
    }
    return look(t, block) ? 0 : S_BLOCK;
}

static card_fel_said_t refuse(card_fel_answer_t *a, uint8_t flag1, uint8_t flag2)
{
    add(a, flag1, flag2);
    a->len = a->head;
    return CARD_FEL_REFUSED;
}

/* flag 1 for entry i of the block list */
static uint8_t entry(uint32_t i)
{
    return (uint8_t)(1u << i % 8);
}

/* the counts and the length of a read or write; what follows is ignored. CARD_FEL_READ: all right so far */
static card_fel_said_t request(const card_fel_side_t *t, const uint8_t *p, uint32_t n, bool write, card_fel_answer_t *a,
                               request_t *r)
{
    if (n < (t->lite ? LITE_LEAST : LEAST))
        return CARD_FEL_SILENT;
    uint32_t services = p[1 + FEL_ID], at = 2 + FEL_ID + 2 * services;
    if (!services || services > (t->lite ? 1u : SERVICES))
        return refuse(a, NO_ENTRY, S_SERVICES);
    if (at >= n)
        return CARD_FEL_SILENT;
    uint32_t blocks = p[at++];
    if (!blocks || blocks > (!t->lite ? CARD_FEL_BLOCKS : write ? LITE_WRITE : LITE_BLOCKS))
        return refuse(a, NO_ENTRY, S_BLOCKS);
    r->blocks = (uint8_t)blocks;
    r->list = (uint8_t)at;
    for (uint32_t i = 0; i < blocks; i++) {
        if (at >= n)
            return CARD_FEL_SILENT;
        at += p[at] & 0x80 ? 2 : 3;
    }
    r->data = (uint8_t)at;
    return at + (write ? 16 * blocks : 0) <= n ? CARD_FEL_READ : CARD_FEL_SILENT;
}

/* flag 2 for an element and the service it uses, 0: right so far. *service: in the table, not for a Lite-S */
static uint8_t used(const card_fel_side_t *t, uint32_t system, const uint8_t *p, bool write, const element_t *e, uint16_t *code,
                    uint32_t *service)
{
    if (e->mode)
        return S_MODE;
    if (e->service >= p[1 + FEL_ID])
        return S_ORDER;
    p += 2 + FEL_ID + 2 * e->service;
    *code = (uint16_t)(p[0] | p[1] << 8);
    if (t->lite)
        return *code == FEL_LITE_RW || (*code == FEL_LITE_RO && !write) ? 0 : S_NO_SERVICE;
    if (!(*code & ATTRIBUTE)) /* an area, there or not */
        return S_LOCKED;
    int s = find(t, system, *code);
    if (s < 0)
        return S_NO_SERVICE;
    *service = (uint32_t)s;
    return !(card_fel_service(t->c, *service).flags & FEL_SV_OPEN) || (write && (*code & ATTRIBUTE) != RANDOM_RW) ? S_LOCKED : 0;
}

/* a block of a Standard card; false: beyond the service */
static bool block_of(const card_fel_side_t *t, uint32_t service, uint32_t number, uint32_t *block)
{
    card_fel_service_t s = card_fel_service(t->c, service);

    *block = (uint32_t)s.first + number;
    return number < s.blocks && *block < t->room;
}

/* entry by entry, the first fault is told */
static card_fel_said_t read_blocks(const card_fel_side_t *t, uint32_t system, const uint8_t *p, uint32_t n,
                                   card_fel_answer_t *a)
{
    request_t r;
    card_fel_said_t said = request(t, p, n, false, a, &r);

    if (said != CARD_FEL_READ)
        return said;
    for (uint32_t i = 0, at = r.list, macs = 0; i < r.blocks; i++) {
        element_t e;
        uint16_t code;
        uint32_t block, service = 0;
        at += element(p + at, &e);
        uint8_t flag2 = used(t, system, p, false, &e, &code, &service);
        block = e.block;
        if (!flag2 && t->lite)
            flag2 = lite_block(t, code, block, macs, macs == i);
        else if (!flag2)
            flag2 = block_of(t, service, e.block, &block) && look(t, block) ? 0 : S_BLOCK;
        if (flag2)
            return refuse(a, entry(i), flag2);
        macs += block == B_MAC;
        a->block[i] = (uint8_t)block;
    }
    add(a, 0, 0);
    a->data[a->head++] = r.blocks;
    a->len = (uint8_t)(a->head + 16 * r.blocks);
    return CARD_FEL_READ;
}

/* ---- writing ---- */

/* nothing moves past it in the compiled code */
static inline void fence(void)
{
#if defined(__GNUC__)
    __asm__ volatile("" ::: "memory");
#endif
}

static bool holds(const card_fel_side_t *t, const card_fel_put_t *w)
{
    const uint8_t *now = look(t, w->block), *twin = w->twin == CARD_FEL_ALONE ? w->data : look(t, w->twin);

    return now && twin && !memcmp(now, w->data, 16) && !memcmp(twin, w->data, 16);
}

/* all of them or none; WRITE, SAME, or REFUSED: the main loop is too slow */
static card_fel_said_t store(card_fel_side_t *t, const card_fel_put_t *w, uint32_t n)
{
    bool same = true;

    for (uint32_t i = 0; i < n; i++)
        same &= holds(t, &w[i]);
    if (same)
        return CARD_FEL_SAME;
    if ((uint8_t)(t->puts - t->settled) + n > CARD_FEL_PUTS)
        return CARD_FEL_REFUSED;
    for (; n--; w++) {
        if (holds(t, w))
            continue;
        t->put[t->puts % CARD_FEL_PUTS] = *w;
        t->puts++;
        uint32_t *touched = &t->touched[w->block / 32], bit = 1u << (w->block % 32);
        if (!(*touched & bit) && !(t->lite && w->block == B_WCNT)) {
            *touched |= bit;
            t->changed++;
        }
    }
    return CARD_FEL_WRITE;
}

static card_fel_said_t stored(card_fel_side_t *t, const card_fel_put_t *w, uint32_t n, uint8_t warning, card_fel_answer_t *a)
{
    card_fel_said_t said = store(t, w, n);

    if (said == CARD_FEL_REFUSED)
        return refuse(a, NO_ENTRY, S_MEMORY);
    add(a, warning ? NO_ENTRY : 0, warning);
    a->len = a->head;
    return said;
}

static uint32_t le24(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;
}

/* RegA and RegB may only become smaller */
static bool reg_takes(const uint8_t *now, const uint8_t *to)
{
    for (uint32_t i = 0; i < 8; i += 4) {
        if (!now || (le24(to + i) | (uint32_t)to[i + 3] << 24) > (le24(now + i) | (uint32_t)now[i + 3] << 24))
            return false;
    }
    return true;
}

/* flag 2 for writing a block of a Lite-S, 0: it can be. mac: with MAC_A */
static uint8_t lite_takes(const card_fel_side_t *t, uint32_t block, bool mac, const uint8_t *data)
{
    if (block == B_RC)
        return 0;
    if (!t->mc || !lite_rw(t, block))
        return S_BLOCK;
    if (block > FEL_LITE_REG) /* keys, locks, states: a real card takes them */
        return mac || block == B_ID ? 0 : S_BLOCK;
    if (!mac && t->by_mac >> block & 1)
        return S_BLOCK;
    if (block == FEL_LITE_REG && !reg_takes(look(t, block), data))
        return S_REG;
    return t->by_login >> block & 1 ? S_AUTH : 0;
}

/* WCNT after one more write; flag 2 of the warning. LSM table 3-3 */
static uint8_t count_up(const card_fel_side_t *t, const uint8_t *now, card_fel_put_t *w)
{
    uint32_t v = le24(now), most = t->system_rw ? 0xFFFFFFu : 0xFFFE00u;
    uint8_t warning = !t->system_rw && v > 0x2710u ? S_WORN : 0;

    if (v < most)
        v++;
    w->block = B_WCNT;
    w->twin = CARD_FEL_ALONE;
    memcpy(w->data, now, 16);
    w->data[0] = (uint8_t)v;
    w->data[1] = (uint8_t)(v >> 8);
    w->data[2] = (uint8_t)(v >> 16);
    return warning;
}

/* flag 2 for the first block of a write to a Lite-S, and its entries for the queue, *n; none for RC */
static uint8_t lite_write(const card_fel_side_t *t, uint32_t block, bool mac, const uint8_t *data, card_fel_put_t w[2],
                          uint32_t *n, uint8_t *warning)
{
    if (!(block <= FEL_LITE_REG || block == B_CKV || block == B_CK || block == B_STATE ||
          (!mac && (block == B_RC || block == B_ID || block == B_SER_C || block == B_MC))))
        return S_BLOCK;
    uint8_t flag2 = lite_takes(t, block, mac, data);
    if (flag2 || block == B_RC) /* that one is never seen again */
        return flag2;
    const uint8_t *now = look(t, block), *count = look(t, B_WCNT);
    w[0].block = (uint8_t)block;
    w[0].twin = CARD_FEL_ALONE;
    memcpy(w[0].data, data, 16);
    if (block == B_ID) /* IDd is not kept */
        memcpy(w[0].data, now ? now : t->idm[0], FEL_ID);
    *n = 1;
    if (count)
        *warning = count_up(t, count, &w[(*n)++]);
    return 0;
}

static card_fel_said_t write_blocks(card_fel_side_t *t, uint32_t system, const uint8_t *p, uint32_t n, card_fel_answer_t *a)
{
    card_fel_put_t w[WRITE_BLOCKS];
    request_t r;
    uint8_t warning = 0;
    uint32_t puts = 0;
    card_fel_said_t said = request(t, p, n, true, a, &r);

    if (said != CARD_FEL_READ)
        return said;
    for (uint32_t i = 0, at = r.list; i < r.blocks; i++) {
        const uint8_t *data = p + r.data + 16 * i;
        element_t e;
        uint16_t code;
        uint32_t block, twin, service = 0;
        at += element(p + at, &e);
        uint8_t flag2 = used(t, system, p, true, &e, &code, &service);
        if (!flag2 && t->lite) {
            if (i) /* MAC_A: the card key is not known */
                flag2 = e.block == B_MAC_A ? S_NO_RC : S_BLOCK;
            else
                flag2 = lite_write(t, e.block, r.blocks > 1, data, w, &puts, &warning);
        } else if (!flag2) {
            if (block_of(t, service, e.block, &block)) {
                /* the read only service of this number shows the same block */
                int ro = find(t, system, (uint16_t)(code ^ RANDOM_RW ^ RANDOM_RO));
                w[i].block = (uint8_t)block;
                w[i].twin = ro >= 0 && block_of(t, (uint32_t)ro, e.block, &twin) ? (uint8_t)twin : CARD_FEL_ALONE;
                memcpy(w[i].data, data, 16);
                puts++;
            } else {
                flag2 = S_BLOCK;
            }
        }
        if (flag2)
            return refuse(a, entry(i), flag2);
    }
    return stored(t, w, puts, warning, a);
}

static void settle_block(card_fel_side_t *t, uint32_t block, const uint8_t *data)
{
    if (t->lite && !card_byte_known(t->c, 16 * block) && t->c->fel.services > 1) { /* a file counts the known ones */
        card_fel_service_t s = card_fel_service(t->c, 1);
        s.blocks++;
        card_fel_set(t->c, 1, &s);
    }
    card_put(t->c, 16 * block, data, 16);
}

bool card_fel_settle(card_fel_side_t *t)
{
    if (t->settled == t->puts)
        return false;
    fence();
    const card_fel_put_t *w = &t->put[t->settled % CARD_FEL_PUTS];
    if (t->c->kind == CARD_FELICA) {
        settle_block(t, w->block, w->data);
        if (w->twin != CARD_FEL_ALONE)
            settle_block(t, w->twin, w->data);
    }
    fence();
    t->settled++; /* until here the interrupt sees it in put[] */
    return true;
}

/* ---- the commands ---- */

card_fel_said_t card_fel_packet(card_fel_side_t *t, const uint8_t *p, uint32_t n, card_fel_answer_t *a)
{
    if (!n)
        return CARD_FEL_SILENT;
    a->data[0] = (uint8_t)(p[0] + 1);
    a->at = 0;
    if (p[0] == FEL_POLLING)
        return n >= 5 ? polling(t, p, a) : CARD_FEL_SILENT;
    if (p[0] != FEL_READ && p[0] != FEL_WRITE &&
        (t->lite || (p[0] != FEL_REQ_RESPONSE && p[0] != FEL_REQ_SYSTEM && p[0] != FEL_REQ_SERVICE)))
        return CARD_FEL_OTHER;
    int system = n > FEL_ID && n <= CARD_FEL_COMMAND ? own_system(t, p + 1) : -1;
    if (system < 0)
        return CARD_FEL_SILENT;
    memcpy(a->data + 1, p + 1, FEL_ID);
    a->head = 1 + FEL_ID;
    a->after_us = CARD_FEL_SOON_US;
    if (p[0] == FEL_READ || p[0] == FEL_WRITE || p[0] == FEL_REQ_SERVICE) {
        if (t->c->kind != CARD_FELICA)
            return CARD_FEL_SILENT;
        return p[0] == FEL_READ    ? read_blocks(t, (uint32_t)system, p, n, a)
               : p[0] == FEL_WRITE ? write_blocks(t, (uint32_t)system, p, n, a)
                                   : request_service(t, (uint32_t)system, p, n, a);
    }
    if (p[0] == FEL_REQ_RESPONSE) {
        a->data[a->head++] = 0x00; /* mode 0 */
    } else {
        a->data[a->head++] = t->systems;
        for (uint32_t i = 0; i < t->systems; i++)
            add(a, (uint8_t)(t->sys[i] >> 8), (uint8_t)t->sys[i]);
    }
    a->len = a->head;
    return CARD_FEL_ANSWER;
}

uint32_t card_fel_next(const card_fel_side_t *t, card_fel_answer_t *a, uint8_t *to, uint32_t most)
{
    uint32_t n = 0;

    for (; n < most && card_fel_left(a); a->at++) {
        uint32_t i = a->at - 1u;
        if (!a->at) {
            to[n++] = (uint8_t)(a->len + 1);
        } else if (i < a->head) {
            to[n++] = a->data[i];
        } else if (a->data[0] == FEL_REQ_SERVICE + 1) {
            to[n++] = a->nodes >> ((i - a->head) / 2) & 1 ? 0x00 : 0xFF;
        } else {
            uint32_t block = a->block[(i - a->head) / 16], in = (i - a->head) % 16;
            if (!in && t->lite && (block == B_RC || block == B_CK || block == B_MAC)) {
                memset(a->now, 0, 16);
            } else if (!in) { /* whole: the main loop may be settling it */
                const uint8_t *from = look(t, block);
                if (!from) { /* cut short: the reader drops it */
                    a->at = a->len + 1u;
                    break;
                }
                memcpy(a->now, from, 16);
            }
            to[n++] = a->now[in];
        }
    }
    return n;
}
