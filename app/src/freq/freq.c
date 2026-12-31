/* SPDX-License-Identifier: MIT */
#include "freq.h"

#include <string.h>

#include "app.h"
#include "fm17580.h"
#include "freq_hw.h"
#include "pcraw.h"
#include "plat.h"
#include "sound.h"
#include "text.h"

#define SETTLE_MS     20u
#define LEVELS        10u
#define EDGES         64u
#define PERIODS       (EDGES - 1)
#define EDGES_MS      25u
#define TICKS_HZ      84000000u
#define LEAST_HZ      45000u
#define MOST_HZ       600000u
#define EVERY_MS      200u  /* measurements while one setting is kept */
#define LOST_MS       500u  /* then all settings again */
#define MEAN          5u
#define NEW_HZ        1000u /* this far from the announced value is a new one */

#define READER        0u    /* on the back */
#define LISTEN_MS     150u  /* then the receiver is started again */
#define HF_QUIET_MS   5000u /* a reader heard after this is a new one */

enum { L_TUNE, L_SETTLE, L_LEVEL, L_EDGES, L_WAIT };
enum { H_RESET, H_BOOT, H_LISTEN, H_NONE };

static freq_t v;

static struct {
    uint8_t lf, hf, setting, left, count, best, held, tracking, lf_off, pos;
    uint32_t sum, level, best_level, best_hz, t, started, measured_at, hf_t, hf_at, seen_at;
    uint32_t mean[MEAN], best_at, announced;
    uint16_t edge[EDGES];
} s;

/* frequency of the captured edges, 0 if they do not count */
static uint32_t frequency(void)
{
    /* k edges per period: a setting tuned to a harmonic */
    for (uint32_t k = 1; k <= 5; k++) {
        uint32_t n = PERIODS / k, sum = 0;

        for (uint32_t i = 0; i < n * k; i++)
            sum += (uint16_t)(s.edge[i + 1] - s.edge[i]);
        if (!sum)
            return 0;
        uint32_t i = 0;
        for (; i < n; i++) {
            uint32_t g = 0;
            for (uint32_t j = i * k; j < i * k + k; j++)
                g += (uint16_t)(s.edge[j + 1] - s.edge[j]);
            int64_t off = (int64_t)g * n - sum;
            if ((off < 0 ? -off : off) * 200 > (int64_t)n * 400 + sum) /* 2 ticks + 0.5 % of the mean */
                break;
        }
        if (i < n)
            continue;
        if (k > 1) { /* the positions within a group must differ, else it is jitter */
            uint32_t most = 0, least = UINT32_MAX;
            for (uint32_t j = 0; j < k; j++) {
                uint32_t p = 0;
                for (uint32_t m = j; m < n * k; m += k)
                    p += (uint16_t)(s.edge[m + 1] - s.edge[m]);
                most = p > most ? p : most;
                least = p < least ? p : least;
            }
            if ((uint64_t)(most - least) * 100 * k <= (uint64_t)n * k * 400 + sum) /* 2 x (2 ticks + 0.5 %) */
                continue;
        }
        uint32_t hz = (uint32_t)(((uint64_t)n * TICKS_HZ + sum / 2) / sum);
        return hz >= LEAST_HZ && hz <= MOST_HZ ? hz : 0;
    }
    return 0;
}

static uint32_t apart(uint32_t a, uint32_t b)
{
    return a > b ? a - b : b - a;
}

/* a measurement that counts */
static void take(uint32_t hz, uint32_t level, uint32_t setting, uint32_t at)
{
    if (s.count && (apart(hz, v.hz) * 100 > v.hz || at - s.measured_at >= FREQ_GONE_MS))
        s.count = s.pos = 0;
    s.mean[s.pos] = hz;
    s.pos = (uint8_t)((s.pos + 1) % MEAN);
    if (s.count < MEAN)
        s.count++;
    uint32_t sum = 0;
    for (uint32_t i = 0; i < s.count; i++)
        sum += s.mean[i];
    v.hz = (sum + s.count / 2) / s.count;
    v.level = level;
    v.setting = setting + 1;
    s.measured_at = at;
    s.seen_at = at;
    if (apart(v.hz, s.announced) > NEW_HZ) {
        s.announced = v.hz;
        sound_play(SOUND_GOOD);
    }
}

static void lf_close(void)
{
    if (s.held) {
        freq_hw_capture_stop();
        freq_hw_close();
        s.held = 0;
    }
}

static void scan(void)
{
    s.tracking = 0;
    s.setting = 0;
    s.left = FREQ_SETTINGS;
    s.best_hz = 0;
    s.best_level = 0;
    s.lf = L_TUNE;
}

/* all settings have been tried once */
static void round_done(void)
{
    if (!v.u8_known) {
        v.u8_known = true;
        if (!v.u8) {
            lf_close();
            s.lf_off = 1;
            return;
        }
    }
    if (!s.best_hz) {
        scan();
        return;
    }
    take(s.best_hz, s.best_level, s.best, s.best_at);
    s.tracking = 1;
    s.setting = s.best;
    s.lf = L_TUNE;
}

