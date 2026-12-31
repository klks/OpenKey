/* SPDX-License-Identifier: MIT */
/* docs/spec/ntag.md sections 2, 3 and 5; lock bits, counters: the data sheets of NTAG213/215/216, MF0ULX1, MF0ICU1 and
 * MF0ICU2. Runs in an interrupt while the main loop may change the card: an address comes from card_nt_begin()'s
 * numbers only. */
#include "card_nt.h"

#include <string.h>

#include "iso14443a.h"

enum { READ = 0x30, FAST_READ = 0x3A, GET_VERSION = 0x60, READ_SIG = 0x3C, READ_CNT = 0x39, PWD_AUTH = 0x1B,
       WRITE = 0xA2, COMPAT_WRITE = 0xA0, INCR_CNT = 0xA5, ULC_AUTH = 0x1A, SECTOR_SELECT = 0xC2, HLTA = 0x50 };

#define NAK_ARGUMENT 0x0u
#define NAK_CRC      0x1u
#define NAK_COUNTER  0x4u
#define NAK_WRITE    0x5u
#define COMMAND      8u    /* the longest one, with CRC_A */
#define ALL          0xFu  /* the four bytes of a page */
#define PROT         0x80u /* of the access byte: for reading too */
#define CFGLCK       0x40u
#define CNT_ON       0x10u
#define CNT_PWD      0x08u
#define ULC_WRITE    0x01u /* page 43: protected for writing only */
#define I2C_ACCESS   228u
#define I2C_AUTH0    227u
#define ULC_COUNTER  41u
#define ULC_AUTH0    42u
#define ULC_KEY      44u   /* and up: never read */

static bool bit(const uint32_t *map, uint32_t page)
{
    return map[page / 32] >> (page % 32) & 1;
}

static bool hidden(const card_nt_side_t *t, uint32_t page)
{
    return page == t->pwd || page == t->pwd + 1u;
}

static bool readable(const card_nt_side_t *t, uint32_t page)
{
    return page < t->pages && bit(t->open, page) && (page < t->first || t->authed);
}

static bool is_ulc(const card_nt_side_t *t)
{
    return t->info == &nt_types[NT_ULC];
}

/* the newest entry of the queue for it */
static card_nt_put_t *waiting(card_nt_side_t *t, uint32_t item)
{
    for (uint8_t i = t->puts; i != t->settled;) {
        card_nt_put_t *p = &t->put[--i % CARD_NT_PUTS];
        if (p->item == item)
            return p;
    }
    return NULL;
}

/* a page as it is now; which bytes of it are known, a bit each */
static uint32_t look(card_nt_side_t *t, uint32_t page, uint8_t out[4])
{
    const card_nt_put_t *p = waiting(t, page);

    memcpy(out, p ? p->data : t->c->data + 4 * page, 4);
    return p ? ALL : t->c->known[page / 2] >> (page % 2 * 4) & ALL;
}

static uint32_t le24(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;
}

static uint32_t counter(card_nt_side_t *t, uint32_t i)
{
    const card_nt_put_t *p = waiting(t, CARD_NT_PAGES + i);

    return p ? le24(p->data) : t->c->nt.counter[i];
}

/* the settings that a write can change */
static void take(card_nt_side_t *t)
{
    const nt_info_t *info = t->info;
    bool ulc = is_ulc(t);
    uint32_t auth0 = ulc ? ULC_AUTH0 : info->cfg ? info->cfg : info->pwd ? I2C_AUTH0 : 0;
    uint32_t access = ulc ? ULC_AUTH0 + 1u : info->cfg ? info->cfg + 1u : I2C_ACCESS, at = ulc ? 0 : 3;
    uint8_t b[4];

    t->stale = false;
    t->lock = look(t, 2, b) >> 2 == 3 ? b[2] | (uint32_t)b[3] << 8 : 0xFFFFu;
    t->dyn = info->dyn && look(t, info->dyn, b) == ALL ? le24(b) : 0xFFFFFFu;
    if (t->pwd < CARD_NT_PAGES) {
        t->has_word = look(t, t->pwd, t->word) == ALL;
        bool has_pack = (look(t, t->pwd + 1u, b) & 3) == 3;
        t->pack[0] = has_pack ? b[0] : 0;
        t->pack[1] = has_pack ? b[1] : 0;
    }
    bool known = look(t, access, b) & 1;
    uint8_t how = b[0];
    t->cfg_locked = !known || how & CFGLCK;
    if (info->flags & NT_CNT1) {
        t->counters = known && how & CNT_ON ? 4 : 0;
        t->counters_pwd = how & CNT_PWD;
    }
    if (auth0 && look(t, auth0, b) >> at & 1) { /* else as card_nt_begin() found it */
        t->closed = b[at];
        /* an access byte that could not be read lies behind the password itself */
        t->first = known && (ulc ? how & ULC_WRITE : !(how & PROT)) ? t->pages : t->closed;
    }
}

