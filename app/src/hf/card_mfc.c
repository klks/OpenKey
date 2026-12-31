/* SPDX-License-Identifier: MIT */
/* The card's half of iso_soft_login() and iso_soft_read(). */
#include "card_mfc.h"

#include <string.h>

#include "iso14443a.h"
#include "mfc.h"

enum { CLOSED, OPEN /* selected, nothing encrypted yet */, ASKED /* a number went out */, SESSION,
       WRITING /* the data are to come */, COUNTING /* the operand */ };

#define LOGIN_A 0x60u
#define LOGIN_B 0x61u
#define READ    0x30u
#define WRITE   0xA0u
#define TRANSFER  0xB0u
#define DECREMENT 0xC0u
#define INCREMENT 0xC1u
#define RESTORE   0xC2u
#define HLTA    0x50u
#define ACK     0xAu
/* MF1S50yyX/V1 data sheet, table 10 */
#define NAK_CRC   0x1u
#define NAK_EMPTY 0x4u /* the transfer buffer is not loaded */
#define COMMAND 4u  /* bytes, with CRC_A */
#define DATA    18u /* the same */
#define OPERAND 6u  /* the same */
/* the parts of a trailer */
#define KEY_A   0x003Fu
#define BITS    0x03C0u /* and the byte behind them */
#define KEY_B   0xFC00u
#define ALL     0xFFFFu
/* a number on the card's 16-bit register, and steps from one login's to the next */
#define NUMBER_FIRST 0x01200145u
#define NUMBER_STEP  211u
#define NUMBER_ALL   65535u /* there are so many */

static uint8_t be(uint32_t v, uint32_t k)
{
    return (uint8_t)(v >> (24 - 8 * k));
}

static uint32_t le32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* it opens the sector and may read there */
static bool key_known(const card_t *c, uint32_t sector, uint32_t slot)
{
    return (c->found[sector] >> slot & 1) && !(slot && c->readable_b[sector]);
}

bool card_mfc_any(const card_t *c)
{
    if (c->kind != CARD_CLASSIC || c->type >= MFC_TYPES || c->id.uid_len < 4 || c->id.uid_len > ISO_UID_MAX)
        return false;
    for (uint32_t s = 0; s < mfc_types[c->type].sectors; s++) {
        if (key_known(c, s, 0) || key_known(c, s, 1))
            return true;
    }
    return false;
}

bool card_mfc_begin(card_mfc_side_t *t, card_t *c, uint32_t seed)
{
    memset(t, 0, sizeof *t);
    if (!card_mfc_any(c))
        return false;
    t->c = c;
    t->last = mfc_types[c->type].last_block;
    memcpy(t->uid, c->id.uid + c->id.uid_len - 4, 4);
    t->next = prng_next(NUMBER_FIRST, seed % NUMBER_ALL);
    return true;
}

void card_mfc_selected(card_mfc_side_t *t)
{
    t->state = OPEN;
    t->loaded = false;
}

static void make(card_mfc_side_t *t)
{
    t->ks[t->made++] = crypto1_byte(&t->cipher, 0, false);
}

/* so many bits of key stream are there */
static void need(card_mfc_side_t *t, uint32_t bits)
{
    while (8u * t->made < t->off + bits)
        make(t);
}

/* byte k of the key stream still to be used */
static uint8_t key_byte(const card_mfc_side_t *t, uint32_t k)
{
    return t->off ? (uint8_t)(t->ks[k] >> 4 | t->ks[k + 1] << 4) : t->ks[k];
}

/* the bit behind it, for a parity bit */
static uint32_t bit_after(const card_mfc_side_t *t, uint32_t k)
{
    return k + 1 < t->made ? t->ks[k + 1] >> t->off & 1u : crypto1_peek(&t->cipher);
}

/* so many bits have been used, a multiple of 4 */
static void used(card_mfc_side_t *t, uint32_t bits)
{
    uint32_t to = t->off + bits, n = to / 8;

    t->made = (uint8_t)(t->made - n);
    t->off = to % 8;
    for (uint32_t k = 0; k < t->made; k++)
        t->ks[k] = t->ks[k + n];
}

