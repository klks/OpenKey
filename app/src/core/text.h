/* SPDX-License-Identifier: MIT */
/* Texts in the asset pack (docs/UI.md, "Texts"): T("...") marks one, TEXTS a table of them.
 * A marked text is a pointer that must not be read directly: only the functions here and
 * ok_snprintf() read it. Without the pack it reads as a stand-in, ~ and its offset in hex. */
#ifndef OK_APP_TEXT_H
#define OK_APP_TEXT_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TEXT_BASE  0x91000000u /* reserved on the F401: a read faults */
#define TEXT_SPAN  0x00100000u
#define TEXT_MAX   256u        /* longest text with its end; the build checks it */
#define TEXT_CHUNK 32u         /* read at a time while formatting */

#if defined(OK_TEXT_CHECK)
/* build.py's check of the printf formats: the texts as plain literals */
#define TEXTS
#define T(s) (s)
/* one less: a row without its end is too long for GCC, build.py fails on it */
#define TEXT_ROW(n) ((n) - 1)
#elif defined(__arm__)
#define TEXTS __attribute__((section(".ok_texts")))
#define T(s) (__extension__({ static const char t_[] TEXTS = s; t_; }))
#elif defined(_MSC_VER)
/* PC tests: a table in its own section, unreadable once text_host_init() has run */
#pragma section(".texts$m", read)
#define TEXTS __declspec(allocate(".texts$m"))
#define T(s) text_host_mark(s)
#else
#define TEXTS
#define T(s) text_host_mark(s)
#endif
#ifndef TEXT_ROW
#define TEXT_ROW(n) (n) /* the width of a TEXTS table's rows, its end included */
#endif

bool text_moved(const char *s);
/* s resolved into a buffer that the next call reuses; s itself if not moved */
const char *text_get(const char *s);
/* s resolved into to, cut to size; returns its whole length */
size_t text_copy(char *to, size_t size, const char *s);
size_t text_len(const char *s);
bool text_from_pack(void); /* the own pack is there with its texts */
/* up to len bytes of the texts section from off; 0 if there is none or the flash stays busy */
uint32_t text_fetch(uint32_t off, char *buf, uint32_t len);

/* reads a text a chunk at a time */
typedef struct {
    const char *s;
    uint32_t at, n, i; /* at: of buf[0] in the text */
    bool stand_in;
    char buf[TEXT_CHUNK];
} text_reader_t;

void text_open(text_reader_t *r, const char *s);
char text_next(text_reader_t *r); /* 0 at the end */

/* printf for the app: resolves a marked format and marked %s arguments.
 * %c %s %d %u %x %X %%; flags - 0; width; precision and * for %s; l.
 * Any other conversion: it and the rest of the format are put as they are, no argument read. */
#ifdef __GNUC__
int ok_snprintf(char *buf, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int ok_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) __attribute__((format(printf, 3, 0)));
#else
int ok_snprintf(char *buf, size_t size, const char *fmt, ...);
int ok_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
#endif

#if !defined(__arm__) && !defined(OK_TEXT_CHECK)
/* the PC tests' stand-in for the section: tests/app/fakes/fake_text.c */
const char *text_host_mark(const char *s);
uint32_t text_host_offset(const char *s);
uint32_t text_host_fetch(const char *s, uint32_t at, char *buf, uint32_t len);
#endif

#endif
