/* SPDX-License-Identifier: MIT */
/* The texts section on the PC. T("...") gives an address in a reserved range that nothing can read,
 * TEXTS tables lie in a section made unreadable at the first T(): reading one directly crashes the
 * test. The resolver reads them through text_host_fetch(). */
#include "fake_text.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#define SLOTS 16384u
#define TABLE_OFF 0x80000u /* stand-in offsets of the tables */

bool fake_texts_need_pack, fake_texts_target;

static char *guard;      /* TEXT_SPAN bytes, none readable */
static char *blob;       /* what the guard stands for */
static uint32_t used;
static const char *keys[SLOTS];
static uint32_t offs[SLOTS];

#ifdef _MSC_VER
#pragma section(".texts$a", read)
#pragma section(".texts$z", read)
__declspec(allocate(".texts$a")) static const char first[1] = {0};
__declspec(allocate(".texts$z")) static const char last[1] = {0};
static char *tables; /* a readable copy of the section */
#endif

static void die(const char *what)
{
    fprintf(stderr, "texts: %s\n", what);
    exit(3);
}

static void init(void)
{
#ifdef _WIN32
    guard = VirtualAlloc(NULL, TEXT_SPAN, MEM_RESERVE, PAGE_NOACCESS);
#else
    guard = mmap(NULL, TEXT_SPAN, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (guard == MAP_FAILED)
        guard = NULL;
#endif
    blob = malloc(TEXT_SPAN);
    if (!guard || !blob)
        die("no memory");
    if ((uintptr_t)guard < TEXT_BASE + TEXT_SPAN && (uintptr_t)guard + TEXT_SPAN > TEXT_BASE)
        die("the guard lies on the unit's addresses");
#ifdef _MSC_VER
    size_t n = (size_t)(last - first);
    DWORD was;
    tables = malloc(n + 1);
    if (!tables)
        die("no memory");
    memcpy(tables, first, n);
    if (!VirtualProtect((void *)first, n, PAGE_NOACCESS, &was))
        die("tables stay readable");
#endif
}

const char *text_host_mark(const char *s)
{
    uintptr_t h = (uintptr_t)s;
    uint32_t i;

    if (!guard)
        init();
    for (i = (uint32_t)((h >> 3) ^ (h >> 17)) % SLOTS; keys[i] && keys[i] != s; i = (i + 1) % SLOTS) {
    }
    if (!keys[i]) {
        size_t n = strlen(s) + 1;
        if (used >= SLOTS * 3 / 4 || n > TEXT_SPAN - used)
            die("too many texts");
        keys[i] = s;
        offs[i] = used;
        memcpy(blob + used, s, n);
        used += (uint32_t)n;
        if (used < TEXT_SPAN)
            blob[used] = 0;
    }
    return guard + offs[i];
}

bool text_moved(const char *s)
{
    if (fake_texts_target && (uintptr_t)s - TEXT_BASE < TEXT_SPAN)
        return true;
    if (guard && s >= guard && s < guard + TEXT_SPAN)
        return true;
#ifdef _MSC_VER
    return s > first && s < last;
#else
    return false;
#endif
}

uint32_t text_host_offset(const char *s)
{
    if (s >= guard && s < guard + TEXT_SPAN)
        return (uint32_t)(s - guard);
#ifdef _MSC_VER
    return TABLE_OFF + (uint32_t)(s - first);
#else
    return 0;
#endif
}

void fake_text_crash_quietly(void)
{
#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#endif
}

const char *fake_text(const char *s)
{
    static char ring[8][TEXT_MAX];
    static uint32_t i;

    if (!s || !text_moved(s))
        return s;
    char *b = ring[i++ % 8];
    text_copy(b, TEXT_MAX, s);
    return b;
}

uint32_t text_host_fetch(const char *s, uint32_t at, char *buf, uint32_t len)
{
    const char *from;
    uint32_t avail;

    if (guard && s >= guard && s < guard + TEXT_SPAN) {
        avail = used - (uint32_t)(s - guard);
        from = blob + (s - guard);
    } else {
#ifdef _MSC_VER
        if (!tables)
            init();
        avail = (uint32_t)(last - s);
        from = tables + (s - first);
#else
        return 0;
#endif
    }
    if (at >= avail || (fake_texts_need_pack && !text_fetch(0, buf, 1)))
        return 0;
    if (len > avail - at)
        len = avail - at;
    memcpy(buf, from + at, len);
    return len;
}
