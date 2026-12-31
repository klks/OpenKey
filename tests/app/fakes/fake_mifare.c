/* SPDX-License-Identifier: MIT */
/* The Mifare cards of fake_rf.c: ISO 14443-3 and the Mifare commands. */
#include "fake_rf_int.h"

/* ---- the card ---- */

static uint32_t first_block(uint32_t s) { return s < 32 ? s * 4 : 128 + (s - 32) * 16; }
static uint32_t block_count(uint32_t s) { return s < 32 ? 4 : 16; }
static uint32_t sector_of(uint32_t b) { return b < 128 ? b / 4 : 32 + (b - 128) / 16; }
static uint32_t card_blocks(void) { return fake_card.sectors ? first_block(fake_card.sectors - 1) + block_count(fake_card.sectors - 1) : 0; }

uint8_t *fake_trailer(uint32_t s)
{
    return fake_card.data + 16 * (first_block(s) + block_count(s) - 1);
}

void fake_sector(uint32_t s, const uint8_t key_a[6], const uint8_t access[3], const uint8_t key_b[6])
{
    uint8_t *t = fake_trailer(s);

    if (key_a)
        memcpy(t, key_a, 6);
    if (access)
        memcpy(t + 6, access, 3);
    if (key_b)
        memcpy(t + 10, key_b, 6);
}

void fake_classic(uint32_t sectors, uint32_t side, uint32_t uid_len)
{
    static const uint8_t uid[10] = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6, 0x17, 0x28, 0x39};
    static const uint8_t factory[16] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x07,
                                        0x80, 0x69, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

    fake_card.present = true;
    fake_card.side = side;
    fake_card.uid_len = (uint8_t)uid_len;
    memcpy(fake_card.uid, uid, uid_len);
    fake_card.atqa[0] = uid_len == 4 ? 0x04 : 0x44;
    fake_card.sak = sectors == 40 ? 0x18 : 0x08;
    fake_card.sectors = sectors;
    for (uint32_t i = 0; i < sizeof fake_card.data; i++)
        fake_card.data[i] = (uint8_t)(i * 7 + i / 16 + 1);
    for (uint32_t s = 0; s < sectors; s++)
        memcpy(fake_trailer(s), factory, 16);
}

/* C1 C2 C3 of a group, or -1 if the bytes contradict themselves */
static int condition(uint32_t s, uint32_t group)
{
    const uint8_t *a = fake_trailer(s) + 6;
    int c1 = a[1] >> 4, c2 = a[2] & 15, c3 = a[2] >> 4;

    if ((a[0] & 15) != (~c1 & 15) || (a[0] >> 4) != (~c2 & 15) || (a[1] & 15) != (~c3 & 15))
        return -1;
    return ((c1 >> group) & 1) * 4 + ((c2 >> group) & 1) * 2 + ((c3 >> group) & 1);
}

static bool may_read(uint32_t block)
{
    uint32_t s = sector_of(block), at = block - first_block(s), n = block_count(s);
    int t = condition(s, 3);

    if (t < 0)
        return false;
    bool b_data = t == 0 || t == 1 || t == 2;
    if (card_state.slot && b_data)
        return false; /* a readable key B cannot be used */
    if (at == n - 1)
        return true;
    int c = condition(s, n == 4 ? at : at / 5);
    if (c == 7)
        return false;
    return !(c == 3 || c == 5) || card_state.slot;
}

/* as the card gives a block: key A never, key B only where it is data; to the maker neither */
static void read_block(uint32_t block, uint8_t d[16])
{
    uint32_t s = sector_of(block);

    memcpy(d, fake_card.data + 16 * block, 16);
    if (block == first_block(s) + block_count(s) - 1) {
        int t = condition(s, 3);
        memset(d, 0, 6);
        if (card_state.maker || !(t == 0 || t == 1 || t == 2))
            memset(d + 10, 0, 6);
    }
}

void fake_add(uint32_t n, uint32_t side, const uint8_t *uid, uint32_t uid_len)
{
    fake_other_t *o = &fake_others[n];

    memset(o, 0, sizeof *o);
    o->present = true;
    o->side = side;
    o->uid_len = (uint8_t)uid_len;
    memcpy(o->uid, uid, uid_len);
    o->atqa[0] = uid_len == 4 ? 0x04 : 0x44;
    o->sak = 0x08;
    memset(&iso[1 + n], 0, sizeof iso[0]);
}

/* one card's answer */
typedef struct {
    uint8_t bits[FAKE_ANSWER * 8];
    uint32_t n;
} answer_t;