bool card_nt_takes(const card_t *c)
{
    return c->kind == CARD_ULTRALIGHT && c->nt.type < NT_TYPES && nt_types[c->nt.type].flags & NT_WRITE;
}

bool card_nt_begin(card_nt_side_t *t, card_t *c)
{
    const nt_info_t *info = &nt_types[c->nt.type < NT_TYPES ? c->nt.type : NT_UNKNOWN];
    bool any = false;
    uint32_t unread = CARD_NT_PAGES;

    memset(t, 0, sizeof *t);
    if (c->kind != CARD_ULTRALIGHT)
        return false;
    t->c = c;
    t->info = info;
    t->pages = c->nt.pages < CARD_NT_PAGES ? c->nt.pages : CARD_NT_PAGES;
    t->pwd = info->pwd && info->pwd + 1u < t->pages ? info->pwd : CARD_NT_PAGES;
    for (uint32_t p = 0; p < t->pages; p++) {
        bool known = nt_page_known(c, p) && !(is_ulc(t) && p >= ULC_KEY);
        any |= known;
        if (known || hidden(t, p))
            t->open[p / 32] |= 1u << (p % 32);
        else if (unread == CARD_NT_PAGES)
            unread = p;
    }
    /* if the configuration was not read: what follows the pages that were is protected */
    t->first = (uint16_t)(info->pwd && unread < t->pages ? unread : t->pages);
    t->closed = (uint16_t)((info->pwd || is_ulc(t)) && unread < t->pages ? unread : t->pages);
    if (info->flags & NT_CNT3)
        t->counters = 7;
    take(t);
    return any;
}

void card_nt_selected(card_nt_side_t *t)
{
    t->authed = false;
    t->left = 0;
    t->compat = 0;
    t->selected = true;
}

static card_nt_said_t refuse(card_nt_side_t *t, uint8_t nak)
{
    t->nak = nak;
    t->authed = false;
    return CARD_NT_NAK;
}

static void answer(card_nt_side_t *t, const uint8_t *from, uint32_t n)
{
    t->from = from;
    t->left = (uint16_t)(n + 2);
    t->crc = ISO_CRC_A_START;
}

static card_nt_said_t pages(card_nt_side_t *t, uint32_t page, uint32_t n)
{
    answer(t, NULL, 4 * n);
    t->page = (uint8_t)page;
    t->off = 0;
    return CARD_NT_READ;
}

/* last included */
static bool all_readable(const card_nt_side_t *t, uint32_t from, uint32_t last)
{
    if (last >= t->pages || (last >= t->first && !t->authed))
        return false;
    for (uint32_t w = from / 32; w <= last / 32; w++) {
        uint32_t want = 0xFFFFFFFFu;
        if (w == from / 32)
            want &= 0xFFFFFFFFu << (from % 32);
        if (w == last / 32)
            want &= 0xFFFFFFFFu >> (31 - last % 32);
        if ((t->open[w] & want) != want)
            return false;
    }
    return true;
}

static bool password_right(const card_nt_side_t *t, const uint8_t pwd[4])
{
    /* known: given by the user, a file or a reader, not the 00 a tag shows */
    return t->has_word && !memcmp(t->word, pwd, 4);
}

/* ---- writing ---- */

/* user pages a dynamic lock bit closes, and the number of such bits; not for Ultralight C */
static uint32_t dyn_step(const nt_info_t *info)
{
    return info->user_last < 40 ? 2 : 16;
}

static uint32_t dyn_bits(const nt_info_t *info)
{
    return (info->user_last - 16u) / dyn_step(info) + 1;
}

/* the lock bit of a page */
static bool locked(const card_nt_side_t *t, uint32_t page)
{
    uint32_t bit;

    if (page < 16)
        return t->lock >> page & 1;
    if (!is_ulc(t))
        bit = (page - 16) / dyn_step(t->info);
    else if (page < 40)
        bit = (page < 28 ? 1 : 2) + (page - 16) / 4;
    else
        bit = 12 + (page < ULC_KEY ? page - ULC_COUNTER : 3);
    return t->dyn >> bit & 1;
}

/* the bits of page 2, then of the dynamic page, that no block-locking bit holds */
static uint32_t lock_free(const card_nt_side_t *t)
{
    return 0x0007u | (t->lock & 1 ? 0 : 0x0008u) | (t->lock & 2 ? 0 : 0x03F0u) | (t->lock & 4 ? 0 : 0xFC00u);
}