/* n bytes of the reader in plain */
static void open_up(card_mfc_side_t *t, const uint8_t *rx, uint8_t *plain, uint32_t n)
{
    need(t, 8 * n);
    for (uint32_t k = 0; k < n; k++)
        plain[k] = rx[k] ^ key_byte(t, k);
    used(t, 8 * n);
}

/* uid ^ nt goes into the cipher */
static uint8_t feed(card_mfc_side_t *t)
{
    uint32_t k = t->fed++;

    return crypto1_byte(&t->cipher, (uint8_t)(t->uid[k] ^ be(t->nt, k)), false);
}

void card_mfc_ahead(card_mfc_side_t *t)
{
    if (t->state == ASKED && t->fed < 4)
        feed(t);
    else if (t->state >= SESSION && t->made < CARD_MFC_AHEAD)
        make(t);
}

/* bytes and their parity bits, 9 bits each */
typedef struct {
    card_mfc_answer_t *a;
    uint32_t bits, n;
} pack_t;

static void pack(pack_t *p, uint32_t byte, uint32_t parity)
{
    p->bits |= (byte | (parity & 1u) << 8) << p->n;
    for (p->n += 9; p->n >= 8; p->n -= 8, p->bits >>= 8)
        p->a->data[p->a->len++] = (uint8_t)p->bits;
}

static void pack_end(pack_t *p)
{
    p->a->raw = true;
    p->a->bits = (uint8_t)p->n;
    if (p->n)
        p->a->data[p->a->len++] = (uint8_t)p->bits;
}

/* n plain bytes, encrypted */
static void seal(card_mfc_side_t *t, const uint8_t *plain, uint32_t n, card_mfc_answer_t *a)
{
    pack_t p = {a, 0, 0};

    need(t, 8 * n);
    for (uint32_t k = 0; k < n; k++)
        pack(&p, plain[k] ^ key_byte(t, k), odd_parity8(plain[k]) ^ bit_after(t, k));
    pack_end(&p);
    used(t, 8 * n);
}

static card_mfc_said_t over(card_mfc_side_t *t, card_mfc_said_t how)
{
    t->state = CLOSED;
    t->loaded = false;
    return how;
}

/* encrypted */
static void four_bits(card_mfc_side_t *t, uint32_t v, card_mfc_answer_t *a)
{
    need(t, 4);
    a->data[0] = (uint8_t)((v ^ t->ks[0] >> t->off) & 0xFu);
    a->len = 1;
    a->bits = 4;
    used(t, 4);
}

/* why: NAK_CRC or 0 */
static card_mfc_said_t refuse(card_mfc_side_t *t, uint32_t why, card_mfc_answer_t *a)
{
    four_bits(t, why | (t->loaded ? 0 : NAK_EMPTY), a);
    return over(t, CARD_MFC_NAK);
}

/* the sector of a block, its group of access bits and its trailer; block is not above last */
static uint32_t place(uint32_t block, uint32_t *group, uint32_t *trailer)
{
    bool large = block >= 128;
    uint32_t sector = large ? 32 + (block - 128) / 16 : block / 4;

    *group = large ? block % 16 / 5 : block % 4;
    *trailer = large ? block | 15u : block | 3u;
    return sector;
}

/* the newest one that waits */
static card_mfc_put_t *waiting(card_mfc_side_t *t, uint32_t block)
{
    for (uint8_t i = t->puts; i != t->settled;) {
        card_mfc_put_t *p = &t->put[--i % CARD_MFC_PUTS];
        if (p->block == block)
            return p;
    }
    return NULL;
}

/* a block as it is now; its known bytes */
static uint32_t look(card_mfc_side_t *t, uint32_t block, uint8_t out[16])
{
    const card_mfc_put_t *p = waiting(t, block);

    memcpy(out, p ? p->data : t->c->data + 16 * block, 16);
    return p ? p->known : t->c->known[2 * block] | (uint32_t)t->c->known[2 * block + 1] << 8;
}

/* false: not known. A readable key B logs in too: MF1S50yyX/V1 data sheet, 8.7.3 */
static bool key_of(card_mfc_side_t *t, uint32_t slot, uint32_t trailer, uint8_t key[6])
{
    uint8_t b[16];
    uint32_t mask = slot ? KEY_B : KEY_A, sector = t->sector;

    if (waiting(t, trailer) || (slot && t->c->readable_b[sector])) {
        if ((look(t, trailer, b) & mask) == mask) {
            memcpy(key, b + (slot ? 10 : 0), 6);
            return true;
        }
        if (waiting(t, trailer))
            return false;
    }
    if (!(t->c->found[sector] >> slot & 1))
        return false;
    memcpy(key, t->c->key[sector][slot], 6);
    return true;
}