static void say_bytes(answer_t *a, const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n * 8; i++)
        a->bits[a->n++] = p[i / 8] >> (i % 8) & 1;
}

static void say_nak(answer_t *a)
{
    for (uint32_t i = 0; i < 4; i++)
        a->bits[a->n++] = i == 2;
}

static void drop(iso_state_t *st)
{
    st->state = st->was_halted ? HALTED : IDLE;
}

/* MF1S50: may the sector's key now in use write this block; a trailer: what differs */
static bool may_write(uint32_t block, const uint8_t *d)
{
    uint32_t s = sector_of(block), at = block - first_block(s), n = block_count(s);
    int t = condition(s, 3);
    bool b = card_state.slot;

    if (t < 0 || (b && (t == 0 || t == 1 || t == 2)))
        return false;
    if (at == n - 1) {
        const uint8_t *now = fake_trailer(s);
        bool key_a = t == 0 || t == 1 ? !b : t == 3 || t == 4 ? b : false;
        bool acc = t == 1 ? !b : t == 3 || t == 5 ? b : false;
        bool key_b = key_a;
        /* key A is unknown to the model's reader, so any trailer write is taken to change it */
        return (memcmp(now, d, 6) == 0 || key_a) && (memcmp(now + 6, d + 6, 4) == 0 || acc) &&
               (memcmp(now + 10, d + 10, 6) == 0 || key_b);
    }
    int c = condition(s, n == 4 ? at : at / 5);
    return c == 0 || ((c == 4 || c == 6 || c == 3) && b);
}

static void say_ack(answer_t *a, bool ok)
{
    for (uint32_t i = 0; i < 4; i++)
        a->bits[a->n++] = ok ? (0x0A >> i) & 1 : i == 2;
}

/* ---- USCUID kinds ---- */

static bool wakes_by(uint8_t which) /* 0: 40 and 43, 85: 20 and 23 */
{
    return fake_card.magic && fake_card.config[0] == 0x7A && fake_card.config[2] == which;
}

static bool on80(void) { return fake_card.magic && fake_card.config[11] == 0x5A; }

static bool m17b(void)
{
    return fake_card.magic && fake_card.config[3] == 1 && fake_card.config[4] == 2 && fake_card.config[5] == 1;
}

/* shadow mode: what ordinary writes changed lasts until the field goes off */
static uint8_t kept[4096], kept_uid[10];
static bool shadowed;

/* the field of reader r goes off: not between A0 and its data, nor inside a magic sequence */
void card_cut(uint32_t r)
{
    if (!fake_card.present || fake_card.side != r)
        return;
    if (card_state.target >= 0)
        violation("the field off between A0 and its data");
    else if (iso[0].state == WOKE || iso[0].state == WOKE20)
        violation("the field off inside a magic sequence");
    card_state.target = -1;
}

/* nor another frame there; a 30 after 40 alone is a Gen1b taken for one, its 43 lost */
static void in_sequence(const uint8_t *f, uint32_t n, uint8_t tx_bits)
{
    if (card_state.target >= 0 && n != 16)
        violation("a frame between A0 and its data");
    else if ((iso[0].state == WOKE && !(n == 1 && f[0] == 0x43 && !tx_bits) && f[0] != 0x30) ||
             (iso[0].state == WOKE20 && !(n == 1 && f[0] == 0x23 && !tx_bits)))
        violation("a frame inside a magic sequence");
}

void card_field_off(void)
{
    const uint8_t *d = fake_card.data;

    if (fake_card.sak_at_power && (d[5] || d[6])) { /* 4-byte UID: SAK, then ATQA */
        fake_card.sak = d[5];
        memcpy(fake_card.atqa, d + 6, 2);
    }
    if (shadowed) {
        memcpy(fake_card.data, kept, sizeof kept);
        memcpy(fake_card.uid, kept_uid, sizeof kept_uid);
        shadowed = false;
    }
}

static void write_hidden(const uint8_t *f, answer_t *a)
{
    bool ok = f[0] == 0x88 && f[4] == (uint8_t)(0x88 ^ f[1] ^ f[2] ^ f[3]) && f[5] == 0x04 &&
              f[10] == (uint8_t)(f[6] ^ f[7] ^ f[8] ^ f[9]) && !f[12] && !f[13] && !f[14] && !f[15];

    if (!ok)
        violation("a hidden block 0 that does not fit");
    if (ok) {
        memcpy(fake_card.hidden, f, 16);
        memcpy(fake_card.uid, f + 1, 3);
        memcpy(fake_card.uid + 3, f + 6, 4);
        fake_card.uid_len = 7;
        fake_card.sak = f[11];
        card_state.program_us = 5000;
    }
    say_ack(a, ok);
}

