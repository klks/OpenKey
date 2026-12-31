/* SPDX-License-Identifier: MIT */
#include "wifi_trace.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "plat.h"
#include "text.h"

static struct {
    uint32_t at;
    const char *step;
    uint16_t more; /* rows counted here, 0: a line of its own */
    char mark;
    char text[TRACE_TEXT + 1];
} kept[TRACE_LINES];
static uint32_t added; /* in all */

void wifi_trace_reset(void)
{
    added = 0;
}

/* a MAC address begins here */
static bool is_mac(const char *s)
{
    for (uint32_t i = 0; i < 17; i++) {
        if (i % 3 == 2 ? s[i] != ':' : !isxdigit((unsigned char)s[i]))
            return false;
    }
    return true;
}

/* cut to TRACE_TEXT, MAC addresses marked first: a cut one is still hidden */
static void keep(char *out, const char *s)
{
    size_t o = 0, mac = 0; /* mac: of its characters, still to come */
    bool name = false;

    for (; *s && o < TRACE_TEXT; s++) {
        if (*s == TRACE_NAME || *s == TRACE_END)
            name = *s == TRACE_NAME;
        if (!name && !mac && is_mac(s)) {
            out[o++] = TRACE_MAC;
            mac = 17;
            if (o == TRACE_TEXT)
                break;
        }
        out[o++] = *s;
        if (mac && !--mac && o < TRACE_TEXT)
            out[o++] = TRACE_END;
    }
    out[o] = 0;
}

void wifi_trace_add(const char *step, char mark, const char *text)
{
    uint32_t i = added++ % TRACE_LINES;

    kept[i].at = plat_millis();
    kept[i].step = step;
    kept[i].more = 0;
    kept[i].mark = mark;
    keep(kept[i].text, text_get(text));
}

void wifi_trace_more(const char *step)
{
    uint32_t i = added ? (added - 1) % TRACE_LINES : 0;

    if (!added || !kept[i].more) {
        wifi_trace_add(step, '<', "");
        i = (added - 1) % TRACE_LINES;
    }
    kept[i].more++;
    kept[i].at = plat_millis(); /* of the last one */
}

/* names as "<n chars>" and MAC addresses as "<mac>" unless asked for */
static void shown(const char *s, bool names, char *out, size_t size)
{
    size_t o = 0;

    while (*s && o + 1 < size) {
        if (*s == TRACE_NAME || *s == TRACE_MAC) {
            bool mac = *s == TRACE_MAC;
            size_t n = strcspn(++s, "\2");
            if (names) {
                for (size_t i = 0; i < n && o + 1 < size; i++)
                    out[o++] = (unsigned char)s[i] < 0x20 || (unsigned char)s[i] >= 0x7F ? '?' : s[i];
            } else {
                o += (size_t)(mac ? ok_snprintf(out + o, size - o, T("<mac>"))
                                  : ok_snprintf(out + o, size - o, T("<%u chars>"), (unsigned)n));
                if (o >= size)
                    o = size - 1;
            }
            s += n + (s[n] == TRACE_END);
        } else {
            out[o++] = (unsigned char)*s < 0x20 || (unsigned char)*s >= 0x7F ? '?' : *s;
            s++;
        }
    }
    out[o] = 0;
}

void wifi_trace_say(bool names, void (*print)(const char *line))
{
    uint32_t n = added < TRACE_LINES ? added : TRACE_LINES, first = 0;

    for (uint32_t k = 0; k < n; k++) {
        uint32_t i = (added - n + k) % TRACE_LINES;
        char line[128], text[80];

        if (!k)
            first = kept[i].at;
        if (kept[i].more)
            ok_snprintf(text, sizeof text, T("%u more rows, the last now"), (unsigned)kept[i].more);
        else
            shown(kept[i].text, names, text, sizeof text);
        ok_snprintf(line, sizeof line, "%lu %s %c %s", (unsigned long)(kept[i].at - first), kept[i].step,
                 kept[i].mark, text);
        print(line);
    }
}
