/* SPDX-License-Identifier: MIT */
#include "iso14443a.h"

#include <stdio.h>
#include <string.h>

#include "fm17580.h"
#include "mfc.h"
#include "text.h"

enum { REQA = 0x26, WUPA = 0x52, SEL1 = 0x93, SEL2 = 0x95, SEL3 = 0x97, HALT = 0x50,
       LOGIN_A = 0x60, LOGIN_B = 0x61, MAKER_A = 0x64, MAKER_B = 0x65, READ = 0x30,
       GEN1A_1 = 0x40, GEN1A_2 = 0x43, WRITE = 0xA0,
       WAKE20_1 = 0x20, WAKE20_2 = 0x23, CONFIG_READ = 0xE0, CONFIG_WRITE = 0xE1, LOGIN_80 = 0x80, HIDDEN_WRITE = 0xA8 };

enum { NT_VERSION = 0x60, NT_COUNTER = 0x39, NT_SIGNATURE = 0x3C, NT_AUTH_C = 0x1A, NT_RATS = 0xE0,
       NT_PWD_AUTH = 0x1B, NT_WRITE_PAGE = 0xA2 };

#define NT_LAST_USER 225u /* of the largest type */

#define ACK 0x0Au
#define NSCK_WRITE 0x54u
#define NSCK_DONE  0xA2u
#define NSCK_READ  0x51u /* 4 pages from the one given */

const uint8_t nsck_ats[NSCK_ATS] = {0x05, 0x72, 0xF7, 0x60, 0x02};

#define CASCADE_TAG 0x88u
#define SAK_MORE    0x04u

/* 93, 95, 97 with NVB 20..67: the UID bits known so far, asking for the rest (ISO 14443-3) */
static bool is_anticollision(const uint8_t *f, uint32_t len, uint8_t bits)
{
    if (len < 2 || (f[0] != SEL1 && f[0] != SEL2 && f[0] != SEL3))
        return false;
    uint32_t bytes = f[1] >> 4, rest = f[1] & 15u;

    return bytes >= 2 && bytes <= 6 && rest <= 7 && bits == rest && len == bytes + (rest ? 1u : 0u);
}

static bool door;  /* inside iso_backdoor(): the only time READ may send 40 and 43 */

bool iso_in_backdoor(void)
{
    return door;
}

bool iso_allowed(const uint8_t *f, uint32_t len, uint8_t bits, bool login)
{
    if (login) /* command, block, key, four UID bytes */
        return len == 12 && !bits && (f[0] == LOGIN_A || f[0] == LOGIN_B);
    if (is_anticollision(f, len, bits))
        return true;
    if (bits)
        return bits == 7 && len == 1 && (f[0] == REQA || f[0] == WUPA || (door && f[0] == GEN1A_1));
    if (!len)
        return false;
    switch (f[0]) {
    case SEL1:
    case SEL2:
    case SEL3:
        return len == 7 && f[1] == 0x70; /* the full select */
    case GEN1A_2: /* READ's wake-up, docs/READ.md */
        return door && len == 1;
    case HALT:
        return len == 2 && f[1] == 0;
    case LOGIN_A:
    case LOGIN_B:
    case MAKER_A: /* a login, never the chip's own */
    case MAKER_B:
    case READ:
        return len == 2;
    default:
        return false;
    }
}

static struct {
    bool look, write;
    bool armed;          /* block 0 may go out */
    bool new_uid;        /* block 0 has gone out: the blank may answer with the UID in it */
    bool woken;          /* Gen1a or USCUID, since the last wake-up or select */
    bool hidden_sent;    /* A8 has gone out since block 0 was armed */
    bool pages;          /* open for Ultralight or NTAG pages */
    bool nsck;           /* open for the two halves of an NSCK */
    bool seal;           /* one iso_seal() */
    uint8_t last_page;
    iso_plan_t plan;
    uint8_t block0[16];
    bool uid;                /* open for pages 0..2 too, with exactly these bytes */
    uint8_t uid_left;        /* a bit per page of them that may still go out */
    uint8_t uid_wake;        /* 0: ordinary; 1: each after 40, 43; 2: after 40 alone */
    bool uid_once;           /* page 0 goes out a single time */
    uint8_t uid_pages[12], new_id[7];
} lock;

/* the card last selected on each reader */
static struct {
    uint8_t uid[ISO_UID_MAX], len;
    bool nsck; /* has answered RATS with nsck_ats since */
} selected[FM_READERS];

static void note_selected(uint32_t reader, const iso_id_t *id)
{
    memcpy(selected[reader].uid, id->uid, sizeof id->uid);
    selected[reader].len = id->uid_len;
    selected[reader].nsck = false;
}

/* the only way to the antenna for everything that does not write */
static fm_end_t send(uint32_t reader, fm_io_t *io)
{
    if (!iso_allowed(io->tx, io->tx_len, io->tx_bits, io->login) ||
        (!io->login && (io->tx_crc || io->rx_crc) &&
         (is_anticollision(io->tx, io->tx_len, io->tx_bits) || io->tx_len == 1)))
        return FM_DEAD;
    return fm_exchange(reader, io);
}

static fm_end_t frame(uint32_t reader, fm_io_t *io, const uint8_t *tx, uint32_t len, bool tx_crc, bool rx_crc)
{
    memset(io, 0, sizeof *io);
    io->tx = tx;
    io->tx_len = len;
    io->tx_crc = tx_crc;
    io->rx_crc = rx_crc;
    return send(reader, io);
}