/* the 16 bytes after A0 */
static void write_data(const uint8_t *f, iso_state_t *st, answer_t *a)
{
    uint32_t block = (uint32_t)card_state.target;
    uint32_t s = sector_of(block), trailer = first_block(s) + block_count(s) - 1;
    bool open = st->state == OPEN, ok = true;
    bool by80 = st->state == AUTH && card_state.by80;

    if (block == HIDDEN_TARGET) {
        card_state.target = -1;
        write_hidden(f, a);
        return;
    }
    card_state.target = -1;
    if (block == trailer) {
        int c1 = f[7] >> 4, c2 = f[8] & 15, c3 = f[8] >> 4;
        if ((f[6] & 15) != (~c1 & 15) || (f[6] >> 4) != (~c2 & 15) || (f[7] & 15) != (~c3 & 15))
            violation("access bits that contradict themselves");
    }
    if (!block) {
        if (++fake_block0_writes > 1 && !open && !on80())
            violation("block 0 written twice");
        if (!open && !by80 && fake_card.block0 == FAKE_NEVER)
            ok = false;
    }
    if (ok && !open && !by80 && !may_write(block, f))
        ok = false;
    if (ok && by80 && fake_card.no80write)
        ok = false;
    if (ok) {
        if (!open && !by80 && fake_card.magic && fake_card.config[10] == 0x5A && !shadowed) {
            memcpy(kept, fake_card.data, sizeof kept);
            memcpy(kept_uid, fake_card.uid, sizeof kept_uid);
            shadowed = true;
        }
        if (block != fake_forgets)
            memcpy(fake_card.data + 16 * block, f, 16);
        if (!block) {
            /* the UID of an M1-7B and of these settings is not that of block 0 */
            if (!m17b() && !(fake_card.magic && (fake_card.config[9] == 0x69 || fake_card.config[9] == 0x87)))
                memcpy(fake_card.uid, f, fake_card.uid_len);
            if (fake_card.block0 == FAKE_ONCE && !open)
                fake_card.block0 = FAKE_NEVER;
        }
        card_state.program_us = 5000;
    }
    say_ack(a, ok);
    if (!ok)
        st->state = IDLE;
}

/* ISO 14443-3 up to the selection, then the Mifare commands of card 0 */
/* ---- logins with Crypto1 on the unit's side: attacks.md sections 2, 3 and 6 ---- */

#define STATIC_NT 0x01200145u

static uint32_t card_nt(bool inside)
{
    uint64_t since = chip[fake_card.side].field_since;

    switch (fake_card.nonces) {
    case FAKE_NT_STATIC:
        card_state.inside = inside ? card_state.inside + 1 : 0;
        return prng_next(STATIC_NT, 160u * card_state.inside);
    case FAKE_NT_WEAK: /* the register runs at 13.56 MHz / 128 from the field on */
        return prng_next(STATIC_NT, (uint32_t)((now_us() - since) * 106u / 1000u % 65535u) +
                                        (fake_card.jitter == 255 ? rnd() % 65535u
                                         : fake_card.jitter ? rnd() % (fake_card.jitter + 1u) : 0));
    case FAKE_NT_HARD: {
        uint32_t x;
        do
            x = rnd() << 16 ^ rnd();
        while (prng_valid(x));
        return x;
    }
    default:
        return inside ? prng_next(card_state.nt, 160) : 0x12345678u;
    }
}

static const uint8_t *card_key(uint32_t block, bool b)
{
    return fake_trailer(sector_of(block)) + (b ? 10 : 0);
}

/* a static encrypted card: the number of a login inside goes with the sector and its key */
static uint32_t fixed_nt(uint32_t block, bool b)
{
    const uint8_t *k = card_key(block, b);

    return prng_next(STATIC_NT, 700u + 97u * sector_of(block) + 13u * k[0] + 5u * k[5] + k[2]);
}

static uint32_t uid_word(void)
{
    const uint8_t *u = fake_card.uid + fake_card.uid_len - 4;
    return (uint32_t)u[0] << 24 | (uint32_t)u[1] << 16 | (uint32_t)u[2] << 8 | u[3];
}