static uint32_t dyn_free(const card_nt_side_t *t)
{
    uint32_t free = 0xFFFFFFu;

    if (is_ulc(t)) /* bytes 2 and 3 are not written */
        return 0x0F11u | (t->dyn & 1 ? 0 : 0x0Eu) | (t->dyn & 0x10 ? 0 : 0xE0u) | (~t->dyn >> 8 & 0xFu) << 12;
    for (uint32_t i = 0; i < dyn_bits(t->info); i++) {
        if (t->dyn >> (16 + i / 2) & 1)
            free &= ~(1u << i);
    }
    return free;
}

static bool writable(card_nt_side_t *t, uint32_t page)
{
    const nt_info_t *info = t->info;
    uint8_t b[4];

    if (!(info->flags & NT_WRITE) || page < 2 || page >= t->pages || (page >= t->closed && !t->authed))
        return false;
    bool added = page == 2 || page == info->dyn || (is_ulc(t) && page == ULC_COUNTER);
    if ((added || page == 3) && look(t, page, b) != ALL)
        return false;
    if (page == 2 || page == info->dyn || hidden(t, page))
        return true;
    if (info->cfg && page >= info->cfg)
        return !t->cfg_locked;
    return !locked(t, page);
}

static card_nt_said_t store(card_nt_side_t *t, uint32_t item, const uint8_t data[4])
{
    card_nt_put_t *w = waiting(t, item);

    if (w == &t->put[t->settled % CARD_NT_PUTS])
        w = NULL; /* maybe on its way into the card */
    bool one_more = !w;
    if (one_more) {
        if ((uint8_t)(t->puts - t->settled) >= CARD_NT_PUTS) /* the main loop is too slow */
            return refuse(t, NAK_WRITE);
        w = &t->put[t->puts % CARD_NT_PUTS];
    }
    w->item = (uint16_t)item;
    memcpy(w->data, data, 4);
    if (one_more)
        t->puts++;
    if (!bit(t->touched, item)) {
        t->touched[item / 32] |= 1u << (item % 32);
        t->changed++;
    }
    return CARD_NT_WRITE;
}

/* a page that is writable() */
static card_nt_said_t write_page(card_nt_side_t *t, uint32_t page, const uint8_t p[4])
{
    uint8_t now[4], to[4];
    uint32_t known = look(t, page, now);

    memcpy(to, p, 4);
    if (page == 2) {
        uint32_t add = (p[2] | (uint32_t)p[3] << 8) & lock_free(t);
        to[0] = now[0];
        to[1] = now[1];
        to[2] = (uint8_t)(now[2] | add);
        to[3] = (uint8_t)(now[3] | add >> 8);
    } else if (page == 3) {
        for (uint32_t i = 0; i < 4; i++)
            to[i] |= now[i];
    } else if (page == t->info->dyn) {
        uint32_t add = le24(p) & dyn_free(t);
        for (uint32_t i = 0; i < 3; i++)
            to[i] = (uint8_t)(now[i] | add >> 8 * i);
        to[3] = now[3];
    } else if (is_ulc(t) && page == ULC_COUNTER) { /* the first time any value, then 0 to 15 */
        uint32_t v = now[0] | (uint32_t)now[1] << 8;
        v += v ? p[0] & 0xFu : p[0] | (uint32_t)p[1] << 8;
        if (v > 0xFFFF)
            return refuse(t, NAK_ARGUMENT);
        to[0] = (uint8_t)v;
        to[1] = (uint8_t)(v >> 8);
        to[2] = now[2];
        to[3] = now[3];
    }
    if (known == ALL && !memcmp(now, to, 4))
        return CARD_NT_SAME;
    card_nt_said_t said = store(t, page, to);
    if (said == CARD_NT_WRITE) {
        t->stale = true;
        if (!is_ulc(t) || page < ULC_KEY)
            t->open[page / 32] |= 1u << (page % 32);
        if (t->info->flags & (NT_CNT1 | NT_CNT3)) { /* Ultralight and Ultralight C: from the next selection */
            if (page == 2)
                t->lock = to[2] | (uint32_t)to[3] << 8;
            else if (page == t->info->dyn)
                t->dyn = le24(to);
        }
    }
    return said;
}

static card_nt_said_t count_up(card_nt_side_t *t, uint32_t i, const uint8_t by[3])
{
    uint32_t v = counter(t, i), sum = v + le24(by);

    if (sum > 0xFFFFFFu)
        return refuse(t, NAK_COUNTER);
    if (sum == v)
        return CARD_NT_SAME;
    return store(t, CARD_NT_PAGES + i, (const uint8_t[]){(uint8_t)sum, (uint8_t)(sum >> 8), (uint8_t)(sum >> 16), 0});
}