/* A card left in another state ignores the first one, so two tries. */
static fm_end_t wake(uint32_t reader, fm_io_t *io, bool all, int tries)
{
    uint8_t cmd = all ? WUPA : REQA;
    fm_end_t end = FM_TIMEOUT;

    selected[reader].len = 0;
    selected[reader].nsck = false;
    lock.woken = false;

    fm_crypto_off(reader);
    for (int i = 0; i < tries && end == FM_TIMEOUT; i++) {
        memset(io, 0, sizeof *io);
        io->tx = &cmd;
        io->tx_len = 1;
        io->tx_bits = 7;
        end = send(reader, io);
    }
    return end;
}

/* collision: set if several cards answered the select differently */
static bool select_level(uint32_t reader, uint8_t sel, const uint8_t part[5], uint8_t *sak, bool *collision)
{
    uint8_t tx[7] = {sel, 0x70};
    fm_io_t io;

    memcpy(tx + 2, part, 5);
    if (frame(reader, &io, tx, 7, true, true) != FM_DONE)
        return false;
    if (collision && (io.errors & FM_ERR_COLL))
        *collision = true;
    if (io.errors || io.rx_len != 1)
        return false;
    *sak = io.rx[0];
    return true;
}

static uint8_t bcc(const uint8_t p[4])
{
    return (uint8_t)(p[0] ^ p[1] ^ p[2] ^ p[3]);
}

enum { FIND_WAKE, FIND_ASK, FIND_SELECT };

void iso_find_begin(iso_find_t *f, uint32_t reader, bool all)
{
    memset(f, 0, sizeof *f);
    f->reader = (uint8_t)reader;
    f->all = all;
}

/* no answer that makes sense: after a collision there were cards */
static iso_found_t failed(const iso_find_t *f)
{
    return f->collided ? ISO_MANY : ISO_NONE;
}

/* Ask with the bits known. After a collision the bits up to the last 1 received are good, or one more:
 * at the first unknown bit either value belongs to a card. At most 32 collisions per level. */
static iso_found_t ask(iso_find_t *f)
{
    uint32_t known = f->known, whole = known / 8, rest = known % 8;
    uint8_t tx[7] = {(uint8_t)(SEL1 + 2 * f->level), (uint8_t)((2 + whole) << 4 | rest)};
    fm_io_t io;

    memcpy(tx + 2, f->part, whole + (rest ? 1 : 0));
    memset(&io, 0, sizeof io);
    io.tx = tx;
    io.tx_len = 2 + whole + (rest ? 1 : 0);
    io.tx_bits = (uint8_t)rest;
    io.rx_align = (uint8_t)rest;
    if (send(f->reader, &io) != FM_DONE)
        return failed(f);
    bool collision = io.errors & FM_ERR_COLL;
    if (!collision && (io.errors || io.rx_len != 5 - whole))
        return failed(f);

    for (uint32_t i = whole; i < 5; i++) {
        uint8_t got = i - whole < io.rx_len ? io.rx[i - whole] : 0;
        uint8_t keep = i == whole ? (uint8_t)((1u << rest) - 1) : 0;
        f->part[i] = (uint8_t)((f->part[i] & keep) | (got & ~keep));
    }
    if (!collision) {
        if (bcc(f->part) != f->part[4])
            return failed(f);
        f->phase = FIND_SELECT;
        return ISO_MORE;
    }
    f->collided = true;
    if (known >= 32)
        return ISO_MANY;
    uint32_t next = known + 1;
    for (uint32_t b = known + 1; b < 32; b++) {
        if (f->part[b / 8] >> (b % 8) & 1)
            next = b + 1;
    }
    /* what is past the known bits goes */
    for (uint32_t b = next; b < 40; b++)
        f->part[b / 8] &= (uint8_t)~(1u << (b % 8));
    f->known = (uint8_t)next;
    return ISO_MORE;
}

iso_found_t iso_find_step(iso_find_t *f)
{
    fm_io_t io;

    switch (f->phase) {
    case FIND_WAKE:
        /* a garbled answer still means a card: the anticollision tells */
        if (wake(f->reader, &io, f->all, f->once ? 1 : 2) != FM_DONE)
            return ISO_NONE;
        memcpy(f->id.atqa, io.rx, 2);
        f->atqa_mixed = io.errors & FM_ERR_COLL;
        f->phase = FIND_ASK;
        return ISO_MORE;
    case FIND_ASK:
        return ask(f);
    default: {
        uint8_t sak;
        if (!select_level(f->reader, (uint8_t)(SEL1 + 2 * f->level), f->part, &sak, &f->collided))
            return failed(f);
        iso_id_t *id = &f->id;
        if (!(sak & SAK_MORE)) {
            memcpy(id->uid + id->uid_len, f->part, 4);
            id->uid_len += 4;
            id->sak = sak;
            if (f->atqa_mixed) /* at least the bits for the UID's size are this card's */
                id->atqa[0] = (uint8_t)((id->atqa[0] & 0x3F) | (f->level << 6));
            note_selected(f->reader, id);
            return ISO_CARD;
        }
        if (f->part[0] != CASCADE_TAG || f->level == 2)
            return failed(f);
        memcpy(id->uid + id->uid_len, f->part + 1, 3);
        id->uid_len += 3;
        f->level++;
        f->known = 0;
        memset(f->part, 0, sizeof f->part);
        f->phase = FIND_ASK;
        return ISO_MORE;
    }
    }
}

void iso_halt(uint32_t reader)
{
    static const uint8_t halt[2] = {HALT, 0};
    fm_io_t io;

    frame(reader, &io, halt, 2, true, false); /* a card that heard it says nothing */
}