/* the card's cipher after it sent nt in clear */
static void login_begin(uint32_t block, bool b, bool maker, uint32_t nt)
{
    card_state.sector = sector_of(block);
    card_state.slot = b;
    card_state.nt = nt;
    card_state.soft = false;
    card_state.maker = maker;
    crypto1_init(&card_state.cs, maker ? fake_card.maker_key : card_key(block, b));
    crypto1_word(&card_state.cs, uid_word() ^ nt, false);
}

static uint16_t fake_crc(const uint8_t *p, uint32_t n)
{
    uint32_t crc = 0x6363;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t b = (p[i] ^ crc) & 0xFF;
        b = (b ^ b << 4) & 0xFF;
        crc = crc >> 8 ^ b << 8 ^ b << 3 ^ b >> 4;
    }
    return (uint16_t)crc;
}

/* n bytes with parity, 9 bits each, into the chip's answer */
static uint32_t raw_answer(chip_t *c, const uint8_t *d, const uint8_t *p, uint32_t n)
{
    memset(c->answer, 0, sizeof c->answer);
    for (uint32_t i = 0; i < 9 * n; i++) {
        uint32_t bit = i % 9 == 8 ? p[i / 9] : d[i / 9] >> (i % 9) & 1u;
        c->answer[i / 8] |= (uint8_t)(bit << (i % 8));
    }
    c->done_bits = (uint8_t)(9 * n % 8);
    return (9 * n + 7) / 8;
}

uint32_t raw_frame(uint32_t r, const uint8_t *f, uint32_t n, uint8_t bits, chip_t *c)
{
    uint32_t total = n * 8 - (bits ? 8u - bits : 0u), m = total / 9;
    uint8_t d[18], p[18];
    iso_state_t *st = &iso[0];

    if (c->reg[0x12] & 0x80 || c->reg[0x13] & 0x80)
        violation("a CRC by the chip over parity bits");
    if (total % 9 || m > 8) {
        violation("a frame that is not whole bytes with parity");
        return 0;
    }
    for (uint32_t k = 0; k < m; k++) {
        d[k] = 0;
        for (uint32_t i = 0; i < 8; i++)
            d[k] |= (uint8_t)((f[(9 * k + i) / 8] >> ((9 * k + i) % 8) & 1u) << i);
        p[k] = f[(9 * k + 8) / 8] >> ((9 * k + 8) % 8) & 1u;
    }
    if (!fake_card.present || fake_card.side != r)
        return 0;
    if (st->state == LOGIN_HALF && m == 8) { /* {nr} {ar} */
        bool ok = true;
        uint32_t ar = 0;
        for (uint32_t k = 0; k < 8; k++) {
            uint8_t plain = (uint8_t)(d[k] ^ crypto1_byte(&card_state.cs, k < 4 ? d[k] : 0, k < 4));
            ok &= p[k] == (odd_parity8(plain) ^ crypto1_peek(&card_state.cs));
            if (k >= 4)
                ar = ar << 8 | plain;
        }
        if (!ok || ar != prng_next(card_state.nt, 64)) {
            st->state = IDLE;
            if (!ok || !fake_card.nack)
                return 0;
            memset(c->answer, 0, sizeof c->answer);
            for (uint32_t i = 0; i < 4; i++)
                c->answer[0] |= (uint8_t)((5u >> i & 1u) ^ crypto1_bit(&card_state.cs, 0, false)) << i;
            c->done_bits = 4;
            return 1;
        }
        st->state = AUTH;
        card_state.soft = true;
        uint32_t at = prng_next(card_state.nt, 96);
        for (uint32_t k = 0; k < 4; k++) {
            uint8_t plain = (uint8_t)(at >> (24 - 8 * k));
            d[k] = plain ^ crypto1_byte(&card_state.cs, 0, false);
            p[k] = (uint8_t)(odd_parity8(plain) ^ crypto1_peek(&card_state.cs));
        }
        return raw_answer(c, d, p, 4);
    }
    if (st->state == AUTH && card_state.soft && m == 4) { /* a login or a read inside */
        uint8_t plain[4];
        bool ok = true;
        for (uint32_t k = 0; k < 4; k++) {
            plain[k] = d[k] ^ crypto1_byte(&card_state.cs, 0, false);
            ok &= p[k] == (odd_parity8(plain[k]) ^ crypto1_peek(&card_state.cs));
        }
        uint16_t crc = fake_crc(plain, 2);
        ok &= plain[2] == (uint8_t)crc && plain[3] == crc >> 8;
        if (ok && plain[0] == 0x30) {
            uint8_t b[18];
            if (plain[1] >= card_blocks() || sector_of(plain[1]) != card_state.sector ||
                !(card_state.maker || may_read(plain[1]))) {
                st->state = IDLE;
                return 0;
            }
            read_block(plain[1], b);
            uint16_t sum = fake_crc(b, 16);
            b[16] = (uint8_t)sum;
            b[17] = (uint8_t)(sum >> 8);
            for (uint32_t k = 0; k < 18; k++) {
                d[k] = b[k] ^ crypto1_byte(&card_state.cs, 0, false);
                p[k] = (uint8_t)(odd_parity8(b[k]) ^ crypto1_peek(&card_state.cs));
            }
            return raw_answer(c, d, p, 18);
        }
        bool maker = fake_card.maker && (plain[0] == 0x64 || plain[0] == 0x65);
        if (plain[0] == 0x64 || plain[0] == 0x65)
            fake_maker_logins++;
        if (!ok || (!maker && plain[0] != 0x60 && plain[0] != 0x61)) {
            if (!ok || (plain[0] != 0x64 && plain[0] != 0x65))
                violation("an encrypted frame that is not a login or a read");
            st->state = IDLE;
            return 0;
        }
        if (plain[1] >= card_blocks()) {
            st->state = IDLE;
            return 0;
        }
        bool slot = plain[0] & 1;
        uint32_t nt = fake_card.static_enc ? fixed_nt(plain[1], slot) : card_nt(true), uid = uid_word();
        card_state.sector = sector_of(plain[1]);
        card_state.slot = slot;
        card_state.nt = nt;
        card_state.soft = false;
        card_state.maker = maker;
        crypto1_init(&card_state.cs, maker ? fake_card.maker_key : card_key(plain[1], slot));
        for (uint32_t k = 0; k < 4; k++) {
            uint8_t b = (uint8_t)(nt >> (24 - 8 * k));
            d[k] = b ^ crypto1_byte(&card_state.cs, (uint8_t)(uid >> (24 - 8 * k)) ^ b, false);
            p[k] = (uint8_t)(odd_parity8(b) ^ crypto1_peek(&card_state.cs));
        }
        st->state = LOGIN_HALF;
        return raw_answer(c, d, p, 4);
    }
    if (st->state == ACTIVE)
        violation("parity bits as data outside a login");
    if (st->state != IDLE && st->state != HALTED)
        drop(st);
    return 0;
}

