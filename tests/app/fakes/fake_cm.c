/* SPDX-License-Identifier: MIT */
#include "fake_cm.h"

#include <string.h>

#include "fake_rf_int.h"
#include "iso14443a.h"

#define FRAMES 64u

bool fake_card_mode, fake_cm_stuck, fake_cm_strict;
fake_cm_sent_t fake_cm_sent[FAKE_CM_SENT];
uint32_t fake_cm_sent_n, fake_cm_lost, fake_cm_ticks, fake_cm_ready_reads;
uint32_t fake_cm_late_each, fake_cm_late_us, fake_cm_tick_worst;
uint8_t fake_cm_air[FAKE_CM_AIR];
void (*fake_cm_reader)(const fake_cm_sent_t *answer);

static struct {
    uint64_t at;
    uint8_t data[66], n, bits;
    bool felica, good;
    uint32_t parity;
} frame[FRAMES];
static uint32_t frames, done;
static uint8_t ext[64], ext_sel;
static bool sending;
static bool streaming; /* a byte at a time leaves the FIFO, at send_end the next */
static bool felica_out, closing; /* the answer is at 212 kbit/s; its last byte is out, the CRC follows */
static bool drained;   /* the Transmit ended by itself; nothing told the chip what next */
static uint64_t send_end, heard_end;
static fake_cm_sent_t last;

static struct {
    void (*tick)(void);
    uint32_t every;
    uint64_t next;
    bool on;
} irq;

void fake_cm_reset(void)
{
    fake_card_mode = fake_cm_stuck = fake_cm_strict = false;
    fake_cm_sent_n = fake_cm_lost = fake_cm_ticks = fake_cm_ready_reads = 0;
    fake_cm_reader = NULL;
    frames = done = 0;
    memset(ext, 0, sizeof ext);
    ext_sel = 0;
    sending = streaming = drained = felica_out = closing = false;
    fake_cm_late_each = fake_cm_late_us = fake_cm_tick_worst = 0;
    heard_end = 0;
    irq.on = false;
}

void fake_cm_frame(uint64_t at_us, const uint8_t *data, uint32_t n, uint8_t bits, bool crc)
{
    if (frames >= FRAMES) { /* the oldest delivered ones make room */
        memmove(frame, frame + done, (frames - done) * sizeof frame[0]);
        frames -= done;
        done = 0;
    }
    if (frames >= FRAMES)
        return;
    memcpy(frame[frames].data, data, n);
    if (crc) {
        uint16_t sum = iso_crc_a(data, n);
        frame[frames].data[n++] = (uint8_t)sum;
        frame[frames].data[n++] = (uint8_t)(sum >> 8);
    }
    frame[frames].n = (uint8_t)n;
    frame[frames].bits = bits;
    frame[frames].at = at_us;
    frame[frames].felica = false;
    frame[frames].parity = 0;
    for (uint32_t i = 0; i < n && i < 32; i++)
        frame[frames].parity |= odd_parity8(frame[frames].data[i]) << i;
    frames++;
}

void fake_cm_parity(uint64_t at_us, const uint8_t *data, uint32_t n, uint32_t parity)
{
    uint32_t before = frames - done;

    fake_cm_frame(at_us, data, n, 0, false);
    if (frames - done > before)
        frame[frames - 1].parity = parity;
}

void fake_cm_felica(uint64_t at_us, const uint8_t *data, uint32_t n, bool good)
{
    uint32_t before = frames - done;

    fake_cm_frame(at_us, data, n, 0, false);
    if (frames - done > before) {
        frame[frames - 1].felica = true;
        frame[frames - 1].good = good;
    }
}

void fake_cm_drop(void)
{
    frames = done = 0;
}

/* at 212 kbit/s, after so many bytes */
static uint64_t felica_end(uint32_t bytes)
{
    return last.us + bytes * 8u * 472u / 100u;
}

