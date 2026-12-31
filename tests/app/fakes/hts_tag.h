/* SPDX-License-Identifier: MIT */
/* A K8678 as docs/spec/k8678.md describes it: it takes the carrier times of one frame and answers
 * with edges. Its CRC and coding are written here again, not taken from the app. */
#ifndef HTS_TAG_H
#define HTS_TAG_H

#include <stdbool.h>
#include <stdint.h>

#include "plat.h"

typedef struct {
    bool present;
    uint32_t page[64]; /* 0 UID, 1 configuration, 2 password */
    bool bad_crc, inverted;
    uint32_t delay_us; /* end of a frame to the answer, 0: 1622 */
    bool early_ack;    /* the password answered as soon as a command */
    uint32_t mute_from; /* pages from here are not answered; 0: all are */
    bool bad_once;      /* the first page read has a wrong CRC */
    uint32_t late_us, jitter_us;
    uint32_t deaf_us; /* nothing is heard until so long after carrier on */
    uint32_t at_us;   /* the caller: the end of the frame, after carrier on */
    /* state since the field came on */
    bool selected, asked_login, logged;
    uint32_t writing;    /* the page a write command named */
    /* writing: else every write command is a frame that must not be */
    bool may_write, refuse_data;
    uint32_t refuse_page; /* 4 or 5: no "01" to its command; 0: none */
    uint32_t programmed;  /* pages written */
    uint32_t frames, wrong; /* wrong: a frame the unit must never send */
    uint32_t rnd;
} hts_tag_t;

static inline uint32_t hts_tag_crc(const uint8_t *bit, uint32_t n)
{
    uint32_t r = 0xFF;

    for (uint32_t i = 0; i < n; i++) {
        r = (r << 1) ^ (((r >> 7) ^ bit[i]) & 1u ? 0x1Du : 0u);
        r &= 0xFF;
    }
    return r;
}

static inline uint32_t hts_tag_number(const uint8_t *bit, uint32_t n)
{
    uint32_t v = 0;

    for (uint32_t i = 0; i < n; i++)
        v = v << 1 | bit[i];
    return v;
}

static inline void hts_tag_field(hts_tag_t *t)
{
    t->selected = t->asked_login = t->logged = false;
    t->writing = 0;
}

/* levels of 128 us each, H = on */
typedef struct {
    uint8_t level[512];
    uint32_t n;
} hts_wave_t;

static inline void hts_tag_units(hts_wave_t *w, const char *units)
{
    for (; *units; units++)
        w->level[w->n++] = *units == 'H';
}

/* v as n bits, the highest first; ac: at 64 periods per bit */
static inline void hts_tag_bits(hts_wave_t *w, uint64_t v, uint32_t n, bool ac)
{
    while (n--) {
        if (v >> n & 1)
            hts_tag_units(w, ac ? "HLHL" : "HL");
        else
            hts_tag_units(w, ac ? "HHLL" : "LH");
    }
}

/* the answer's edges as the unit's timer would give them; how many */
/* after a data frame: the programming time, 720 periods, seen 38 us early */
#define HTS_TAG_DATA_US 5722u

static inline uint32_t hts_tag_edges(hts_tag_t *t, const hts_wave_t *w, uint16_t *e, uint32_t most)
{
    uint32_t n = 0, last = 0, delay = t->delay_us ? t->delay_us : 1622; /* as seen at PB5 */
    bool level = false;

    for (uint32_t i = 0; i <= w->n && n < most; i++) {
        bool next = i < w->n && w->level[i] != t->inverted;
        if (next == level)
            continue;
        level = next;
        uint32_t at = delay + i * 128u + (level ? 0 : t->late_us);
        if (t->at_us + at < t->deaf_us)
            continue;
        if (t->jitter_us) {
            t->rnd = t->rnd * 1103515245u + 12345u;
            at += (t->rnd >> 8) % (2 * t->jitter_us + 1) - t->jitter_us;
        }
        e[n++] = (uint16_t)((at - last) | (level ? LF_HIGH : 0));
        last = at;
    }
    return n;
}

/* 32 bits with their CRC, behind six ones */
static inline void hts_tag_word(hts_tag_t *t, hts_wave_t *w, uint32_t v)
{
    uint8_t bit[32];

    for (uint32_t i = 0; i < 32; i++)
        bit[i] = v >> (31 - i) & 1;
    hts_tag_bits(w, 0x3F, 6, false);
    hts_tag_bits(w, v, 32, false);
    hts_tag_bits(w, hts_tag_crc(bit, 32) ^ (t->bad_crc ? 1u : 0u), 8, false);
}