static void one_card(uint32_t k, const uint8_t *f, uint32_t n, uint8_t tx_bits, answer_t *a)
{
    iso_state_t *st = &iso[k];
    const uint8_t *uid = k ? fake_others[k - 1].uid : fake_card.uid;
    uint32_t uid_len = k ? fake_others[k - 1].uid_len : fake_card.uid_len;
    uint8_t sak = k ? fake_others[k - 1].sak : fake_card.sak;

    if (!k && fake_nsc.written && fake_nsc.chatter) { /* noise that passes for an answer */
        if (tx_bits == 7) {
            say_bytes(a, fake_card.atqa, 2);
        } else if (n >= 2 && f[1] != 0x70) {
            static const uint8_t junk[5] = {0x12, 0x34, 0x56, 0x78, 0x9A};
            fake_nsc.garbled++;
            say_bytes(a, junk, 5);
        }
        return;
    }
    if (st->state == DEAF || (!k && fake_nsc.written && !fake_nsc.keeps))
        return;
    if (!k && fake_card.nohalt && n == 2 && f[0] == 0x50 && !f[1])
        return;
    if (!k && st->state == WAITS) {
        printf("FAIL model: a frame to a PFUID that waits for its configuration\n");
        exit(99);
    }
    if (!k)
        in_sequence(f, n, tx_bits);
    if (!k && card_state.target >= 0 && n == 16 && (st->state == AUTH || st->state == OPEN)) {
        write_data(f, st, a);
        return;
    }
    if (!k)
        card_state.target = -1;
    if (!k && (fake_card.gen1a || fake_card.gen1b || fake_card.magic)) {
        if (tx_bits == 7 && n == 1 && f[0] == 0x20 && wakes_by(0x85)) {
            if (st->state == IDLE || st->state == HALTED) {
                st->state = WOKE20;
                say_ack(a, true);
            } else {
                drop(st);
            }
            return;
        }
        if (st->state == WOKE20 && n == 1 && f[0] == 0x23 && !tx_bits) {
            st->state = OPEN;
            say_ack(a, true);
            return;
        }
        if (st->state == SEALING && n == 16) {
            if (!fake_card.seal_deaf) {
                memcpy(fake_card.config, f, 16);
                card_state.program_us = 5000;
            }
            st->state = IDLE;
            say_ack(a, true);
            return;
        }
        /* E0 00 reads and E1 00 writes; a PFUID the other way round */
        if ((st->state == OPEN || st->state == SWREAD) && n == 2 && !f[1] && fake_card.magic &&
            (f[0] == 0xE0 || f[0] == 0xE1) && (f[0] == 0xE1) != fake_card.pfuid &&
            (f[0] == 0xE1 || st->state == SWREAD)) {
            st->state = fake_card.seal_nak ? IDLE : SEALING;
            say_ack(a, !fake_card.seal_nak);
            return;
        }
        if (st->state == OPEN && n == 2 && f[0] == 0xE1 && !f[1] && fake_card.magic && fake_card.pfuid) {
            uint16_t crc = fake_crc(fake_card.config, 16);
            uint8_t end[2] = {(uint8_t)crc, (uint8_t)(crc >> 8)};
            st->state = SWREAD;
            say_bytes(a, fake_card.config, 16);
            say_bytes(a, end, 2);
            return;
        }
        if (st->state == OPEN && n == 2 && f[0] == 0xE0 && !f[1] && fake_card.magic) {
            if (fake_card.pfuid) {
                st->state = WAITS;
                say_ack(a, true);
            } else {
                uint16_t crc = fake_crc(fake_card.config, 16);
                uint8_t end[2] = {(uint8_t)crc, (uint8_t)(crc >> 8)};
                say_bytes(a, fake_card.config, 16);
                say_bytes(a, end, 2);
            }
            return;
        }
        if (st->state == OPEN && n == 2 && f[0] == 0xA8 && !f[1] && m17b()) {
            card_state.target = HIDDEN_TARGET;
            say_ack(a, true);
            return;
        }
        if (tx_bits == 7 && n == 1 && f[0] == 0x40 && (fake_card.gen1a || fake_card.gen1b || wakes_by(0))) {
            if (st->state == IDLE || st->state == HALTED) {
                st->state = fake_card.gen1b ? OPEN : WOKE;
                say_ack(a, true);
            } else {
                drop(st);
            }
            return;
        }
        if (st->state == WOKE && n == 1 && f[0] == 0x43 && !tx_bits) {
            st->state = OPEN;
            say_ack(a, true);
            return;
        }
        if (st->state == OPEN && n == 2 && f[0] == 0x30 && f[1] < card_blocks()) {
            say_bytes(a, fake_card.data + 16 * f[1], 16);
            return;
        }
        if (st->state == OPEN && n == 2 && f[0] == 0xA0 && f[1] < card_blocks()) {
            card_state.target = f[1];
            say_ack(a, true);
            return;
        }
        if (st->state == OPEN || st->state == WOKE || st->state == WOKE20 || st->state == SWREAD)
            st->state = IDLE;
    }
    if (!k && fake_nt.on && (fake_nt.kind == FAKE_GEN1A || fake_nt.kind == FAKE_GEN1B)) {
        if (tx_bits == 7 && n == 1 && f[0] == 0x40) {
            if (st->state == IDLE || st->state == HALTED) {
                st->state = fake_nt.kind == FAKE_GEN1B ? OPEN : WOKE;
                say_ack(a, true);
            } else {
                drop(st);
            }
            return;
        }
        if (st->state == WOKE && n == 1 && f[0] == 0x43 && !tx_bits) {
            st->state = OPEN;
            say_ack(a, true);
            return;
        }
        if (st->state == OPEN && n == 2 && f[0] == 0x50) {
            st->state = HALTED;
            return;
        }
        if (st->state == OPEN && n == 6 && f[0] == 0xA2) {
            uint8_t d[64];
            uint32_t bits;
            bool deaf, programs;
            fake_nt.woken = true;
            if (fake_nt_command(f, n, d, &bits, &deaf, &programs))
                for (uint32_t i = 0; i < bits; i++)
                    a->bits[a->n++] = d[i / 8] >> (i % 8) & 1;
            fake_nt.woken = false;
            if (programs)
                card_state.program_us = 4000;
            if (deaf)
                st->state = DEAF;
            return;
        }
        if (st->state == OPEN || st->state == WOKE)
            st->state = IDLE;
    }
    if (tx_bits == 7 && n == 1) {
        if (f[0] != 0x26 && f[0] != 0x52)
            return;
        if (!k)
            fake_nsc.addressed = true;
        if (!k && fake_nsc.deaf) { /* for both tries of one wake-up */
            fake_nsc.deaf--;
            return;
        }
        if (!k && fake_nsc.no_halt == 3 && f[0] == 0x26 && st->state == ACTIVE) {
            fake_nsc.garbled++;
            st->state = READY;
            st->level = 0;
            say_bytes(a, fake_card.atqa, 2);
            return;
        }
        if (st->state == IDLE || (st->state == HALTED && f[0] == 0x52) ||
            (!k && fake_nsc.no_halt == 2 && st->state == ACTIVE)) {
            if (!k)
                fake_nt_wake();
            st->was_halted = st->state == HALTED;
            st->state = READY;
            st->level = 0;
            say_bytes(a, k ? fake_others[k - 1].atqa : fake_card.atqa, 2);
        } else if (st->state != HALTED) {
            drop(st);
        }
        return;
    }
    uint32_t levels = uid_len == 4 ? 1 : uid_len == 7 ? 2 : 3;
    if (st->state == READY && (f[0] == 0x93 || f[0] == 0x95 || f[0] == 0x97) && n >= 2) {
        uint32_t level = (uint32_t)(f[0] - 0x93) / 2, more = level + 1 < levels;
        uint8_t part[5];
        if (level != st->level) {
            drop(st);
            return;
        }
        if (more) {
            part[0] = 0x88;
            memcpy(part + 1, uid + 3 * level, 3);
        } else {
            memcpy(part, uid + 3 * level, 4);
        }
        part[4] = (uint8_t)(part[0] ^ part[1] ^ part[2] ^ part[3]);
        if (!k)
            fake_nt_bcc(level, &part[4]);
        if (f[1] != 0x70) { /* anticollision: who matches answers the rest */
            uint32_t known = (uint32_t)((f[1] >> 4) - 2) * 8 + (f[1] & 15);
            for (uint32_t i = 0; i < known && i < 40; i++) {
                if ((f[2 + i / 8] ^ part[i / 8]) >> (i % 8) & 1)
                    return;
            }
            for (uint32_t i = known; i < 40; i++)
                a->bits[a->n++] = part[i / 8] >> (i % 8) & 1;
        } else if (n == 7 && !memcmp(f + 2, part, 5)) {
            uint8_t reply = more ? 0x04 : sak;
            say_bytes(a, &reply, 1);
            if (more)
                st->level++;
            else
                st->state = ACTIVE;
        } else {
            drop(st);
        }
        return;
    }
    if (st->state == ACTIVE && f[0] == 0x50 && n == 2) {
        if (!(!k && fake_nsc.no_halt))
            st->state = HALTED;
        return;
    }
    if (!k && fake_nsc.blank && st->state == ACTIVE) {
        uint8_t d[FAKE_ANSWER];
        int got = fake_nsc_command(f, n, d);
        if (got >= 0) {
            say_bytes(a, d, (uint32_t)got);
            return;
        }
    }
    if (!k && fake_nt.on && st->state == ACTIVE) {
        uint8_t d[FAKE_ANSWER];
        uint32_t bits;
        bool deaf, programs;
        if (fake_nt_command(f, n, d, &bits, &deaf, &programs))
            for (uint32_t i = 0; i < bits; i++)
                a->bits[a->n++] = d[i / 8] >> (i % 8) & 1;
        if (programs)
            card_state.program_us = 4000;
        if (deaf)
            st->state = DEAF;
        return;
    }
    if (!k && st->state == ACTIVE && f[0] == 0x80 && !f[1] && n == 2 && on80()) {
        static const uint8_t nt[4] = {0x12, 0x34, 0x56, 0x78};
        say_bytes(a, nt, 4);
        return;
    }
    bool maker = !k && (f[0] == 0x64 || f[0] == 0x65) && n == 2;
    if (maker && st->state == ACTIVE)
        fake_maker_logins++;
    maker &= fake_card.maker;
    if (!k && st->state == ACTIVE && (f[0] == 0x60 || f[0] == 0x61 || maker) && n == 2) {
        if (!fake_card.sectors)
            return;
        if (f[1] >= card_blocks()) {
            st->state = IDLE;
            say_nak(a);
            return;
        }
        st->state = LOGIN_HALF;
        uint32_t nt = card_nt(false);
        uint8_t p[4] = {(uint8_t)(nt >> 24), (uint8_t)(nt >> 16), (uint8_t)(nt >> 8), (uint8_t)nt};
        login_begin(f[1], f[0] & 1, maker, nt);
        say_bytes(a, p, 4);
        return;
    }
    if (!k && st->state == AUTH && f[0] == 0x30 && n == 2 && f[1] == 255 && fake_card.mplus) {
        say_bytes(a, fake_card.block255, 16);
        return;
    }
    if (!k && st->state == AUTH && f[0] == 0x30 && n == 2) {
        if (f[1] >= card_blocks() || sector_of(f[1]) != card_state.sector || !may_read(f[1])) {
            st->state = IDLE;
            say_nak(a);
            return;
        }
        uint8_t d[16];
        read_block(f[1], d);
        say_bytes(a, d, 16);
        return;
    }
    if (!k && st->state == AUTH && f[0] == 0xA0 && n == 2) {
        bool ok = f[1] < card_blocks() && sector_of(f[1]) == card_state.sector;
        if (ok) {
            card_state.target = f[1];
        } else {
            st->state = IDLE;
        }
        say_ack(a, ok);
        return;
    }
    if (st->state != IDLE && st->state != HALTED)
        drop(st);
}