bool iso_reselect(uint32_t reader, const iso_id_t *id)
{
    fm_io_t io;
    uint32_t at = 0;

    if (wake(reader, &io, true, 2) != FM_DONE)
        return false;
    for (uint32_t level = 0; level < 3; level++) {
        bool more = id->uid_len - at > 4;
        uint8_t part[5], sak;
        if (more) {
            part[0] = CASCADE_TAG;
            memcpy(part + 1, id->uid + at, 3);
            at += 3;
        } else {
            memcpy(part, id->uid + at, 4);
        }
        part[4] = bcc(part);
        if (!select_level(reader, (uint8_t)(SEL1 + 2 * level), part, &sak, NULL) || !(sak & SAK_MORE) == more)
            return false;
        if (!more) {
            note_selected(reader, id);
            return true;
        }
    }
    return false;
}

bool iso_block_exists(uint32_t reader, uint8_t block)
{
    uint8_t tx[2] = {LOGIN_A, block};
    fm_io_t io;

    /* the card's random number: four bytes */
    return frame(reader, &io, tx, 2, true, false) == FM_DONE && !io.errors && io.rx_len == 4;
}

bool iso_login(uint32_t reader, uint32_t slot, uint8_t block, const uint8_t key[6], const uint8_t uid4[4])
{
    uint8_t tx[12] = {slot ? LOGIN_B : LOGIN_A, block};
    fm_io_t io;

    memcpy(tx + 2, key, 6);
    memcpy(tx + 8, uid4, 4);
    memset(&io, 0, sizeof io);
    io.tx = tx;
    io.tx_len = 12;
    io.login = true;
    return send(reader, &io) == FM_DONE && !io.errors && fm_crypto_on(reader);
}

bool iso_read(uint32_t reader, uint8_t block, uint8_t out[16])
{
    uint8_t tx[2] = {READ, block};
    fm_io_t io;

    if (frame(reader, &io, tx, 2, true, true) != FM_DONE || io.errors || io.rx_len != 16 || io.rx_bits)
        return false;
    memcpy(out, io.rx, 16);
    return true;
}

/* a one byte wake-up; true if the 4-bit A came */
static bool wake_ack(uint32_t reader, uint8_t cmd, uint8_t bits)
{
    fm_io_t io;

    memset(&io, 0, sizeof io);
    io.tx = &cmd;
    io.tx_len = 1;
    io.tx_bits = bits;
    return send(reader, &io) == FM_DONE && !io.errors && io.rx_len == 1 && io.rx_bits == 4 && (io.rx[0] & 0x0F) == ACK;
}

uint32_t iso_backdoor(uint32_t reader)
{
    selected[reader].len = 0;
    selected[reader].nsck = false;
    lock.woken = false;
    fm_crypto_off(reader);
    door = true;
    uint32_t woken = !wake_ack(reader, GEN1A_1, 7) ? 0u : wake_ack(reader, GEN1A_2, 0) ? 1u : 2u;
    door = false;
    return woken;
}

/* ---- logins with Crypto1 on this side ---- */

#define READER_NONCE 0x11213141u /* any value works, docs/spec/attacks.md section 2 */

/* ISO 14443-3 annex B */
uint16_t iso_crc_a_on(uint16_t so_far, const uint8_t *p, uint32_t n)
{
    uint32_t crc = so_far;

    while (n--) {
        uint32_t b = (*p++ ^ crc) & 0xFFu;
        b = (b ^ (b << 4)) & 0xFFu;
        crc = (crc >> 8) ^ (b << 8) ^ (b << 3) ^ (b >> 4);
    }
    return (uint16_t)crc;
}

uint16_t iso_crc_a(const uint8_t *p, uint32_t n)
{
    return iso_crc_a_on(ISO_CRC_A_START, p, n);
}

bool iso_crc_ok(const uint8_t *p, uint32_t n)
{
    uint16_t sum = n > 2 ? iso_crc_a(p, n - 2) : 0;

    return n > 2 && p[n - 2] == (uint8_t)sum && p[n - 1] == sum >> 8;
}

/* first bytes that change a card, or may (docs/APP_BASE.md) */
bool iso_pc_writes(const uint8_t *frame, uint32_t len, uint8_t bits)
{
    static const uint8_t list[] = {
        WRITE, HIDDEN_WRITE, 0xA1, 0xC0, 0xC1, 0xC2, 0xB0,       /* Mifare, sector select */
        NT_WRITE_PAGE, 0xA5, 0xA6, NT_PWD_AUTH,                  /* Ultralight, NTAG */
        GEN1A_1, 0x41, GEN1A_2, WAKE20_1, WAKE20_2,              /* magic wake-ups */
        CONFIG_WRITE, 0xE2, NSCK_WRITE,
        0xCF, 0xF0, 0xF1, 0xF6, 0xF8, 0xF9, 0xFE,                /* Gen4, USCUID erase */
        0x90, 0x00, 0xAA,                                         /* Gen3, Super Gen1, Super Furui */
    };
    /* a single part byte goes out without its high bits */
    uint8_t sent = len == 1 && bits ? (uint8_t)(frame[0] & ((1u << bits) - 1u)) : frame[0];

    for (uint32_t i = 0; i < sizeof list; i++) {
        if (frame[0] == list[i] || sent == list[i])
            return true;
    }
    return false;
}

fm_end_t iso_pc_frame(uint32_t reader, fm_io_t *io, bool ok)
{
    if (!ok && iso_pc_writes(io->tx, io->tx_len, io->tx_bits))
        return FM_DEAD; /* nothing is sent */
    selected[reader].len = 0; /* what it did to the card is not known */
    selected[reader].nsck = false;
    lock.woken = false;
    return fm_exchange(reader, io);
}

static uint8_t be(uint32_t word, uint32_t k)
{
    return (uint8_t)(word >> (24 - 8 * k));
}

