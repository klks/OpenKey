/* SPDX-License-Identifier: MIT */
/* ok_snprintf(): the conversions the app uses, texts read a chunk at a time. */
#include <stdbool.h>

#include "text.h"

typedef struct {
    char *buf;
    size_t size, n;
} out_t;

static void put(out_t *o, char c)
{
    if (o->n + 1 < o->size)
        o->buf[o->n] = c;
    o->n++;
}

static void pad(out_t *o, char c, size_t n)
{
    while (n--)
        put(o, c);
}

/* the characters of s, at most most; with no out only counted */
static size_t copy(out_t *o, const char *s, size_t most)
{
    text_reader_t r;
    size_t n = 0;

    text_open(&r, s);
    for (char c; n < most && (c = text_next(&r)) != 0; n++) {
        if (o)
            put(o, c);
    }
    return n;
}

int ok_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
    out_t o = {buf, size, 0};
    text_reader_t f;
    char c;
    int longs = 0;

    text_open(&f, fmt);
    while ((c = text_next(&f)) != 0) {
        if (c != '%') {
            put(&o, c);
            continue;
        }
        bool left = false, zero = false;
        longs = 0;
        size_t width = 0, prec = (size_t)-1;
        for (;; ) {
            c = text_next(&f);
            if (c == '-')
                left = true;
            else if (c == '0')
                zero = true;
            else
                break;
        }
        for (; c >= '0' && c <= '9'; c = text_next(&f))
            width = width * 10 + (size_t)(c - '0');
        if (c == '.') {
            prec = 0;
            c = text_next(&f);
            if (c == '*') {
                int p = va_arg(ap, int);
                prec = p < 0 ? (size_t)-1 : (size_t)p;
                c = text_next(&f);
            }
            for (; c >= '0' && c <= '9'; c = text_next(&f))
                prec = prec * 10 + (size_t)(c - '0');
        }
        for (; c == 'l'; c = text_next(&f))
            longs++;
        if (longs > 1)
            goto unknown;
        bool is_long = longs == 1;

        char num[24]; /* a 64-bit long on the PC */
        size_t len = 0;
        bool minus = false;
        unsigned long v;
        switch (c) {
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s)
                s = "(null)";
            len = width ? copy(NULL, s, prec) : 0;
            if (!left && width > len)
                pad(&o, ' ', width - len);
            len = copy(&o, s, prec);
            if (left && width > len)
                pad(&o, ' ', width - len);
            continue;
        }
        case 'c':
            num[0] = (char)va_arg(ap, int);
            len = 1;
            zero = false;
            break;
        case 'd': {
            long d = is_long ? va_arg(ap, long) : va_arg(ap, int);
            minus = d < 0;
            v = minus ? 0ul - (unsigned long)d : (unsigned long)d;
            goto digits;
        }
        case 'u':
        case 'x':
        case 'X':
            v = is_long ? va_arg(ap, unsigned long) : va_arg(ap, unsigned);
        digits: {
            unsigned base = c == 'x' || c == 'X' ? 16 : 10;
            const char *dig = c == 'x' ? "0123456789abcdef" : "0123456789ABCDEF";
            do {
                num[len++] = dig[v % base];
                v /= base;
            } while (v);
            break;
        }
        case '%':
            put(&o, '%');
            continue;
        case 0:
            goto end;
        default:
            goto unknown;
        }
        size_t whole = len + minus;
        if (!left && !zero && width > whole)
            pad(&o, ' ', width - whole);
        if (minus)
            put(&o, '-');
        if (!left && zero && width > whole)
            pad(&o, '0', width - whole);
        while (len)
            put(&o, num[--len]);
        if (left && width > whole)
            pad(&o, ' ', width - whole);
    }
    goto end;
unknown: /* the rest as it is: what the arguments are is no longer known */
    put(&o, '%');
    pad(&o, 'l', (size_t)longs);
    for (; c; c = text_next(&f))
        put(&o, c);
end:
    if (size)
        buf[o.n < size ? o.n : size - 1] = 0;
    return (int)o.n;
}

int ok_snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    int n = ok_vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}