static void advance(void)
{
    chip_t *c = &chip[0];

    for (bool more = true; more;) {
        more = false;
        uint64_t now = now_us();
        if (sending && streaming && now >= send_end && c->level) {
            if (last.n < FAKE_CM_AIR)
                fake_cm_air[last.n] = c->fifo[0];
            if (last.n < sizeof last.data)
                last.data[last.n] = c->fifo[0];
            last.n++;
            memmove(c->fifo, c->fifo + 1, --c->level);
            if (felica_out)
                send_end = felica_end(8u + last.n);
            else
                send_end += !c->level && last.bits ? last.bits * 9u + 1u : last.raw ? 75u : 85u;
            more = true;
            continue;
        }
        if (sending && felica_out && !closing && now >= send_end) {
            closing = true;
            send_end = felica_end(8u + last.n + (last.tx_mode & 0x80 ? 2u : 0));
            more = true;
            continue;
        }
        if (sending && now >= send_end) {
            sending = streaming = false;
            drained = true;
            last.ends = send_end;
            if (fake_cm_sent_n <= FAKE_CM_SENT)
                fake_cm_sent[fake_cm_sent_n - 1] = last;
            c->reg[1] &= 0xF0;
            if (fake_cm_reader)
                fake_cm_reader(&last);
            more = true;
        }
        for (; done < frames && frame[done].at <= now; done++, more = true) {
            uint32_t n = frame[done].n;
            if (!c->npd || (c->reg[1] & 0x0F) != 0x08) {
                fake_cm_lost++;
                continue;
            }
            bool felica = (c->reg[0x13] & 0x73) == 0x12;
            if (felica != frame[done].felica) { /* the other framing: not even noticed */
                fake_cm_lost++;
                continue;
            }
            if (felica) {
                bool check = c->reg[0x13] & 0x80;
                c->reg[0x06] = (uint8_t)(0x08 | (check && !frame[done].good ? 0x04 : 0) |
                                         (n > sizeof c->fifo ? 0x10 : 0));
                for (uint32_t i = 0; i < n && c->level < sizeof c->fifo; i++)
                    c->fifo[c->level++] = frame[done].data[i];
                c->reg[1] &= 0xF0;
                heard_end = frame[done].at;
                continue;
            }
            bool crc = c->reg[0x13] & 0x80;
            c->reg[0x06] = 0;
            if (fake_cm_strict && crc && n < 3) {
                c->reg[0x06] = 0x04;
                n = 0;
            }
            if (crc && n >= 3) {
                if (!iso_crc_ok(frame[done].data, n))
                    c->reg[0x06] = 0x04;
                n -= 2;
            }
            uint8_t bits = frame[done].bits;
            if ((c->reg[0x1D] & 0x10) && !bits && n <= 32) { /* 9 bits a byte */
                uint8_t packed[36] = {0};
                for (uint32_t i = 0; i < 9 * n; i++) {
                    uint32_t bit = i % 9 == 8 ? frame[done].parity >> (i / 9) & 1u : frame[done].data[i / 9] >> (i % 9) & 1u;
                    packed[i / 8] |= (uint8_t)(bit << (i % 8));
                }
                bits = (uint8_t)(9 * n % 8);
                n = (9 * n + 7) / 8;
                for (uint32_t i = 0; i < n && c->level < sizeof c->fifo; i++)
                    c->fifo[c->level++] = packed[i];
            } else {
                for (uint32_t i = 0; i < n && c->level < sizeof c->fifo; i++) {
                    if (!bits && i < 32 && odd_parity8(frame[done].data[i]) != (frame[done].parity >> i & 1u))
                        c->reg[0x06] |= 0x02;
                    c->fifo[c->level++] = frame[done].data[i];
                }
            }
            c->reg[0x0C] = (uint8_t)((c->reg[0x0C] & ~7u) | bits);
            c->reg[1] &= 0xF0;
            heard_end = frame[done].at;
        }
    }
}