/* n bytes with their parity bits out; 9 bits a byte, the parity last. The bits that came back */
static uint32_t raw_send(uint32_t reader, const uint8_t *data, const uint8_t *par, uint32_t n, fm_io_t *io)
{
    uint8_t tx[FM_TX_MAX] = {0};

    for (uint32_t i = 0; i < n * 9; i++) {
        uint32_t bit = i % 9 == 8 ? par[i / 9] & 1u : (uint32_t)data[i / 9] >> (i % 9) & 1u;
        tx[i / 8] |= (uint8_t)(bit << (i % 8));
    }
    memset(io, 0, sizeof *io);
    io->tx = tx;
    io->tx_len = (n * 9 + 7) / 8;
    io->tx_bits = (uint8_t)(n * 9 % 8);
    io->raw_parity = true;
    if (fm_exchange(reader, io) != FM_DONE || io->errors)
        return 0;
    return io->rx_len * 8 - (io->rx_bits ? 8u - io->rx_bits : 0u);
}

/* want bytes back */
static bool raw(uint32_t reader, const uint8_t *data, const uint8_t *par, uint32_t n, uint8_t *got, uint8_t *got_par,
                uint32_t want)
{
    fm_io_t io;

    if (raw_send(reader, data, par, n, &io) != want * 9)
        return false;
    for (uint32_t k = 0; k < want; k++) {
        got[k] = 0;
        for (uint32_t b = 0; b < 9; b++) {
            uint32_t i = 9 * k + b, bit = io.rx[i / 8] >> (i % 8) & 1u;
            if (b < 8)
                got[k] |= (uint8_t)(bit << b);
            else
                got_par[k] = (uint8_t)bit;
        }
    }
    return true;
}

static uint8_t login_byte(uint32_t slot)
{
    return (uint8_t)((slot & 1u ? LOGIN_B : LOGIN_A) + (slot & ISO_MAKER ? MAKER_A - LOGIN_A : 0));
}

/* a two byte command, encrypted in the session; want bytes come back */
static bool ask_inside(uint32_t reader, crypto1_t *c, uint8_t cmd, uint8_t block, uint8_t *got, uint8_t *got_par,
                       uint32_t want)
{
    uint8_t plain[4] = {cmd, block}, data[4], par[4];
    uint16_t crc = iso_crc_a(plain, 2);

    if (!iso_allowed(plain, 2, 0, false))
        return false;
    plain[2] = (uint8_t)crc;
    plain[3] = (uint8_t)(crc >> 8);
    for (uint32_t k = 0; k < 4; k++) {
        data[k] = plain[k] ^ crypto1_byte(c, 0, false);
        par[k] = (uint8_t)(odd_parity8(plain[k]) ^ crypto1_peek(c));
    }
    return raw(reader, data, par, 4, got, got_par, want);
}

bool iso_nonce(uint32_t reader, uint32_t slot, uint8_t block, uint32_t *nt)
{
    uint8_t tx[2] = {login_byte(slot), block};
    fm_io_t io;

    fm_crypto_off(reader);
    if (frame(reader, &io, tx, 2, true, false) != FM_DONE || io.errors || io.rx_len != 4 || io.rx_bits)
        return false;
    *nt = (uint32_t)io.rx[0] << 24 | (uint32_t)io.rx[1] << 16 | (uint32_t)io.rx[2] << 8 | io.rx[3];
    return true;
}

iso_soft_t iso_soft_login(uint32_t reader, crypto1_t *c, bool nested, uint32_t slot, uint8_t block,
                          const uint8_t key[6], const uint8_t uid4[4], uint32_t *nt)
{
    uint8_t got[4], got_par[4], data[8], par[8];
    uint32_t uid = (uint32_t)uid4[0] << 24 | (uint32_t)uid4[1] << 16 | (uint32_t)uid4[2] << 8 | uid4[3];

    if (nested) {
        if (!ask_inside(reader, c, login_byte(slot), block, got, got_par, 4))
            return ISO_SOFT_SILENT;
        crypto1_init(c, key);
        *nt = 0;
        for (uint32_t k = 0; k < 4; k++)
            *nt = *nt << 8 | (uint8_t)(got[k] ^ crypto1_byte(c, (uint8_t)(be(uid, k) ^ got[k]), true));
    } else {
        if (!iso_nonce(reader, slot, block, nt))
            return ISO_SOFT_SILENT;
        crypto1_init(c, key);
        crypto1_word(c, uid ^ *nt, false);
    }
    uint32_t ar = prng_next(*nt, 64);
    for (uint32_t k = 0; k < 8; k++) {
        uint8_t p = k < 4 ? be(READER_NONCE, k) : be(ar, k - 4);
        data[k] = p ^ crypto1_byte(c, k < 4 ? p : 0, false);
        par[k] = (uint8_t)(odd_parity8(p) ^ crypto1_peek(c));
    }
    if (!raw(reader, data, par, 8, got, got_par, 4))
        return ISO_SOFT_REFUSED;
    uint32_t at = 0;
    for (uint32_t k = 0; k < 4; k++)
        at = at << 8 | (uint8_t)(got[k] ^ crypto1_byte(c, 0, false));
    return at == prng_next(*nt, 96) ? ISO_SOFT_OK : ISO_SOFT_REFUSED;
}

bool iso_soft_ask(uint32_t reader, crypto1_t *c, uint32_t slot, uint8_t block, uint32_t *ent, uint8_t *par)
{
    uint8_t got[4], got_par[4];

    if (!ask_inside(reader, c, login_byte(slot), block, got, got_par, 4))
        return false;
    *ent = (uint32_t)got[0] << 24 | (uint32_t)got[1] << 16 | (uint32_t)got[2] << 8 | got[3];
    *par = (uint8_t)(got_par[0] | got_par[1] << 1 | got_par[2] << 2 | got_par[3] << 3);
    return true;
}

