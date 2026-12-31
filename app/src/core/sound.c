/* SPDX-License-Identifier: MIT */
#include "sound.h"

#include <string.h>

#include "cards.h"
#include "hwtest.h"
#include "reading.h"
#include "settings.h"

typedef struct {
    uint16_t hz; /* 0: silence */
    uint16_t ms;
} part_t;

static const part_t key[] = {{2700, 15}};
static const part_t good[] = {{2300, 80}, {2700, 80}};
static const part_t bad[] = {{2300, 300}};
static const part_t ask[] = {{2700, 60}, {0, 60}, {2700, 60}, {0, 60}, {2700, 60}};

static const struct {
    const char *name;
    const part_t *part;
    uint32_t parts;
} sounds[SOUND_COUNT] = {
    {"key", key, 1}, {"good", good, 2}, {"bad", bad, 1}, {"ask", ask, 5}};

/* the running one; written only while the timer is stopped, or by it */
static volatile uint32_t playing, part, halves;
static volatile bool level;

static uint32_t count;
static sound_t last;
static bool last_played, forced, saving;

static bool field(void)
{
    return reading_active() || reading_checking() || hwtest_field();
}

void sound_init(void)
{
    plat_tone_stop();
    count = 0;
    saving = forced = false;
}

uint32_t sound_tick(bool *high)
{
    while (part < sounds[playing].parts) {
        const part_t *p = &sounds[playing].part[part];
        uint32_t half = p->hz ? 500000u / p->hz : p->ms * 1000u;
        uint32_t n = p->hz ? p->ms * 1000u / half : 1;

        if (halves < n) {
            halves++;
            level = p->hz && !level;
            *high = level;
            return half;
        }
        part++;
        halves = 0;
        level = false;
    }
    *high = false;
    return 0;
}

static void start(sound_t s)
{
    plat_tone_stop();
    playing = s;
    part = halves = 0;
    level = false;
    plat_tone_start();
}

static void request(sound_t s, bool force)
{
    uint32_t set = settings_get(SET_SOUND);
    bool allowed = force || (set != SOUND_SET_OFF && !(set == SOUND_SET_RESULTS && s == SOUND_KEY));

    /* a key never cuts off another sound */
    if (s == SOUND_KEY && plat_tone_running() && playing != SOUND_KEY)
        allowed = false;
    count++;
    last = s;
    last_played = allowed && !field();
    if (last_played) {
        forced = force;
        start(s);
    }
}

void sound_play(sound_t s)
{
    request(s, false);
}

void sound_force(sound_t s)
{
    request(s, true);
}

void sound_stop(void)
{
    plat_tone_stop();
}

void sound_chosen(void)
{
    if (settings_get(SET_SOUND) == SOUND_SET_OFF)
        sound_stop();
    else
        sound_play(SOUND_GOOD);
}

static bool writing(void)
{
    cards_op_t op = cards_op();

    return op == CARDS_SAVE || op == CARDS_RENAME || op == CARDS_DELETE;
}

void sound_step(uint32_t now)
{
    (void)now;
    if (plat_tone_running() && (field() || (!forced && settings_get(SET_SOUND) == SOUND_SET_OFF)))
        sound_stop();

    bool busy = cards_busy() && writing();
    if (saving && !busy && writing()) {
        const char *why = cards_error();
        if (!why)
            sound_play(SOUND_GOOD);
        else if (!cards_stopped())
            sound_play(SOUND_BAD);
    }
    saving = busy;
}

const char *sound_name(sound_t s)
{
    return sounds[s].name;
}

int sound_find(const char *name)
{
    for (int s = 0; s < SOUND_COUNT; s++) {
        if (strcmp(name, sounds[s].name) == 0)
            return s;
    }
    return -1;
}

const char *sound_last(uint32_t *n, bool *played)
{
    *n = count;
    *played = last_played;
    return count ? sounds[last].name : NULL;
}