/* a login: the number goes out in clear, or by the new cipher inside a session */
static card_mfc_said_t login(card_mfc_side_t *t, uint32_t slot, uint32_t block, bool inside, card_mfc_answer_t *a)
{
    uint8_t key[6] = {0}, b[16];
    uint32_t group, trailer;

    t->sector = (uint8_t)place(block, &group, &trailer);
    t->slot = (uint8_t)slot;
    t->key = key_of(t, slot, trailer, key);
    /* a key B that is data does nothing more */
    t->barred = (look(t, trailer, b) & BITS) != BITS || !mfc_access(b + 6, t->cond) || (slot && t->cond[3] <= 2);
    t->nt = t->next;
    t->next = prng_next(t->nt, NUMBER_STEP);
    crypto1_init(&t->cipher, key);
    t->fed = t->made = t->off = 0;
    t->loaded = false; /* the data sheet does not say whether it outlives a login */
    t->state = ASKED;
    if (inside) {
        pack_t p = {a, 0, 0};
        for (uint32_t k = 0; k < 4; k++) {
            uint8_t n = be(t->nt, k), ks = feed(t);
            pack(&p, (uint32_t)(n ^ ks), odd_parity8(n) ^ crypto1_peek(&t->cipher));
        }
        pack_end(&p);
    } else {
        for (uint32_t k = 0; k < 4; k++)
            a->data[k] = be(t->nt, k);
        a->len = 4;
    }
    return CARD_MFC_NUMBER;
}

/* {nr}{ar} */
static card_mfc_said_t answered(card_mfc_side_t *t, const uint8_t rx[8], card_mfc_answer_t *a)
{
    uint32_t want = prng_next(t->nt, 64), at = prng_next(want, 32);
    uint8_t plain[4], wrong = !t->key;

    while (t->fed < 4)
        feed(t);
    for (uint32_t k = 0; k < 4; k++)
        crypto1_byte(&t->cipher, rx[k], true);
    for (uint32_t k = 0; k < 4; k++)
        wrong |= (uint8_t)(rx[4 + k] ^ crypto1_byte(&t->cipher, 0, false) ^ be(want, k));
    if (wrong)
        return over(t, CARD_MFC_WRONG);
    for (uint32_t k = 0; k < 4; k++)
        plain[k] = be(at, k);
    t->state = SESSION;
    seal(t, plain, 4, a);
    return CARD_MFC_LOGIN;
}

/* may this login read the block, and is it known? out: as a card shows it */
static bool block_of(card_mfc_side_t *t, uint32_t block, uint8_t out[16])
{
    uint32_t group, trailer;

    if (block > t->last || place(block, &group, &trailer) != t->sector || t->barred)
        return false;
    uint32_t how = t->cond[group], known = look(t, block, out);
    if (group < 3) /* 011 and 101: with key B only, 111: never */
        return (how == 7 ? false : how == 3 || how == 5 ? t->slot == 1 : true) && known == ALL;
    memset(out, 0, 6);
    if (how > 2 || (known & KEY_B) != KEY_B) /* 000, 010, 001: key B is shown */
        memset(out + 10, 0, 6);
    return true;
}

/* the bytes of a block that this login may change; the tables of the data sheet, 8.7.2 and 8.7.3 */
static uint32_t writable(const card_mfc_side_t *t, uint32_t block)
{
    static const uint16_t trailers[8][2] = {{KEY_A | KEY_B, 0}, {ALL, 0}, {0, 0}, {0, ALL}, {0, KEY_A | KEY_B}, {0, BITS}, {0, 0}, {0, 0}};
    uint32_t group, trailer;

    if (!block || block > t->last || place(block, &group, &trailer) != t->sector || t->barred)
        return 0;
    uint32_t how = t->cond[group];
    if (group == 3)
        return trailers[how][t->slot];
    return how == 0 || (t->slot && (how == 3 || how == 4 || how == 6)) ? ALL : 0;
}