bool iso_dark(uint32_t reader, const uint8_t data[8], uint8_t par, uint8_t *nack)
{
    uint8_t p[8];
    fm_io_t io;

    for (uint32_t k = 0; k < 8; k++)
        p[k] = par >> k & 1u;
    if (raw_send(reader, data, p, 8, &io) != 4)
        return false;
    *nack = io.rx[0] & 15u;
    return true;
}

bool iso_soft_read(uint32_t reader, crypto1_t *c, uint8_t block, uint8_t out[16])
{
    uint8_t got[18], got_par[18];

    if (!ask_inside(reader, c, READ, block, got, got_par, 18))
        return false;
    for (uint32_t k = 0; k < 18; k++)
        got[k] ^= crypto1_byte(c, 0, false);
    uint16_t crc = iso_crc_a(got, 16);
    if (got[16] != (uint8_t)crc || got[17] != crc >> 8)
        return false;
    memcpy(out, got, 16);
    return true;
}

/* ---- writing ---- */

void iso_lock_close(void)
{
    memset(&lock, 0, sizeof lock);
}

void iso_lock_look(uint32_t reader)
{
    iso_lock_close();
    lock.look = true;
    lock.plan.reader = (uint8_t)reader;
}

void iso_lock_open(const iso_plan_t *plan)
{
    iso_lock_close();
    lock.write = true;
    lock.plan = *plan;
    lock.plan.blocks[0] &= (uint8_t)~1u;
}

bool iso_lock_block0(const uint8_t data[16])
{
    if (!lock.write || (lock.plan.uid_len == 4 && bcc(data) != data[4]))
        return false;
    memcpy(lock.block0, data, 16);
    lock.armed = true;
    lock.hidden_sent = false;
    return true;
}

/* the selected card is the blank of the plan, by its UID before or after block 0 */
static bool is_blank(uint32_t reader)
{
    const iso_plan_t *p = &lock.plan;

    if (reader != p->reader || !p->uid_len || selected[reader].len != p->uid_len)
        return false;
    if (lock.uid) { /* the new one, and between the pages the old one half replaced */
        const uint8_t *s = selected[reader].uid;
        if (!memcmp(s, lock.new_id, 7) || (!memcmp(s, lock.new_id, 3) && !memcmp(s + 3, p->uid + 3, 4)))
            return true;
    }
    return !memcmp(selected[reader].uid, p->uid, p->uid_len) ||
           (lock.new_uid && !memcmp(selected[reader].uid, lock.block0, p->uid_len));
}

/* one frame past the list; four bits come back */
static iso_write_t lock_send(uint32_t reader, const uint8_t *tx, uint32_t len, uint8_t bits, bool crc, bool slow)
{
    fm_io_t io;

    memset(&io, 0, sizeof io);
    io.tx = tx;
    io.tx_len = len;
    io.tx_bits = bits;
    io.tx_crc = crc;
    io.slow = slow;
    if (fm_exchange(reader, &io) != FM_DONE || io.errors || io.rx_len != 1 || io.rx_bits != 4)
        return ISO_SILENT;
    return (io.rx[0] & 0x0F) == ACK ? ISO_WRITTEN : ISO_REFUSED;
}

/* 20 and 23: 0, 1 both, 2 the first alone */
static uint32_t wake20(uint32_t reader)
{
    static const uint8_t first = WAKE20_1, second = WAKE20_2;

    fm_crypto_off(reader);
    if (lock_send(reader, &first, 1, 7, false, false) != ISO_WRITTEN)
        return 0;
    return lock_send(reader, &second, 1, 0, false, false) == ISO_WRITTEN ? 1 : 2;
}

uint32_t iso_wake20(uint32_t reader)
{
    lock.woken = false;
    if (!lock.look || reader != lock.plan.reader)
        return 0;
    uint32_t r = wake20(reader);
    lock.woken = lock.plan.by20 = r == 1; /* from now on iso_gen1a_wake() is this one */
    return r;
}

iso_cfg_t iso_config(uint32_t reader, uint8_t out[16])
{
    static const uint8_t ask[2] = {CONFIG_READ, 0};
    iso_cfg_t r = CFG_NONE;
    fm_io_t io;

    if (!lock.look || reader != lock.plan.reader || !lock.woken)
        return CFG_NONE;
    memset(&io, 0, sizeof io);
    io.tx = ask;
    io.tx_len = 2;
    io.tx_crc = true; /* the answer's is checked here: four bits have none */
    if (fm_exchange(reader, &io) == FM_DONE) {
        if (io.rx_len == 1 && io.rx_bits == 4) {
            r = (io.rx[0] & 0x0F) == ACK ? CFG_SWAPPED : CFG_REFUSED;
        } else if (!io.errors && !io.rx_bits && io.rx_len == 18 &&
                   iso_crc_a(io.rx, 16) == (uint16_t)(io.rx[16] | io.rx[17] << 8)) {
            memcpy(out, io.rx, 16);
            r = CFG_BYTES;
        }
    }
    fm_power(reader, false); /* nothing more in this field: a PFUID may wait for 16 bytes */
    lock.woken = false;
    selected[reader].len = 0;
    return r;
}

bool iso_ask80(uint32_t reader, uint8_t nt[4])
{
    static const uint8_t ask[2] = {LOGIN_80, 0};
    fm_io_t io;

    if (!lock.look || reader != lock.plan.reader || !selected[reader].len)
        return false;
    memset(&io, 0, sizeof io);
    io.tx = ask; /* past the list, as every frame behind the lock */
    io.tx_len = 2;
    io.tx_crc = true;
    bool ok = fm_exchange(reader, &io) == FM_DONE && !io.errors && !io.rx_bits && io.rx_len == 4;
    if (ok)
        memcpy(nt, io.rx, 4);
    selected[reader].len = 0;
    return ok;
}