/* on[i]: carrier of bit i; off: every break. Times in us. */
static inline uint32_t hts_tag_frame(hts_tag_t *t, const uint32_t *on, const uint32_t *off, uint32_t n, uint16_t *e,
                                     uint32_t most)
{
    uint8_t bit[64] = {0};
    hts_wave_t w = {.n = 0};

    if (!t->present)
        return 0;
    for (uint32_t i = 0; i < n && i < 64; i++) {
        uint32_t whole = on[i] + off[i];
        if (off[i] < 6 * 8 || off[i] > 10 * 8 || (whole != 20 * 8 && whole != 28 * 8))
            t->wrong++;
        bit[i] = whole == 28 * 8;
    }
    t->frames++;
    bool aut = t->page[1] & 0x00800000u;

    if (t->writing) { /* the data of a page write */
        uint32_t page = t->writing;
        t->writing = 0;
        if (n != 40 || hts_tag_crc(bit, 32) != hts_tag_number(bit + 32, 8)) {
            t->wrong++;
            return 0;
        }
        if (t->refuse_data)
            return 0;
        t->page[page] = hts_tag_number(bit, 32);
        t->programmed++;
        hts_tag_bits(&w, 0x3F, 6, false);
        hts_tag_bits(&w, 1, 2, false);
        uint32_t usual = t->delay_us;
        t->delay_us = HTS_TAG_DATA_US;
        uint32_t edges = hts_tag_edges(t, &w, e, most);
        t->delay_us = usual;
        return edges;
    }
    if (n == 40 && !t->asked_login && t->may_write)
        return 0; /* data for a tag that did not take the command */
    if (t->asked_login) { /* the data of the write to page 64 */
        t->asked_login = false;
        if (n != 40 || hts_tag_crc(bit, 32) != hts_tag_number(bit + 32, 8)) {
            t->wrong++;
            return 0;
        }
        if (hts_tag_number(bit, 32) != t->page[2])
            return 0;
        t->logged = true;
        hts_tag_bits(&w, 0x3F, 6, false);
        hts_tag_bits(&w, 1, 2, false);
        if (!t->early_ack) {
            uint32_t usual = t->delay_us;
            t->delay_us = HTS_TAG_DATA_US;
            uint32_t edges = hts_tag_edges(t, &w, e, most);
            t->delay_us = usual;
            return edges;
        }
    } else if (n == 5) {
        if (hts_tag_number(bit, 5) != 0x19)
            t->wrong++;
        hts_tag_bits(&w, 7, 3, true);
        hts_tag_bits(&w, t->page[0], 32, true);
    } else if (n == 45) {
        if (hts_tag_number(bit, 5) || hts_tag_crc(bit, 37) != hts_tag_number(bit + 37, 8))
            t->wrong++;
        if (hts_tag_number(bit + 5, 32) != t->page[0])
            return 0;
        t->selected = true;
        hts_tag_word(t, &w, t->page[1]);
    } else if (n == 20) {
        uint32_t command = hts_tag_number(bit, 4), page = hts_tag_number(bit + 4, 8);
        if (hts_tag_crc(bit, 12) != hts_tag_number(bit + 12, 8))
            t->wrong++;
        if (command == 0x8 && page == 64 && aut && !t->selected) {
            return 0;
        } else if (command == 0x8 && page == 64 && aut) {
            t->asked_login = true;
            hts_tag_bits(&w, 0x3F, 6, false);
            hts_tag_bits(&w, 1, 2, false);
        } else if (command == 0xC && page < 64) {
            if (!t->selected || (aut && !t->logged) || (t->mute_from && page >= t->mute_from))
                return 0;
            bool usual = t->bad_crc;
            t->bad_crc |= t->bad_once;
            t->bad_once = false;
            hts_tag_word(t, &w, t->page[page]);
            t->bad_crc = usual;
        } else if (command == 0x8 && (page == 4 || page == 5) && t->may_write && t->selected && (!aut || t->logged)) {
            if (page == t->refuse_page || (t->page[1] >> 8 & 0x80))
                return 0;
            t->writing = page;
            hts_tag_bits(&w, 0x3F, 6, false);
            hts_tag_bits(&w, 1, 2, false);
        } else if (command == 0x8 && (page == 4 || page == 5) && t->may_write) {
            return 0; /* not selected or not logged in */
        } else {
            t->wrong++; /* a write, or a login nothing asks for */
            return 0;
        }
    } else {
        t->wrong++;
        return 0;
    }
    return hts_tag_edges(t, &w, e, most);
}

/* a new blank */
static inline void hts_tag_new(hts_tag_t *t)
{
    *t = (hts_tag_t){.present = true, .late_us = 22};
    t->page[0] = 0xA65301C2u;
    t->page[1] = 0xDAA40000u;
    t->page[2] = 0xBBDD3399u;
    t->page[4] = 0xFF800000u;
    t->page[5] = 0x0051F596u;
    t->page[43] = 0x680439E0u;
}

#endif
