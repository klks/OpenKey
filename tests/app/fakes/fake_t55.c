/* SPDX-License-Identifier: MIT */
/* The T5577 and ID82 of fake_rf.c: commands and what they do. */
#include "fake_rf_int.h"

/* a T5577 has programmed, if the field was there long enough */
void programmed(void)
{
    if (!lf.program.waiting || now_us() < lf.program.at)
        return;
    lf.program.waiting = false;
    fake_tag.page0[lf.program.block] = lf.program.data;
    if (lf.program.block == 7)
        fake_tag.password = lf.program.data;
    if (!lf.program.block) {
        uint32_t rate = lf.program.data >> 18 & 7; /* of Manchester */
        fake_tag.periods = rate == 5 ? 64 : rate == 4 ? 50 : rate == 3 ? 40 : rate == 2 ? 32 : 16;
    }
}

/* an EM4100 frame in blocks 1 and 2 is heard as one; else the tag sends its words */
static void regular_again(uint64_t from)
{
    regular();
    lf.half = (uint64_t)fake_tag.periods * 500000u / lf.khz;
    lf.zero = from;
    lf.pos = fake_tag.start_half;
    lf.level = false;
    lf.last_at = from;
    coded_start();
    next_edge();
}

/* a T5577 in the place of the tag asked for: it takes no notice and sends on */
uint32_t t55_stream(uint16_t *e, uint32_t most, uint32_t until_us)
{
    uint32_t half = fake_tag.periods * 4u, n = 0, last = 0;
    bool level = false;

    regular();
    for (uint32_t i = 0; lf.n && n < most && 140u + i * half < until_us; i++) {
        uint32_t k = i / 2 % (lf.n * 32);
        bool next = (lf.words[k / 32] >> (31 - k % 32) & 1) != (i & 1);
        if (next != level) {
            uint32_t at = 140u + i * half;
            level = next;
            e[n++] = (uint16_t)((at - last) | (level ? LF_HIGH : 0));
            last = at;
        }
    }
    return n;
}

static lf_timing_t at_times; /* of the command going out */

/* the frame as the chip decodes it, with the limits of the data sheet, in periods of 8 us */
static uint32_t decode(const t55_frame_t *frame, uint8_t bit[T55_BITS_MAX])
{
    uint32_t n = 0, khz = lf.khz, lead = at_times.lead * khz / 1000u;
    uint32_t most = khz == 500 ? 23 : 20; /* the spec's first try at 500 */

    if (lead < 8 || lead > 50)
        violation("first gap");
    for (uint32_t i = 1; i + 1 < t55_segments(frame) && n < T55_BITS_MAX; i += 2) {
        uint32_t on = lf_segment_us(frame, &at_times, i) * khz / 1000u;
        uint32_t gap = lf_segment_us(frame, &at_times, i + 1) * khz / 1000u;
        if (gap < 8 || gap > most)
            violation("gap");
        if (on >= 16 && on <= 32)
            bit[n++] = 0;
        else if (on >= 48 && on <= 64)
            bit[n++] = 1;
        else
            violation("a carrier that is neither 0 nor 1");
    }
    return n;
}

static uint32_t number(const uint8_t *bit, uint32_t n)
{
    uint32_t v = 0;

    for (uint32_t i = 0; i < n; i++)
        v = v << 1 | bit[i];
    return v;
}

static bool password_on(void)
{
    return fake_tag.t55_password || (fake_tag.page0[0] & 0x10);
}