uint32_t iso_gen1a_wake(uint32_t reader)
{
    static const uint8_t first = GEN1A_1, second = GEN1A_2;
    lock.woken = false;
    if (lock.write) {
        if (!lock.plan.gen1a || !is_blank(reader))
            return 0;
        iso_halt(reader);
    } else if (lock.pages && lock.uid_wake) {
        if (!is_blank(reader))
            return 0;
        iso_halt(reader);
    } else if (!lock.look || reader != lock.plan.reader) {
        return 0;
    }
    if (lock.plan.by20) {
        lock.woken = wake20(reader) == 1;
        return lock.woken;
    }
    bool alone = lock.pages ? lock.uid_wake == 2 : lock.plan.gen1b; /* known by now: no 43 */
    fm_crypto_off(reader);
    if (lock_send(reader, &first, 1, 7, false, false) != ISO_WRITTEN)
        return 0;
    if (!alone && lock_send(reader, &second, 1, 0, false, false) != ISO_WRITTEN) {
        if (lock.write || lock.pages)
            return 0;
        alone = lock.plan.gen1b = true;
    }
    lock.woken = true;
    return alone ? 2 : 1;
}

bool iso_seal_expects(const uint8_t config[16], bool swapped)
{
    /* UFUID, PFUID: they differ in bytes 10 and 11 */
    uint8_t want[16] = {0x7A, 0xFF, 0, 0, 0, 0, 0, 0, 0xBA, 0xFA, 0, 0, 0, 0, 0, 0x08};

    if (swapped) {
        want[10] = 0x35;
        want[11] = 0x85;
    }
    return !memcmp(config, want, 16);
}

void iso_lock_seal(uint32_t reader)
{
    iso_lock_close();
    lock.seal = true;
    lock.plan.reader = (uint8_t)reader;
}

static iso_seal_t seal_frames(uint32_t reader, bool swapped)
{
    static const uint8_t first = GEN1A_1, second = GEN1A_2;
    /* wake-up off, all options off, SAK 08 */
    static const uint8_t block[16] = {0x85, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x08};
    /* a PFUID has the two commands the other way round */
    const uint8_t ask[2] = {swapped ? CONFIG_WRITE : CONFIG_READ, 0}, put[2] = {swapped ? CONFIG_READ : CONFIG_WRITE, 0};
    fm_io_t io;

    fm_crypto_off(reader);
    if (lock_send(reader, &first, 1, 7, false, false) != ISO_WRITTEN ||
        lock_send(reader, &second, 1, 0, false, false) != ISO_WRITTEN)
        return ISO_SEAL_ASLEEP;
    memset(&io, 0, sizeof io);
    io.tx = ask;
    io.tx_len = 2;
    io.tx_crc = true;
    /* anything but 16 bytes, an ACK above all, ends it: nothing may follow that */
    if (fm_exchange(reader, &io) != FM_DONE || io.errors || io.rx_bits || io.rx_len != 18 ||
        iso_crc_a(io.rx, 16) != (uint16_t)(io.rx[16] | io.rx[17] << 8) || !iso_seal_expects(io.rx, swapped))
        return ISO_SEAL_SETTINGS;
    if (lock_send(reader, put, 2, 0, true, false) != ISO_WRITTEN)
        return ISO_SEAL_REFUSED;
    lock_send(reader, block, 16, 0, true, true);
    return ISO_SEAL_SENT;
}

iso_seal_t iso_seal(uint32_t reader, bool swapped)
{
    if (!lock.seal || reader != lock.plan.reader)
        return ISO_SEAL_ASLEEP;
    lock.seal = false;
    iso_seal_t r = seal_frames(reader, swapped);
    fm_power(reader, false);
    selected[reader].len = 0;
    return r;
}

/* a trailer whose access bytes contradict themselves locks its sector for good */
static bool trailer_fits(uint32_t block, const uint8_t d[16])
{
    if (block < 128 ? block % 4 != 3 : block % 16 != 15)
        return true;
    return mfc_trailer_ok(d + 6);
}

bool iso_login80(uint32_t reader, uint8_t block, const uint8_t uid4[4])
{
    uint8_t tx[12] = {LOGIN_80, block}; /* key 00..00 */
    fm_io_t io;

    if (!lock.write || !lock.plan.by80 || !is_blank(reader))
        return false;
    memcpy(tx + 8, uid4, 4);
    memset(&io, 0, sizeof io);
    io.tx = tx;
    io.tx_len = 12;
    io.login = true;
    return fm_exchange(reader, &io) == FM_DONE && !io.errors && fm_crypto_on(reader);
}

iso_write_t iso_write_uid7(uint32_t reader, uint8_t sak)
{
    static const uint8_t command[2] = {HIDDEN_WRITE, 0};
    const uint8_t *u = lock.block0;

    if (!lock.write || !lock.plan.hidden || lock.plan.uid_len != 7 || !lock.woken || !lock.armed ||
        lock.hidden_sent || !is_blank(reader))
        return ISO_LOCKED;
    uint8_t d[16] = {CASCADE_TAG, u[0], u[1], u[2], (uint8_t)(CASCADE_TAG ^ u[0] ^ u[1] ^ u[2]), 0x04,
                     u[3], u[4], u[5], u[6], (uint8_t)(u[3] ^ u[4] ^ u[5] ^ u[6]), sak};
    lock.hidden_sent = lock.new_uid = true;
    iso_write_t r = lock_send(reader, command, 2, 0, true, false);
    if (r == ISO_WRITTEN)
        r = lock_send(reader, d, 16, 0, true, true);
    if (r != ISO_WRITTEN) {
        selected[reader].len = 0;
        lock.woken = false;
    }
    return r;
}