/* nothing moves past it in the compiled code */
static inline void fence(void)
{
#if defined(__GNUC__)
    __asm__ volatile("" ::: "memory");
#endif
}

bool card_nt_settle(card_nt_side_t *t)
{
    if (t->settled == t->puts)
        return false;
    fence();
    const card_nt_put_t *p = &t->put[t->settled % CARD_NT_PUTS];
    if (p->item >= CARD_NT_PAGES)
        t->c->nt.counter[p->item - CARD_NT_PAGES] = le24(p->data);
    else
        card_put(t->c, 4u * p->item, p->data, 4);
    fence();
    t->settled++; /* until here the interrupt sees it in put[] */
    return true;
}

/* ---- the commands ---- */

card_nt_said_t card_nt_frame(card_nt_side_t *t, const uint8_t *rx, uint32_t n)
{
    const card_nt_t *nt = &t->c->nt;
    uint32_t compat = t->compat;

    t->compat = 0;
    if (t->selected && t->stale) /* here there is time for it, not at the selection */
        take(t);
    t->selected = false;
    if (compat ? n != CARD_NT_FRAME : n < 3 || n > COMMAND)
        return CARD_NT_SILENT;
    if (!iso_crc_ok(rx, n))
        return refuse(t, NAK_CRC);
    if (compat)
        return write_page(t, compat, rx);
    n -= 2;
    switch (rx[0]) {
    case HLTA:
        return n == 2 && !rx[1] ? CARD_NT_HALT : CARD_NT_SILENT;
    case READ:
        if (n != 2 || !readable(t, rx[1]))
            break;
        return pages(t, rx[1], 4);
    case FAST_READ:
        if (n != 3 || rx[1] > rx[2] || !all_readable(t, rx[1], rx[2]))
            break;
        return pages(t, rx[1], rx[2] - rx[1] + 1u);
    case GET_VERSION:
        if (n != 1 || !(nt->has & NT_HAS_VERSION))
            break;
        answer(t, nt->version, sizeof nt->version);
        return CARD_NT_SHORT;
    case READ_SIG:
        if (n != 2 || rx[1] || !(nt->has & NT_HAS_SIGNATURE))
            break;
        answer(t, nt->signature, sizeof nt->signature);
        return CARD_NT_SHORT;
    case READ_CNT: {
        if (n != 2 || rx[1] > 2 || !(t->counters >> rx[1] & 1) || (t->counters_pwd && !t->authed))
            break;
        uint32_t v = counter(t, rx[1]);
        t->few[0] = (uint8_t)v;
        t->few[1] = (uint8_t)(v >> 8);
        t->few[2] = (uint8_t)(v >> 16);
        answer(t, t->few, 3);
        return CARD_NT_SHORT;
    }
    case PWD_AUTH:
        if (n != 5 || !password_right(t, rx + 1))
            break;
        t->authed = true;
        answer(t, t->pack, 2);
        return CARD_NT_SHORT;
    case WRITE:
        if (n != 6 || !writable(t, rx[1]))
            break;
        return write_page(t, rx[1], rx + 2);
    case COMPAT_WRITE:
        if (n != 2 || !writable(t, rx[1]))
            break;
        t->compat = rx[1];
        return CARD_NT_ACK;
    case INCR_CNT: /* the fourth byte does not count */
        if (n != 6 || rx[1] > 2 || !(t->info->flags & NT_CNT3))
            break;
        return count_up(t, rx[1], rx + 2);
    case ULC_AUTH:
    case SECTOR_SELECT:
        break;
    default:
        return CARD_NT_SILENT;
    }
    return refuse(t, NAK_ARGUMENT);
}

static uint8_t page_byte(card_nt_side_t *t)
{
    if (!t->off) {
        memset(t->few, 0, 4);
        if (bit(t->open, t->page) && !hidden(t, t->page))
            look(t, t->page, t->few);
    }
    uint8_t b = t->few[t->off];
    if (++t->off == 4) {
        t->off = 0;
        t->page = readable(t, t->page + 1u) ? (uint8_t)(t->page + 1u) : 0; /* the roll-over */
    }
    return b;
}

uint32_t card_nt_next(card_nt_side_t *t, uint8_t *to, uint32_t most)
{
    uint32_t n = 0;

    for (; n < most && t->left; n++, t->left--) {
        if (t->left == 2) {
            to[n] = (uint8_t)t->crc;
        } else if (t->left == 1) {
            to[n] = (uint8_t)(t->crc >> 8);
        } else {
            to[n] = t->from ? *t->from++ : page_byte(t);
            t->crc = iso_crc_a_on(t->crc, to + n, 1);
        }
    }
    return n;
}