/* may this login count with the block? The table of the data sheet, 8.7.3; up: INCREMENT */
static bool countable(const card_mfc_side_t *t, uint32_t block, bool up)
{
    uint32_t group, trailer;

    if (!block || block > t->last || place(block, &group, &trailer) != t->sector || t->barred || group == 3)
        return false;
    uint32_t how = t->cond[group];
    return how == 0 || (how == 6 && (!up || t->slot)) || (how == 1 && !up);
}

/* a value block: value, inverted, value; address, inverted, address, inverted */
static bool value_block(const uint8_t b[16])
{
    for (uint32_t k = 0; k < 4; k++) {
        if (b[k] != b[8 + k] || (b[k] ^ b[4 + k]) != 0xFF)
            return false;
    }
    return b[12] == b[14] && b[13] == b[15] && (b[12] ^ b[13]) == 0xFF;
}

/* the 16 bytes go into the queue, those of mask; false: no room, the main loop is too slow */
static bool store(card_mfc_side_t *t, uint32_t block, uint32_t mask, const uint8_t p[16], bool *same)
{
    uint8_t now[16];
    uint32_t group, trailer, known = look(t, block, now), sector = place(block, &group, &trailer);
    card_mfc_put_t *w = waiting(t, block);

    if (group == 3 && !w) { /* keys that are not in its bytes */
        for (uint32_t slot = 0; slot < 2; slot++) {
            uint32_t part = slot ? KEY_B : KEY_A;
            if ((known & part) != part && (t->c->found[sector] >> slot & 1)) {
                memcpy(now + (slot ? 10 : 0), t->c->key[sector][slot], 6);
                known |= part;
            }
        }
    }
    *same = (known & mask) == mask;
    for (uint32_t k = 0; k < 16; k++) {
        if (mask >> k & 1) {
            *same = *same && now[k] == p[k];
            now[k] = p[k];
        }
    }
    if (*same)
        return true;
    if (w == &t->put[t->settled % CARD_MFC_PUTS])
        w = NULL; /* maybe on its way into the card */
    bool one_more = !w;
    if (one_more) {
        if ((uint8_t)(t->puts - t->settled) >= CARD_MFC_PUTS)
            return false;
        w = &t->put[t->puts % CARD_MFC_PUTS];
    }
    w->block = (uint8_t)block;
    w->known = (uint16_t)(known | mask);
    memcpy(w->data, now, 16);
    if (one_more)
        t->puts++;
    if (!(t->touched[block / 8] >> block % 8 & 1)) {
        t->touched[block / 8] |= (uint8_t)(1u << block % 8);
        t->changed++;
    }
    return true;
}

static card_mfc_said_t stored(card_mfc_side_t *t, uint32_t mask, const uint8_t p[16], card_mfc_answer_t *a)
{
    bool same;

    if (!store(t, t->target, mask, p, &same))
        return refuse(t, 0, a);
    four_bits(t, ACK, a);
    t->state = SESSION;
    return same ? CARD_MFC_SAME : CARD_MFC_WRITE;
}

/* the transfer buffer into a block */
static card_mfc_said_t transfer(card_mfc_side_t *t, uint32_t block, card_mfc_answer_t *a)
{
    uint8_t p[16];

    if (!t->loaded || !countable(t, block, false))
        return refuse(t, 0, a);
    for (uint32_t k = 0; k < 4; k++) {
        p[k] = p[8 + k] = (uint8_t)((uint32_t)t->value >> 8 * k);
        p[4 + k] = (uint8_t)~p[k];
        p[12 + k] = k & 1 ? (uint8_t)~t->adr : t->adr;
    }
    t->target = (uint8_t)block;
    return stored(t, ALL, p, a);
}