static void measured(uint32_t hz, uint32_t now)
{
    freq_hw_capture_stop();
    if (hz)
        v.u8 = true; /* edges: it is there */
    if (s.tracking) {
        if (hz)
            take(hz, s.level, s.setting, now);
        if (now - s.measured_at >= LOST_MS)
            scan();
        else
            s.lf = L_WAIT;
        return;
    }
    if (hz && !s.best_hz)
        s.left = FREQ_SETTINGS; /* a field that just came: all six with it */
    if (hz && s.level >= s.best_level) {
        s.best_hz = hz;
        s.best_level = s.level;
        s.best = s.setting;
        s.best_at = now;
    }
    if (--s.left) {
        s.setting = (uint8_t)((s.setting + 1) % FREQ_SETTINGS);
        s.lf = L_TUNE;
    } else {
        round_done();
    }
}

static void lf_step(uint32_t now)
{
    if (s.lf_off)
        return;
    if (!v.u8 && freq_hw_u8_low())
        v.u8 = true;
    switch (s.lf) {
    case L_TUNE:
        freq_hw_tune(s.setting);
        s.t = now;
        s.lf = L_SETTLE;
        break;
    case L_SETTLE:
        if (now - s.t >= SETTLE_MS) {
            s.lf = L_LEVEL;
            s.sum = 0;
            s.level = 0; /* counts the values until then */
            s.t = now - 1;
        }
        break;
    case L_LEVEL:
        if (now == s.t)
            break;
        s.t = now;
        s.sum += freq_hw_level();
        if (++s.level == LEVELS) {
            s.level = s.sum / LEVELS;
            freq_hw_capture_start(s.edge);
            s.lf = L_EDGES;
        }
        break;
    case L_EDGES:
        if (freq_hw_capture_done()) {
            uint32_t hz = frequency();
            if (hz || now - s.t >= EDGES_MS) {
                measured(hz, now);
            } else { /* the reader paused: once more */
                freq_hw_capture_stop();
                freq_hw_capture_start(s.edge);
            }
        } else if (now - s.t >= EDGES_MS) {
            measured(0, now);
        }
        break;
    default:
        if (now - s.measured_at >= LOST_MS) {
            scan();
        } else if (now - s.t >= EVERY_MS - LEVELS) {
            s.lf = L_LEVEL;
            s.sum = 0;
            s.level = 0;
            s.t = now - 1;
        }
    }
}

static void heard(uint32_t now)
{
    if (!v.hf || now - s.hf_at >= HF_QUIET_MS)
        sound_play(SOUND_GOOD);
    v.hf = true;
    s.hf_at = now;
    s.seen_at = now;
}

static void hf_step(uint32_t now)
{
    switch (s.hf) {
    case H_RESET:
        if (now - s.hf_t >= FM_RESET_MS) {
            fm_power(READER, true);
            s.hf = H_BOOT;
            s.hf_t = now;
        }
        break;
    case H_BOOT: {
        fm_boot_t b = fm_boot_step(READER, now, s.hf_t, NULL);
        if (b == FM_UP) {
            fm_listen(READER);
            s.hf = H_LISTEN;
            s.hf_t = now;
        } else if (b == FM_ABSENT) {
            fm_power(READER, false);
            v.no_reader = true;
            s.hf = H_NONE;
        }
        break;
    }
    case H_LISTEN:
        if (fm_heard(READER)) {
            heard(now);
            fm_listen_again(READER);
            s.hf_t = now;
        } else if (fm_listen_ended(READER) || now - s.hf_t >= LISTEN_MS) {
            fm_listen_again(READER);
            s.hf_t = now;
        }
        break;
    default:
        break;
    }
}

/* ---- freq.h ---- */

void freq_init(void)
{
    memset(&v, 0, sizeof v);
    memset(&s, 0, sizeof s);
}

const char *freq_refused(void)
{
    if (app_running(RUN_ALONE & ~RUN_FREQ)) /* also while measuring: it then stops */
        return T("busy");
    return NULL;
}

const char *freq_start(void)
{
    if (v.state == FREQ_MEASURING)
        return NULL;
    const char *why = freq_refused();
    if (why)
        return why;
    pcraw_stop(); /* a kept field */
    freq_init();
    v.state = FREQ_MEASURING;
    uint32_t now = plat_millis();
    s.started = s.seen_at = s.hf_t = now;
    for (uint32_t r = 0; r < FM_READERS; r++)
        fm_power(r, false);
    freq_hw_open();
    s.held = 1;
    scan();
    return NULL;
}

void freq_stop(void)
{
    if (v.state != FREQ_MEASURING)
        return;
    lf_close();
    fm_power(READER, false);
    v.state = FREQ_STOPPED;
}

void freq_reset(void)
{
    freq_stop();
    freq_init();
}

void freq_step(uint32_t now)
{
    if (v.state != FREQ_MEASURING)
        return;
    if (freq_refused() || now - s.seen_at >= FREQ_LIMIT_MS) {
        freq_stop();
        return;
    }
    lf_step(now);
    hf_step(now);
}

bool freq_busy(void)
{
    return v.state == FREQ_MEASURING;
}

void freq_get(freq_t *f)
{
    uint32_t now = plat_millis();

    *f = v;
    f->age = v.hz ? now - s.measured_at : 0;
    f->hf_age = v.hf ? now - s.hf_at : 0;
}
