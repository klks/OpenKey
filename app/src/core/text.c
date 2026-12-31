/* SPDX-License-Identifier: MIT */
#include "text.h"

#include <string.h>

#include "assets.h"
#include "ok_layout.h"

static char got[TEXT_MAX]; /* text_get() */

static struct {
    uint32_t seen, at, len; /* the texts section in the SPI flash; at 0: none */
    bool known;
} sec;

static bool located(void)
{
    if (!sec.known || sec.seen != assets_changes()) {
        sec.known = true;
        sec.seen = assets_changes();
        if (!assets_section(OK_SECTION_STRINGS, &sec.at, &sec.len))
            sec.at = sec.len = 0;
    }
    return sec.at != 0;
}

bool text_from_pack(void)
{
    return located();
}

static bool in_range(const char *s)
{
    return (uintptr_t)s - TEXT_BASE < TEXT_SPAN;
}

#if defined(__arm__)
bool text_moved(const char *s)
{
    return in_range(s);
}
#endif

uint32_t text_fetch(uint32_t off, char *buf, uint32_t len)
{
    if (!located() || off >= sec.len)
        return 0;
    if (len > sec.len - off)
        len = sec.len - off;
    return assets_read(sec.at + off, buf, len) ? len : 0;
}

static uint32_t offset_of(const char *s)
{
#if !defined(__arm__)
    if (!in_range(s))
        return text_host_offset(s);
#endif
    return (uint32_t)((uintptr_t)s - TEXT_BASE);
}

/* up to len bytes of s from at; 0 if none */
static uint32_t fetch(const char *s, uint32_t at, char *buf, uint32_t len)
{
#if !defined(__arm__)
    if (!in_range(s))
        return text_host_fetch(s, at, buf, len);
#endif
    return text_fetch(offset_of(s) + at, buf, len);
}

void text_open(text_reader_t *r, const char *s)
{
    r->s = s;
    r->at = r->n = r->i = 0;
    r->stand_in = false;
}

static void stand_in(text_reader_t *r)
{
    static const char hex[] = "0123456789ABCDEF";
    uint32_t off = offset_of(r->s), n = 0;
    int shift = 28;

    while (shift > 0 && !(off >> shift))
        shift -= 4;
    r->buf[n++] = '~';
    for (; shift >= 0; shift -= 4)
        r->buf[n++] = hex[(off >> shift) & 15];
    r->buf[n++] = 0;
    r->n = n;
    r->stand_in = true;
}

char text_next(text_reader_t *r)
{
    if (!text_moved(r->s)) {
        char c = r->s[r->i];
        if (c)
            r->i++;
        return c;
    }
    if (r->i == r->n) {
        if (r->stand_in)
            return 0;
        r->at += r->n;
        r->i = 0;
        r->n = fetch(r->s, r->at, r->buf, sizeof r->buf);
        if (!r->n) {
            if (r->at)
                return 0; /* the flash went busy halfway */
            stand_in(r);
        }
    }
    char c = r->buf[r->i];
    if (c)
        r->i++;
    return c;
}

size_t text_copy(char *to, size_t size, const char *s)
{
    text_reader_t r;
    size_t n = 0;

    text_open(&r, s);
    for (char c; (c = text_next(&r)) != 0; n++) {
        if (n + 1 < size)
            to[n] = c;
    }
    if (size)
        to[n < size ? n : size - 1] = 0;
    return n;
}

size_t text_len(const char *s)
{
    return text_moved(s) ? text_copy(NULL, 0, s) : strlen(s);
}

const char *text_get(const char *s)
{
    if (!text_moved(s))
        return s;
    text_copy(got, sizeof got, s);
    return got;
}
