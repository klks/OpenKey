/* SPDX-License-Identifier: MIT */
#include "fake_freq_hw.h"

#include "fake_plat.h"
#include "fake_rf.h"
#include "freq_hw.h"

uint32_t fake_freq_hz, fake_freq_jitter, fake_freq_on_ms, fake_freq_off_ms, fake_freq_level[6], fake_freq_violations, fake_freq_pauses,
    fake_freq_captures;
uint32_t fake_freq_pattern[6][6], fake_freq_kicks;
int32_t fake_freq_moved[64];
bool fake_freq_noise, fake_freq_u8 = true, fake_freq_deaf[6];

static bool adc;
static bool opened, capturing, was_on;
static uint32_t setting, started, rnd_state = 1;
static uint16_t *to;

static uint32_t rnd(void)
{
    rnd_state = rnd_state * 1103515245u + 12345u;
    return rnd_state >> 16;
}

static uint32_t carried;

uint32_t fake_freq_total(void)
{
    return carried + fake_freq_violations;
}

void fake_freq_reset(void)
{
    carried = fake_freq_total();
    static const uint32_t level[6] = {480, 300, 200, 150, 120, 100};

    fake_freq_hz = fake_freq_jitter = fake_freq_on_ms = fake_freq_off_ms = fake_freq_violations = 0;
    fake_freq_noise = false;
    fake_freq_u8 = true;
    fake_freq_pauses = fake_freq_captures = fake_freq_kicks = 0;
    for (int i = 0; i < 64; i++)
        fake_freq_moved[i] = 0;
    for (int i = 0; i < 6; i++) {
        fake_freq_level[i] = level[i];
        fake_freq_deaf[i] = false;
        for (int j = 0; j < 6; j++)
            fake_freq_pattern[i][j] = 0;
    }
    opened = capturing = adc = false;
    setting = 0;
}

bool fake_freq_idle(void)
{
    return !opened && !capturing && !adc;
}

static bool field(void)
{
    if (!fake_freq_hz && !fake_freq_noise)
        return false;
    return !fake_freq_off_ms || fake_now % (fake_freq_on_ms + fake_freq_off_ms) < fake_freq_on_ms;
}

/* never a transmitter while it listens */
static void listen_only(void)
{
    fake_freq_violations += !opened || fake_lf_khz() != 0 || fake_tx_on();
}

void freq_hw_open(void)
{
    fake_freq_violations += opened;
    opened = true;
    listen_only();
}

void freq_hw_close(void)
{
    fake_freq_violations += !opened || capturing;
    opened = false;
}

void freq_hw_tune(uint32_t s)
{
    listen_only();
    fake_freq_violations += s >= 6 || capturing;
    setting = s;
}

void freq_hw_adc(bool on)
{
    fake_freq_violations += adc == on;
    adc = on;
}

uint32_t freq_hw_level(void)
{
    if (adc) /* measuring under the own carrier */
        return fake_freq_level[0];
    listen_only();
    return field() ? fake_freq_level[setting] : 20;
}

bool freq_hw_u8_low(void)
{
    listen_only();
    return fake_freq_u8; /* low with no field, toggling with one */
}

void freq_hw_capture_start(uint16_t at[64])
{
    listen_only();
    fake_freq_violations += capturing;
    capturing = true;
    fake_freq_captures++;
    to = at;
    started = fake_now;
    was_on = field();
}

bool freq_hw_capture_done(void)
{
    listen_only();
    if (!capturing || !fake_freq_u8 || !field() || fake_freq_deaf[setting] || fake_now - started < 1)
        return false;
    double period = fake_freq_noise ? 700.0 : 84e6 / fake_freq_hz;
    int32_t kick[64] = {0};
    if (fake_freq_kicks && rnd() % 2) {
        for (uint32_t k = 1 + rnd() % fake_freq_kicks; k; k--)
            kick[rnd() % 64] = rnd() % 2 ? 3 : -3;
    }
    double t = 65000.0; /* wraps soon */
    const uint32_t *pattern = fake_freq_pattern[setting];
    for (uint32_t i = 0, p = 0; i < 64; i++) {
        double e = t + i * period;
        if (pattern[0]) {
            e = t;
            t += pattern[p];
            p = p + 1 < 6 && pattern[p + 1] ? p + 1 : 0;
        }
        if (fake_freq_jitter)
            e += period * ((int32_t)(rnd() % (2 * fake_freq_jitter + 1)) - (int32_t)fake_freq_jitter) / 1000.0;
        if (fake_freq_noise)
            e += rnd() % 600;
        e += fake_freq_moved[i] + kick[i];
        if ((!was_on || fake_freq_pauses) && i >= 20)
            e += 30000; /* a pause in between */
        to[i] = (uint16_t)(uint32_t)(e + 0.5);
    }
    if (fake_freq_pauses)
        fake_freq_pauses--;
    return true;
}

void freq_hw_capture_stop(void)
{
    capturing = false;
}