/* what a command of 6, 38 or 70 bits does to the tag */
static void command(const t55_frame_t *frame)
{
    uint8_t bit[T55_BITS_MAX];
    uint32_t n = decode(frame, bit);
    uint64_t end = now_us();

    for (uint32_t i = 0; i < t55_segments(frame); i++)
        end += lf_segment_us(frame, &at_times, i);
    programmed();
    fake_lf_commands++;
    lf.busy_until = end;
    lf.last_at = end; /* edges are timed from the end of the command */
    if (fake_tag.gone_after && fake_lf_commands >= fake_tag.gone_after)
        fake_tag.present = false;
    uint32_t at_khz = fake_tag.writes_at ? fake_tag.writes_at : 125;
    bool hears = fake_tag.present && lf.khz == at_khz && fake_tag.t55 && fake_lf_commands != fake_tag.miss;
    hears = hears && (at_khz != 125 || fake_tag.at125);

    if (n == 6) {
        uint32_t page = bit[1], block = number(bit + 3, 3);
        if (!bit[0] || bit[2] || (page && block != 1 && block != 2))
            violation("not a read: a write or a lock bit");
        if (!fake_tag.present || !fake_tag.at125) {
            lf.next_at = fake_tag.noise_only ? end + 100 : UINT64_MAX;
        } else if (hears && !password_on() && !fake_tag.t55_deaf) {
            lf.n = 1;
            lf.mark = fake_tag.page0[0] & 8 ? 8 : 0;
            lf.words[0] = page ? fake_tag.page1[block] : fake_tag.page0[block];
            lf.zero = end + (fake_tag.answer_us ? fake_tag.answer_us : 137 * 8);
            lf.pos = fake_tag.start_half;
            lf.pulse = 0;
            lf.level = false;
            coded_start();
            next_edge();
        } else {
            regular_again(end);
        }
        return;
    }
    if (n != 38 && n != 70) {
        violation("a command of a wrong length");
        return;
    }
    fake_lf_writes++;
    lf.safe_at = end + 5700;
    if (!fake_may_write)
        violation("a write that is not allowed");
    bool has_password = n == 70;
    uint32_t at = has_password ? 34 : 2;
    uint32_t data = number(bit + at + 1, 32), block = number(bit + at + 33, 3);
    if (fake_t55_logged < FAKE_T55_LOG)
        fake_t55_log[fake_t55_logged++] = (fake_t55_frame_t){has_password, block, data};
    if (!bit[0] || bit[1])
        violation("page 1 or no write");
    if (bit[at])
        violation("a lock bit");
    if (block > (fake_tag.last_block ? fake_tag.last_block : 4u))
        violation("a block that is never written");
    /* a chip without password ignores the long form, one with it the short one */
    if (hears && !fake_tag.t55_deaf && has_password == password_on() &&
        (!has_password || number(bit + 2, 32) == fake_tag.password)) {
        lf.program.waiting = true;
        lf.program.at = end + 5700;
        lf.program.block = block;
        lf.program.data = data;
    }
    if (!fake_tag.present || (lf.khz == 125 && !fake_tag.at125))
        lf.next_at = UINT64_MAX;
    else
        regular_again(end + 6000);
}

static void t55_times(void)
{
    at_times = (lf_timing_t){T55_START_GAP_US, T55_GAP_US, T55_ZERO_US, T55_ONE_US};
}

/* the chip sends blocks 0 and 1, if they make an EM4100 frame; else something else */
static void id82_sends(void)
{
    uint64_t f = (uint64_t)fake_tag.id82_word[0] << 32 | fake_tag.id82_word[1];
    uint8_t id[5];

    if (em4100_frame_ok(f)) {
        for (uint32_t i = 0; i < 10; i++) {
            uint8_t nibble = (uint8_t)(f >> (51 - 5 * i) & 15);
            id[i / 2] = (uint8_t)(i & 1 ? id[i / 2] | nibble : nibble << 4);
        }
        memcpy(fake_tag.id, id, 5);
        fake_tag.other = 0;
    } else {
        fake_tag.other = 2;
    }
}

