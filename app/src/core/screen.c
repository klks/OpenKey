/* SPDX-License-Identifier: MIT */
#include "screen.h"

#include <string.h>

#include "battery.h"
#include "settings.h"

static struct {
    uint32_t last, sampled, type;
    bool dim, off, offered, started;
    uint16_t mv[BATTERY_MEAN];
    uint32_t count, at;
} s;

void screen_init(uint32_t now)
{
    memset(&s, 0, sizeof s);
    s.last = now;
}

bool screen_touch(uint32_t now)
{
    bool was = s.dim;

    s.last = now;
    s.dim = s.off = s.offered = false;
    return was;
}

void screen_wake(void)
{
    s.dim = false;
}

static bool passed(uint32_t now, uint32_t seconds)
{
    return seconds && (int32_t)(now - s.last) >= (int32_t)(seconds * 1000u);
}

static void restart_mean(void)
{
    s.count = s.at = 0;
    s.started = false;
}

static void battery(const screen_in_t *in)
{
    if (in->type != s.type) {
        s.type = in->type;
        restart_mean();
    }
    if (in->usb) {
        restart_mean();
        return;
    }
    if (s.started && (uint32_t)(in->now - s.sampled) < BATTERY_SAMPLE_MS)
        return;
    s.started = true;
    s.sampled = in->now;
    uint32_t mv = in->battery_mv();
    if (mv < BATTERY_WRONG_MV) { /* also no reading */
        s.count = s.at = 0;
        return;
    }
    s.mv[s.at] = (uint16_t)mv;
    s.at = (s.at + 1) % BATTERY_MEAN;
    if (s.count < BATTERY_MEAN)
        s.count++;
}

void screen_step(const screen_in_t *in)
{
    battery(in);
    /* nobody has chosen, and more than a LiPo gives: 4 AA cells */
    if (!settings_battery_chosen() && screen_battery_mv() > battery_types[0].most_mv)
        settings_set(SET_BATTERY, 1, in->now);
    if (in->usb || in->busy) {
        screen_touch(in->now); /* the times start when this is over */
        return;
    }
    if (passed(in->now, in->dim_s))
        s.dim = true;
    if (passed(in->now, in->off_s))
        s.off = true;
}

bool screen_dim(void)
{
    return s.dim;
}

uint32_t screen_percent(uint32_t brightness)
{
    return s.dim && brightness > SCREEN_DIM_PERCENT ? SCREEN_DIM_PERCENT : brightness;
}

bool screen_take_off(void)
{
    if (!s.off || s.offered)
        return false;
    s.offered = true;
    return true;
}

uint32_t screen_battery_mv(void)
{
    uint32_t sum = 0;

    if (s.count < BATTERY_MEAN)
        return 0;
    for (uint32_t i = 0; i < BATTERY_MEAN; i++)
        sum += s.mv[i];
    return sum / BATTERY_MEAN;
}

battery_t screen_battery(void)
{
    uint32_t mv = screen_battery_mv();

    if (!mv)
        return BATTERY_OK;
    return mv < battery_types[s.type].empty_mv ? BATTERY_EMPTY
           : mv < battery_types[s.type].low_mv ? BATTERY_LOW : BATTERY_OK;
}

bool screen_battery_odd(void)
{
    uint32_t most = battery_types[s.type].most_mv;

    return most && screen_battery_mv() > most;
}