iso_write_t iso_write(uint32_t reader, uint8_t block, const uint8_t data[16])
{
    if (!lock.write || !is_blank(reader) || !trailer_fits(block, data))
        return ISO_LOCKED;
    if (lock.plan.gen1a ? !lock.woken : !fm_crypto_on(reader))
        return ISO_LOCKED;
    if (!block) {
        if (!lock.armed || memcmp(data, lock.block0, 16))
            return ISO_LOCKED;
        lock.armed = lock.plan.gen1a; /* whatever comes back: it was used */
        lock.new_uid = true;
    } else if (!(lock.plan.blocks[block / 8] >> (block % 8) & 1)) {
        return ISO_LOCKED;
    }

    uint8_t command[2] = {WRITE, block};
    iso_write_t r = lock_send(reader, command, 2, 0, true, false);
    if (r == ISO_WRITTEN)
        r = lock_send(reader, data, 16, 0, true, true); /* the card programs before it answers */
    if (r != ISO_WRITTEN) {
        selected[reader].len = 0; /* select again before anything else */
        lock.woken = false;
    }
    return r;
}

/* ---- Ultralight and NTAG ---- */

bool iso_nt_allowed(const uint8_t *f, uint32_t len)
{
    if (len == 1)
        return f[0] == NT_VERSION;
    if (len != 2)
        return false;
    switch (f[0]) {
    case NT_COUNTER:
        return f[1] <= 2;
    case NT_SIGNATURE:
    case NT_AUTH_C:
        return f[1] == 0;
    case NT_RATS:
        return f[1] == 0x50;
    default:
        return false;
    }
}

/* the answer has a check value; four bits are a refusal */
static uint32_t nt_exchange(uint32_t reader, const uint8_t *tx, uint32_t len, uint8_t *out, uint32_t most)
{
    fm_io_t io;

    memset(&io, 0, sizeof io);
    io.tx = tx;
    io.tx_len = len;
    io.tx_crc = true;
    io.rx_crc = true;
    if (fm_exchange(reader, &io) != FM_DONE || io.errors || io.rx_bits || io.rx_len > most)
        return 0;
    memcpy(out, io.rx, io.rx_len);
    return io.rx_len;
}

uint32_t iso_nt(uint32_t reader, const uint8_t *cmd, uint32_t len, uint8_t *out, uint32_t most)
{
    return iso_nt_allowed(cmd, len) ? nt_exchange(reader, cmd, len, out, most) : 0;
}

bool iso_nt_auth(uint32_t reader, const uint8_t pwd[4], uint8_t pack[2])
{
    uint8_t tx[5] = {NT_PWD_AUTH}, rx[2];

    memcpy(tx + 1, pwd, 4);
    if (nt_exchange(reader, tx, 5, rx, 2) != 2)
        return false;
    memcpy(pack, rx, 2);
    return true;
}

void iso_lock_pages(const iso_plan_t *plan, uint32_t last)
{
    iso_lock_close();
    lock.pages = plan->uid_len == 7 && !plan->gen1a;
    lock.plan = *plan;
    lock.last_page = (uint8_t)(last < NT_LAST_USER ? last : NT_LAST_USER);
}

bool iso_lock_uid(const uint8_t pages[12], uint8_t wake_up, bool once)
{
    if (!lock.pages || wake_up > 2 || pages[3] != (CASCADE_TAG ^ pages[0] ^ pages[1] ^ pages[2]) ||
        pages[8] != bcc(pages + 4) || pages[10] || pages[11])
        return false;
    memcpy(lock.uid_pages, pages, 12);
    memcpy(lock.new_id, pages, 3);
    memcpy(lock.new_id + 3, pages + 4, 4);
    lock.uid = true;
    lock.uid_left = 7;
    lock.uid_wake = wake_up;
    lock.uid_once = once;
    return true;
}

iso_write_t iso_write_page(uint32_t reader, uint32_t page, const uint8_t data[4])
{
    if (!lock.pages || !is_blank(reader))
        return ISO_LOCKED;
    if (page < 3) {
        if (!lock.uid || !(lock.uid_left >> page & 1) || memcmp(data, lock.uid_pages + 4 * page, 4) ||
            (lock.uid_wake && !lock.woken))
            return ISO_LOCKED;
        if (!page && lock.uid_once)
            lock.uid_left &= (uint8_t)~1u;
    } else if (page < 4 || page > lock.last_page || !(lock.plan.blocks[page / 8] >> (page % 8) & 1)) {
        return ISO_LOCKED;
    }
    uint8_t tx[6] = {NT_WRITE_PAGE, (uint8_t)page};
    memcpy(tx + 2, data, 4);
    iso_write_t r = lock_send(reader, tx, 6, 0, true, true); /* programs before it answers */
    if (r != ISO_WRITTEN && (page > 2 || r != ISO_SILENT)) /* the UID pages go on after silence */
        selected[reader].len = 0;
    return r;
}

/* ---- NSCK ---- */