static card_mfc_said_t command(card_mfc_side_t *t, const uint8_t *rx, card_mfc_answer_t *a)
{
    uint8_t p[COMMAND], block[18];

    open_up(t, rx, p, COMMAND);
    if (!iso_crc_ok(p, COMMAND))
        return over(t, CARD_MFC_SILENT);
    switch (p[0]) {
    case LOGIN_A:
    case LOGIN_B:
        return p[1] <= t->last ? login(t, p[0] & 1u, p[1], true, a) : over(t, CARD_MFC_SILENT);
    case READ: {
        if (!block_of(t, p[1], block))
            return refuse(t, 0, a);
        uint16_t crc = iso_crc_a(block, 16);
        block[16] = (uint8_t)crc;
        block[17] = (uint8_t)(crc >> 8);
        seal(t, block, 18, a);
        return CARD_MFC_READ;
    }
    case WRITE:
        t->target = p[1];
        t->mask = (uint16_t)writable(t, p[1]);
        if (!t->mask)
            return refuse(t, 0, a);
        four_bits(t, ACK, a);
        t->state = WRITING;
        return CARD_MFC_ACK;
    case HLTA:
        return over(t, p[1] ? CARD_MFC_SILENT : CARD_MFC_HALT);
    case TRANSFER:
        return transfer(t, p[1], a);
    case INCREMENT:
    case DECREMENT:
    case RESTORE:
        if (!countable(t, p[1], p[0] == INCREMENT) || look(t, p[1], block) != ALL || !value_block(block))
            return refuse(t, 0, a);
        t->target = p[1];
        t->op = p[0];
        four_bits(t, ACK, a);
        t->state = COUNTING;
        return CARD_MFC_ACK;
    default:
        return over(t, CARD_MFC_SILENT);
    }
}

/* the data of a WRITE */
static card_mfc_said_t written(card_mfc_side_t *t, const uint8_t *rx, card_mfc_answer_t *a)
{
    uint8_t p[DATA];

    open_up(t, rx, p, DATA);
    return iso_crc_ok(p, DATA) ? stored(t, t->mask, p, a) : refuse(t, NAK_CRC, a);
}

/* the operand of a value command; a right one gets no answer, and the key stream stays in the middle of a byte */
static card_mfc_said_t counted(card_mfc_side_t *t, const uint8_t *rx, card_mfc_answer_t *a)
{
    uint8_t p[OPERAND], b[16];

    open_up(t, rx, p, OPERAND);
    if (!iso_crc_ok(p, OPERAND))
        return refuse(t, NAK_CRC, a);
    look(t, t->target, b);
    int64_t v = (int32_t)le32(b), by = (int32_t)le32(p);
    if (t->op != RESTORE)
        v += t->op == INCREMENT ? by : -by;
    if (v > INT32_MAX || v < INT32_MIN)
        return refuse(t, 0, a);
    t->value = (int32_t)v;
    t->adr = b[12];
    t->loaded = true;
    t->state = SESSION;
    return CARD_MFC_VALUE;
}

/* nothing moves past it in the compiled code */
static inline void fence(void)
{
#ifdef __GNUC__
    __asm volatile("" ::: "memory");
#endif
}

bool card_mfc_settle(card_mfc_side_t *t)
{
    if (t->settled == t->puts)
        return false;
    fence();
    const card_mfc_put_t *p = &t->put[t->settled % CARD_MFC_PUTS];
    uint32_t group, trailer, sector = place(p->block, &group, &trailer);
    for (uint32_t k = 0; k < 16; k++) {
        if (p->known >> k & 1)
            card_put(t->c, 16u * p->block + k, &p->data[k], 1);
    }
    if (group == 3)
        mfc_keys_from_trailer(t->c, sector);
    fence();
    t->settled++; /* until here the interrupt sees the block in put[] */
    return true;
}

card_mfc_said_t card_mfc_frame(card_mfc_side_t *t, const uint8_t *rx, uint32_t n, card_mfc_answer_t *a)
{
    a->len = a->bits = 0;
    a->raw = false;
    if (t->state == SESSION && n == COMMAND)
        return command(t, rx, a);
    if (t->state == WRITING)
        return n == DATA ? written(t, rx, a) : over(t, CARD_MFC_SILENT);
    if (t->state == COUNTING)
        return n == OPERAND ? counted(t, rx, a) : over(t, CARD_MFC_SILENT);
    if (t->state == ASKED)
        return n == 8 ? answered(t, rx, a) : over(t, CARD_MFC_SILENT);
    if (t->state == OPEN && n == COMMAND && iso_crc_ok(rx, n)) {
        if ((rx[0] == LOGIN_A || rx[0] == LOGIN_B) && rx[1] <= t->last)
            return login(t, rx[0] & 1u, rx[1], false, a);
        if (rx[0] == HLTA && !rx[1])
            return over(t, CARD_MFC_HALT);
    }
    return over(t, CARD_MFC_SILENT);
}
