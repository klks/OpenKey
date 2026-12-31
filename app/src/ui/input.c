/* SPDX-License-Identifier: MIT */
#include "input.h"

#include <string.h>

#define QUEUE 16u
#define POWER_BIT (1u << K_POWER)

static uint32_t stable, previous, virtual_keys, down, until[K_COUNT], power_since, repeat_at;
static bool repeat;
static bool power_ignored, off_sent;
static uint8_t queue[QUEUE];
static uint32_t head, tail;

static const char *const names[K_COUNT] = {
#define KEY_NAME(name) #name,
    KEY_TABLE(KEY_NAME)
#undef KEY_NAME
};

void input_init(uint32_t raw)
{
    stable = previous = raw;
    down = raw;
    virtual_keys = 0;
    power_ignored = raw & POWER_BIT;
    off_sent = false;
    repeat = false;
    head = tail = 0;
}

static void push(ok_key_t k)
{
    if (head - tail < QUEUE)
        queue[head++ % QUEUE] = (uint8_t)k;
}

void input_step(uint32_t now)
{
    for (uint32_t k = 0; k < K_COUNT; k++) {
        if ((virtual_keys & (1u << k)) && (int32_t)(now - until[k]) >= 0)
            virtual_keys &= ~(1u << k);
    }
    uint32_t held = stable | virtual_keys;
    uint32_t pressed = held & ~down;
    down = held;
    for (uint32_t k = 0; k < K_COUNT; k++) {
        if (pressed & (1u << k)) {
            push((ok_key_t)k);
            if (k == K_POWER) {
                power_since = now;
                off_sent = false;
            }
            if (k == K_UP || k == K_DOWN)
                repeat_at = now + KEY_REPEAT_AFTER_MS;
        }
    }
    uint32_t moving = held & (1u << K_UP | 1u << K_DOWN);
    if (repeat && moving && (int32_t)(now - repeat_at) >= 0) {
        push(moving & 1u << K_UP ? K_UP : K_DOWN);
        repeat_at = now + KEY_REPEAT_MS;
    }
    if (!(held & POWER_BIT)) {
        power_ignored = false;
    } else if (!power_ignored && !off_sent && (int32_t)(now - power_since) >= (int32_t)KEY_OFF_MS) {
        off_sent = true;
        push(K_HELD_OFF);
    }
}

bool input_held(ok_key_t k)
{
    return down >> k & 1;
}

void input_repeat(bool on)
{
    repeat = on;
}

void input_sample(uint32_t now, uint32_t raw)
{
    /* a bit changes once two samples agree */
    uint32_t moving = raw ^ previous;

    stable = (stable & moving) | (raw & ~moving);
    previous = raw;
    input_step(now);
}

void input_press(ok_key_t k, uint32_t ms, uint32_t now)
{
    if (k >= K_COUNT)
        return;
    if (ms > KEY_MAX_MS)
        ms = KEY_MAX_MS;
    virtual_keys &= ~(1u << k);
    input_step(now); /* released first, so that two presses in a row count twice */
    virtual_keys |= 1u << k;
    until[k] = now + (ms ? ms : 1);
    input_step(now);
}

bool input_next(ok_key_t *k)
{
    if (head == tail)
        return false;
    *k = (ok_key_t)queue[tail++ % QUEUE];
    return true;
}

int input_find(const char *name)
{
    for (int k = 0; k < K_COUNT; k++) {
        const char *a = name, *b = names[k];
        while (*a && *b && (*a | 0x20) == (*b | 0x20))
            a++, b++;
        if (!*a && !*b)
            return k;
    }
    return -1;
}