void iso_rats(uint32_t reader, iso_rats_t *r)
{
    static const uint8_t rats[2] = {NT_RATS, 0x50};
    fm_io_t io;

    memset(r, 0, sizeof *r);
    selected[reader].nsck = false;
    if (!selected[reader].len || !iso_nt_allowed(rats, 2))
        return;
    memset(&io, 0, sizeof io);
    io.tx = rats;
    io.tx_len = 2;
    io.tx_crc = io.rx_crc = io.wait = true;
    if (fm_exchange(reader, &io) != FM_DONE) {
        r->how = RATS_SILENT;
        return;
    }
    r->errors = io.errors;
    r->len = (uint8_t)io.rx_len;
    memcpy(r->ats, io.rx, io.rx_len);
    r->how = io.errors || io.rx_bits || !io.rx_len ? RATS_BAD : RATS_ATS;
    selected[reader].nsck = r->how == RATS_ATS && r->len == NSCK_ATS && !memcmp(r->ats, nsck_ats, NSCK_ATS);
}

void iso_rats_say(const iso_rats_t *r, void (*say)(void *ctx, const char *s), void *ctx)
{
    static const char hex[] = "0123456789ABCDEF";
    char s[40];

    if (r->how == RATS_UNSENT) {
        say(ctx, T("RATS failed: not selected"));
        return;
    }
    if (r->how == RATS_SILENT) {
        say(ctx, T("no ATS"));
        return;
    }
    if (r->how == RATS_BAD) {
        ok_snprintf(s, sizeof s, T("RATS failed: error %02X"), r->errors);
        say(ctx, s);
    }
    for (uint32_t i = 0; i < r->len; i += 8) {
        uint32_t at = (uint32_t)ok_snprintf(s, sizeof s, i ? "   " : T("ATS"));
        for (uint32_t k = i; k < i + 8 && k < r->len; k++) {
            s[at++] = ' ';
            s[at++] = hex[r->ats[k] >> 4];
            s[at++] = hex[r->ats[k] & 15];
        }
        s[at] = 0;
        say(ctx, s);
    }
}

void iso_lock_nsck(const iso_plan_t *plan)
{
    iso_lock_close();
    lock.nsck = plan->uid_len == 7 && !plan->gen1a;
    lock.plan = *plan;
}

void iso_answer_say(const iso_answer_t *a, char *out, size_t size)
{
    if (a->end == FM_DEAD)
        ok_snprintf(out, size, T("reader silent"));
    else if (a->end == FM_TIMEOUT)
        ok_snprintf(out, size, T("no answer"));
    else if (!a->errors && a->len == 1 && !a->bits)
        ok_snprintf(out, size, "%02X", a->data[0]);
    else /* error register, length, bits of the last byte, what there is */
        ok_snprintf(out, size, T("err %02X len %u/%u %02X%02X"), a->errors, a->len, a->bits, a->data[0], a->data[1]);
}

iso_write_t iso_write_nsck(uint32_t reader, uint32_t half, const uint8_t data[4], iso_answer_t *a)
{
    memset(a, 0, sizeof *a);
    if (!lock.nsck || half > 1 || !is_blank(reader) || !selected[reader].nsck)
        return ISO_LOCKED;
    uint8_t tx[6] = {NSCK_WRITE, (uint8_t)(3 + half)};
    fm_io_t io;

    memcpy(tx + 2, data, 4);
    memset(&io, 0, sizeof io);
    io.tx = tx;
    io.tx_len = 6;
    io.tx_crc = io.rx_crc = io.wait = true;
    a->end = (uint8_t)fm_exchange(reader, &io);
    a->errors = io.errors;
    a->len = (uint8_t)io.rx_len;
    a->bits = io.rx_bits;
    memcpy(a->data, io.rx, io.rx_len < sizeof a->data ? io.rx_len : sizeof a->data);
    if (a->end != FM_DONE || io.errors)
        return ISO_SILENT;
    return io.rx_len == 1 && !io.rx_bits && io.rx[0] == NSCK_DONE ? ISO_WRITTEN : ISO_REFUSED;
}

/* what an exchange brought, all of it, the CRC checked here */
static void raw_exchange(uint32_t reader, fm_io_t *io, iso_raw_t *a)
{
    a->end = (uint8_t)fm_exchange(reader, io);
    a->errors = io->errors;
    a->len = (uint8_t)io->rx_len;
    a->bits = io->rx_bits;
    memcpy(a->data, io->rx, io->rx_len < sizeof a->data ? io->rx_len : sizeof a->data);
    if (a->end == FM_DONE && io->rx_len > 2 && !io->rx_bits) {
        uint16_t sum = iso_crc_a(io->rx, io->rx_len - 2);
        a->crc = io->rx[io->rx_len - 2] == (uint8_t)sum && io->rx[io->rx_len - 1] == sum >> 8 ? 1 : 2;
    }
}

static bool nsck_may_send(const uint8_t *tx, uint32_t len, bool ok)
{
    /* what the NSCK work needs, nsck.md section 9; anything else may write or count */
    static const uint8_t may[] = {0x30 /* READ */, NSCK_READ, NSCK_WRITE, NT_VERSION, NT_RATS};

    if (!len || !memchr(may, tx[0], sizeof may))
        return false;
    if (tx[0] != NSCK_WRITE)
        return true;
    if (len >= 2 && tx[1] > NSCK_LAST_PAGE) /* nothing above the frame's pages */
        return false;
    return ok;
}

bool iso_frame_nsck(uint32_t reader, const uint8_t *tx, uint32_t len, bool crc, bool ok, iso_raw_t *a)
{
    fm_io_t io;

    memset(a, 0, sizeof *a);
    if (!lock.nsck || !is_blank(reader) || !selected[reader].nsck || !nsck_may_send(tx, len, ok))
        return false;
    memset(&io, 0, sizeof io);
    io.tx = tx;
    io.tx_len = len;
    io.tx_crc = crc;
    io.wait = true; /* the answer's CRC is checked here, to show all of it */
    raw_exchange(reader, &io, a);
    return true;
}