bool plat_lf_id82(id82_op_t op)
{
    lf_frame_t f;
    uint8_t bytes[14] = {0};
    static const lf_timing_t t = {ID82_BREAK_US, ID82_BREAK_US, ID82_ZERO_US, ID82_ONE_US};

    if (!id82_frame(op, &f))
        return false;
    if (!lf.on || lf.khz != 125 || now_us() < lf.busy_until) {
        violation("a command without the 125 kHz carrier");
        return false;
    }
    if (op <= ID82_LOGIN_1 && now_us() < lf.on_at + ID82_WARM_US)
        spend((uint32_t)(lf.on_at + ID82_WARM_US - now_us()));
    if (op <= ID82_LOGIN_1 && now_us() > lf.on_at + 4500)
        violation("a login too late");
    if (!fake_may_write)
        violation("a write that is not allowed");
    if (fake_tag.present && fake_tag.t55 && !fake_tag.t55_password && !fake_tag.t55_deaf && !fake_tag.writes_at)
        violation("an ID82 frame to a T5577 that answers");
    fake_id82_frames++;

    uint64_t end = now_us();
    for (uint32_t i = 0; i < lf_segments(&f); i++)
        end += lf_segment_us(&f, &t, i);
    if (f.n < 2 || lf_segment_us(&f, &t, 0) != 62 || lf_segment_us(&f, &t, 1) != 103 || lf_segment_us(&f, &t, 3) != 233)
        violation("the start of an ID82 frame");
    uint32_t n = f.n - 2u;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t us = lf_segment_us(&f, &t, 2 * (i + 2) + 1);
        if (us != 103 && us != 183)
            violation("a symbol that is neither 0 nor 1");
        bytes[i / 8] |= (uint8_t)((us == 183) << (7 - i % 8));
    }
    uint32_t crc = 0;
    for (uint32_t i = n - 16; i < n; i++)
        crc = crc << 1 | (bytes[i / 8] >> (7 - i % 8) & 1u);
    if (crc != id82_crc(bytes, n - 16))
        violation("CRC");
    lf.busy_until = end;
    lf.safe_at = end + 5800;
    lf.last_at = end;

    bool hears = fake_tag.present && fake_tag.id82;
    if (n == 107) {
        uint32_t pw = 0;
        for (uint32_t i = 59; i < 91; i++)
            pw = pw << 1 | (bytes[i / 8] >> (7 - i % 8) & 1u);
        id82_open = hears && pw == fake_tag.id82_password;
    } else if (n == 67) {
        uint32_t block = 0, data = 0;
        for (uint32_t i = 0; i < 8; i++) /* lowest bit first */
            block |= (bytes[(11 + i) / 8] >> (7 - (11 + i) % 8) & 1u) << i;
        for (uint32_t i = 19; i < 51; i++)
            data = data << 1 | (bytes[i / 8] >> (7 - i % 8) & 1u);
        if (block != 0 && block != 1 && block != 0xFF)
            violation("a block that is never written");
        if (id82_open && hears) {
            if (block < 2) {
                fake_tag.id82_word[block] = data;
                id82_sends();
            } else {
                fake_tag.id82_config = data;
            }
        }
    } else {
        violation("a frame of a wrong length");
    }
    if (fake_tag.present)
        regular_again(end);
    else
        lf.next_at = UINT64_MAX;
    return true;
}

bool plat_lf_read(uint32_t page, uint32_t block)
{
    t55_frame_t frame;

    if (!t55_read_frame(page, block, &frame))
        return false;
    if (!lf.on || lf.khz != 125 || now_us() < lf.busy_until) {
        violation("a command without the 125 kHz carrier");
        return false;
    }
    t55_times();
    command(&frame);
    return true;
}

bool plat_lf_write(uint32_t block, uint32_t data, const uint32_t *password)
{
    t55_frame_t frame;

    if (!t55_write_frame(block, data, password, &frame))
        return false;
    if (!lf.on || lf.khz != 125 || now_us() < lf.busy_until) {
        violation("a command without the 125 kHz carrier");
        return false;
    }
    t55_times();
    command(&frame);
    return true;
}

bool plat_lf_busy(void)
{
    spend(20);
    return lf.on && now_us() < lf.busy_until;
}

uint32_t plat_lf_edges(uint16_t *to, uint32_t most)
{
    uint32_t n = 0;

    spend(20);
    programmed();
    while (lf.on && n < most && lf.next_at <= now_us()) {
        uint64_t us = lf.next_at - lf.last_at;
        lf.last_at = lf.next_at;
        to[n++] = (uint16_t)((us > 0x7FFF ? 0x7FFF : us) | (lf.level ? LF_HIGH : 0));
        next_edge();
    }
    return n;
}
