/* SPDX-License-Identifier: MIT */
#include "id82.h"

#include <string.h>

#define LOGIN_FLAGS   0x05u /* 00101 */
#define LOGIN_COMMAND 0x05u /* 000101 */
#define WRITE_FLAGS   0x04u /* 00100 */
#define WRITE_COMMAND 0x0Au /* 001010 */

/* never a password block: there is no number for it here */
static const uint8_t block_bits[3] = {0x00, 0x80, 0xFF}; /* 0, 1, FF: as sent */
static const uint32_t passwords[ID82_PASSWORDS] = {0x00000000u, 0x9AC4999Cu};

static struct {
    bool open;
    uint32_t w[2];
} lock;

uint16_t id82_crc(const uint8_t *bytes, uint32_t bits)
{
    uint16_t crc = 0;

    for (uint32_t i = 0; i < bits; i++) {
        uint32_t top = (crc >> 15 ^ bytes[i / 8] >> (7 - i % 8)) & 1u;
        crc = (uint16_t)(crc << 1);
        if (top)
            crc ^= 0x1021u;
    }
    return crc;
}

void id82_lock_open(uint32_t w0, uint32_t w1)
{
    lock.open = true;
    lock.w[0] = w0;
    lock.w[1] = w1;
}

void id82_lock_close(void)
{
    memset(&lock, 0, sizeof lock);
}

typedef struct {
    uint8_t bytes[14]; /* the first bit in bit 7 */
    uint32_t n;
} bits_t;

static void put(bits_t *b, uint32_t v, uint32_t n)
{
    while (n--) {
        if (v >> n & 1)
            b->bytes[b->n / 8] |= (uint8_t)(0x80u >> (b->n % 8));
        b->n++;
    }
}

bool id82_frame(id82_op_t op, lf_frame_t *f)
{
    bits_t b;

    if (!lock.open || (uint32_t)op > ID82_SETTING)
        return false;
    memset(&b, 0, sizeof b);
    if (op <= ID82_LOGIN_1) {
        put(&b, LOGIN_FLAGS, 5);
        put(&b, LOGIN_COMMAND, 6);
        put(&b, 0, 24); /* the UID: zeros */
        put(&b, 0, 24);
        put(&b, passwords[op - ID82_LOGIN_0], 32);
    } else {
        uint32_t i = (uint32_t)(op - ID82_BLOCK_0);
        put(&b, WRITE_FLAGS, 5);
        put(&b, WRITE_COMMAND, 6);
        put(&b, block_bits[i], 8);
        put(&b, i < 2 ? lock.w[i] : ID82_CONFIG, 32);
    }
    put(&b, id82_crc(b.bytes, b.n), 16);

    /* symbol 0, the code violation, then the bits */
    memset(f, 0, sizeof *f);
    f->mark_us = ID82_VIOLATION_US;
    lf_put_bits(f, 0, 2);
    for (uint32_t i = 0; i < b.n; i++)
        lf_put_bits(f, b.bytes[i / 8] >> (7 - i % 8) & 1u, 1);
    return true;
}