static void transmit(void)
{
    chip_t *c = &chip[0];
    fake_cm_sent_t *s = &last;
    bool felica = (c->reg[0x12] & 0x70) == 0x10;

    memset(s, 0, sizeof *s);
    s->n = (uint16_t)(c->level < sizeof s->data ? c->level : sizeof s->data);
    memcpy(s->data, c->fifo, s->n);
    s->bits = c->reg[0x0D] & 7;
    s->raw = c->reg[0x1D] & 0x10;
    s->tx_mode = c->reg[0x12];
    s->rx_mode = c->reg[0x13];
    s->rf_cfg = c->reg[0x26];
    s->control = c->reg[0x0C];
    s->us = now_us();
    s->after_us = (uint32_t)(s->us - heard_end);
    /* 106 kbit/s: the frame delay and 9 bits a byte; FeliCa at 212: preamble, sync and CRC, 8 bits a byte */
    s->ends = s->us + (felica ? (c->level + (c->reg[0x12] & 0x80 ? 10u : 8u)) * 8u * 472u / 100u : 86u + c->level * 85u);
    if (fake_cm_sent_n < FAKE_CM_SENT)
        fake_cm_sent[fake_cm_sent_n] = *s;
    fake_cm_sent_n++;
    if (c->reg[0x14] & 3)
        violation("card mode with the own field on");
    if ((c->reg[0x12] & 0xF0) == 0x80)
        violation("the chip's CRC at 106 kbit/s");
    sending = !fake_cm_stuck;
    streaming = sending;
    felica_out = felica;
    closing = false;
    send_end = s->ends;
    if (streaming) {
        send_end = felica ? felica_end(8) : s->us + 86u;
        s->n = 0;
    } else {
        c->level = 0;
    }
}

bool fake_cm_write(uint8_t reg, uint8_t v)
{
    chip_t *c = &chip[0];

    advance();
    if (reg == 0x0F) {
        if ((v & 0xC0) == 0xC0)
            ext[ext_sel] = v & 0x3F;
        else
            ext_sel = v & 0x3F;
        return true;
    }
    if (reg == 0x09 && (drained || (sending && closing)))
        violation("the FIFO ran empty during an answer");
    if (reg == 0x09 && c->level >= sizeof c->fifo)
        violation("the FIFO is full");
    if (reg == 0x0A || reg == 0x01)
        drained = false;
    if (reg != 0x01)
        return false;
    sending = streaming = false;
    switch (v & 0x0F) {
    case 0x0F:
        memset(ext, 0, sizeof ext);
        return false; /* the soft reset of fake_rf.c */
    case 0x04:
        c->reg[1] = v;
        transmit();
        return true;
    case 0x08:
    case 0x00:
        c->reg[1] = v;
        return true;
    default:
        return false;
    }
}

bool fake_cm_read(uint8_t reg, uint8_t *v)
{
    advance();
    if (reg == 0x0F) {
        fake_cm_ready_reads++;
        *v = (uint8_t)(ext[ext_sel] | 0x02);
        return true;
    }
    if (reg == 0x37) {
        *v = 0x88;
        return true;
    }
    if (reg == 0x07) {
        *v = (chip[0].reg[0x26] & 0x0F) < 7 ? 0xA5 : 0xA1; /* by RFLevel alone */
        return true;
    }
    return false;
}

void plat_hf_tick_start(uint32_t us, void (*tick)(void))
{
    plat_lf_off();
    if (!chip[0].npd || chip[1].npd || (chip[0].reg[0x14] & 3))
        violation("acting as a card without reader 1 alone and its field off");
    irq.tick = tick;
    irq.every = us;
    irq.next = now_us() + us;
    irq.on = true;
}

uint16_t plat_hf_us(void)
{
    return (uint16_t)now_us();
}

void fake_cm_off(void)
{
    irq.on = false;
}

bool fake_cm_sending(void)
{
    return sending;
}

bool fake_cm_ticking(void)
{
    return irq.on;
}

uint32_t fake_cm_every(void)
{
    return irq.every;
}

void fake_cm_run(uint32_t us)
{
    uint64_t end = now_us() + us;

    while (irq.on && irq.next <= end) {
        if (now_us() < irq.next)
            spend((uint32_t)(irq.next - now_us()));
        if (fake_card_mode)
            advance();
        uint64_t from = now_us();
        irq.tick();
        if (now_us() - from > fake_cm_tick_worst)
            fake_cm_tick_worst = (uint32_t)(now_us() - from);
        fake_cm_ticks++;
        irq.next += irq.every;
        if (fake_cm_late_each && !(fake_cm_ticks % fake_cm_late_each))
            irq.next += fake_cm_late_us;
        if (irq.next < now_us()) /* a late interrupt comes at once */
            irq.next = now_us();
    }
    if (now_us() < end)
        spend((uint32_t)(end - now_us()));
    if (fake_card_mode)
        advance();
}