static bool on_reader(uint32_t k, uint32_t r)
{
    return k ? fake_others[k - 1].present && fake_others[k - 1].side == r
             : fake_card.present && fake_card.side == r;
}

/* all cards on the reader hear the frame; where their answers differ, the chip sees a collision */
uint32_t cards_frame(uint32_t r, const uint8_t *f, uint32_t n, uint8_t tx_bits, uint32_t align, uint8_t *out,
                            uint8_t *bits, uint8_t *err)
{
    static answer_t sum, one;
    uint32_t heard = 0, collision = ~0u;

    sum.n = 0;
    for (uint32_t k = 0; k < CARDS; k++) {
        if (!on_reader(k, r))
            continue;
        one.n = 0;
        one_card(k, f, n, tx_bits, &one);
        if (!one.n)
            continue;
        if (!heard++) {
            sum = one;
            continue;
        }
        for (uint32_t i = 0; i < sum.n && i < one.n; i++) {
            if (sum.bits[i] != one.bits[i] && i < collision)
                collision = i;
        }
        if (one.n > sum.n) {
            memcpy(sum.bits + sum.n, one.bits + sum.n, one.n - sum.n);
            sum.n = one.n;
        }
    }
    bool anticollision = !tx_bits || n >= 2 ? (f[0] == 0x93 || f[0] == 0x95 || f[0] == 0x97) && n >= 2 && f[1] != 0x70
                                            : false;
    bool jam = fake_nsc.jams && !r && (anticollision || tx_bits == 7);
    if ((fake_noise && anticollision) || jam) { /* also with no card there */
        sum.n = anticollision ? 40 : 16;
        for (uint32_t i = 0; i < sum.n; i++)
            sum.bits[i] = rnd() & 1;
        collision = rnd() % sum.n;
        heard = 1;
    }
    if (heard && anticollision && fake_nsc.garbled) { /* one card, badly received */
        fake_nsc.garbled--;
        collision = 0;
    }
    if (!heard)
        return 0;
    if (collision != ~0u) {
        *err = 0x08;
        fake_collisions++;
        sum.bits[collision] = 1;
        for (uint32_t i = collision + 1; i < sum.n; i++)
            sum.bits[i] = 0;
    }
    if (align && !anticollision)
        violation("an answer shifted outside the anticollision");
    uint32_t total = align + sum.n, len = (total + 7) / 8;
    memset(out, 0, len);
    for (uint32_t i = 0; i < sum.n; i++)
        out[(align + i) / 8] |= (uint8_t)(sum.bits[i] << ((align + i) % 8));
    *bits = (uint8_t)(total % 8);
    return len;
}

bool card_login(const uint8_t *f)
{
    bool ok = (iso[0].state == ACTIVE || iso[0].state == AUTH) && f[1] < card_blocks() &&
              !memcmp(f + 8, fake_card.uid + fake_card.uid_len - 4, 4);

    if (ok && f[0] == 0x80) {
        ok = on80();
    } else if (ok) {
        const uint8_t *key = fake_trailer(sector_of(f[1])) + (f[0] == 0x61 ? 10 : 0);
        ok = !memcmp(f + 2, key, 6);
    }
    card_state.by80 = ok && f[0] == 0x80;
    iso[0].state = ok ? AUTH : IDLE;
    card_state.soft = card_state.maker = false;
    if (ok) {
        card_state.sector = sector_of(f[1]);
        card_state.slot = f[0] == 0x61;
    }
    return ok;
}
