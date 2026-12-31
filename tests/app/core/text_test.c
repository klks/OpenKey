/* SPDX-License-Identifier: MIT */
/* Texts from the asset pack: ok_snprintf() against the PC's vsnprintf(), the resolver on a model SPI
 * flash (found, no pack, busy flash), and a direct read of a moved text that must crash. */
#include "test.h"

#include <limits.h>
#include <stdarg.h>
#include <stdint.h>

#include "assets.h"
#include "text.h"

/* both formatters on the same arguments, whole and cut short */
static void same(const char *fmt, ...)
{
    static const size_t sizes[] = {300, 0, 1, 2, 7};
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        char a[300], b[300];
        va_list ap, aq;
        memset(a, '#', sizeof a);
        memset(b, '#', sizeof b);
        va_start(ap, fmt);
        va_copy(aq, ap);
        int na = ok_vsnprintf(a, sizes[i], fmt, ap);
        int nb = vsnprintf(b, sizes[i], fmt, aq);
        va_end(aq);
        va_end(ap);
        CHECK(na == nb && !memcmp(a, b, sizeof a), "\"%s\" in %u: \"%.40s\" %d, not \"%.40s\" %d", fmt,
              (unsigned)sizes[i], a, na, b, nb);
    }
}

static void formatter(void)
{
    static const char *const words[] = {"", "x", "Mifare Classic 1K", "a text of more than thirty-two characters"};
    static const unsigned long longs[] = {0, 1, 9, 10, 255, 4096, 99999, 123456789ul, 0x7FFFFFFFul, 0xFFFFFFFFul};
    static const int ints[] = {0, 1, -1, 42, -42, INT_MAX, INT_MIN};

    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) {
        same("%s", words[i]);
        same("[%s] [%s]", words[i], words[i]);
        same("%.*s|", 5, words[i]);
        same("%.*s|", 0, words[i]);
        same("%.100s %.90s %.31s %.12s", words[i], words[i], words[i], words[i]);
        same("%c%c%%", words[i][0] ? words[i][0] : '-', 'Z');
    }
    for (size_t i = 0; i < sizeof longs / sizeof longs[0]; i++) {
        unsigned long v = longs[i];
        unsigned u = (unsigned)v;
        same("%u %03u %02u %04u", u, u, u, u);
        same("%lu %010lu %05lu %08lu %02lu", v, v, v, v, v);
        same("%02X %08lX %06lX %08lx %03x", u, v, v, v, u);
    }
    for (size_t i = 0; i < sizeof ints / sizeof ints[0]; i++)
        same("%d|%5d|%-5d|%05d", ints[i], ints[i], ints[i], ints[i]);
    same("%d%%", 100);
    same("no conversions");
    same("%");
    same("%lu %lX", ULONG_MAX, ULONG_MAX);

    /* a conversion it does not know: the rest as written, no argument read */
    static const struct {
        const char *fmt, *want;
    } unknown[] = {{"%s %hd %s", "a %hd %s"}, {"%s %llu %s", "a %llu %s"}, {"%s %*d %s", "a %*d %s"},
                   {"%s %f %s", "a %f %s"}, {"%s %p %s", "a %p %s"}, {"%s %zu %s", "a %zu %s"}};
    for (size_t i = 0; i < sizeof unknown / sizeof unknown[0]; i++) {
        char u[40];
        ok_snprintf(u, sizeof u, unknown[i].fmt, "a", 1, 2.0, (void *)0, "b");
        CHECK(!strcmp(u, unknown[i].want), "unknown: \"%s\" gave \"%s\"", unknown[i].fmt, u);
    }

    /* a moved format and moved arguments read as the plain ones */
    char a[300], b[300];
    int na = ok_snprintf(a, sizeof a, T("%s: %u of %lu, %.*s %c"), T("Sector"), 3u, 16ul, 4, T("blocks"), 'k');
    int nb = snprintf(b, sizeof b, "%s: %u of %lu, %.*s %c", "Sector", 3u, 16ul, 4, "blocks", 'k');
    CHECK(na == nb && !strcmp(a, b), "moved: \"%s\"", a);
    const char *longer = "a long text that crosses several chunks of the reader";
    na = ok_snprintf(a, 12, T("%s and more"), T("a long text that crosses several chunks of the reader"));
    CHECK(na == (int)strlen(longer) + 9 && !strcmp(a, "a long text"), "moved, cut: \"%s\" %d", a, na);
    CHECK(!strcmp(TX(T("plain")), "plain") && text_moved(T("x")) && !text_moved("x"), "resolve helper");
    printf("  texts: formatter %ld checks\n", checks);
}

static const char *at(uint32_t off)
{
    return (const char *)(uintptr_t)(TEXT_BASE + off);
}

/* the texts of the pack pk_t: see make_images() in run_tests.py */
static void resolver(void)
{
    img_t app = image("ap_t");
    uint32_t len;
    uint8_t *pack = load("pk_t", "bin", &len);
    char s[400];

    fake_texts_target = true;
    blank(true);
    put_app(&app);
    memset(spi + OK_ASSETS_OFF, 0xFF, OK_ASSETS_SIZE);
    memcpy(spi + OK_ASSETS_OFF, pack, len);
    fake_now = 1000;
    fake_spi_busy_us = 0;
    app_init();
    CHECK(assets_ok() && text_from_pack(), "the pack");
    uint32_t off, n;
    CHECK(assets_section(OK_SECTION_IMAGES, &off, &n) && n == 100 && spi[off] == 'i' && spi[off + 99] == 'i',
          "its images");
    CHECK(!strcmp(text_get(at(0)), "hello") && !strcmp(text_get(at(6)), "world %s!"), "found: %s",
          text_get(at(6)));
    CHECK(ok_snprintf(s, sizeof s, at(6), at(0)) == 12 && !strcmp(s, "world hello!"), "format: %s", s);
    CHECK(text_copy(s, sizeof s, at(16)) == 300 && strlen(s) == 300 && strlen(text_get(at(16))) == TEXT_MAX - 1,
          "long: %u", (unsigned)strlen(s));
    CHECK(ok_snprintf(s, sizeof s, "<%s>", at(16)) == 302 && s[301] == '>', "long in a format");
    CHECK(!strcmp(text_get(at(0x10000)), "~10000"), "past the section: %s", text_get(at(0x10000)));

    /* no pack: stand-ins */
    memset(spi + OK_ASSETS_OFF, 0xFF, OK_ASSETS_SIZE);
    app_init();
    CHECK(!assets_ok() && !text_from_pack(), "no pack");
    CHECK(!strcmp(text_get(at(6)), "~6") && !strcmp(text_get(at(0)), "~0"), "stand-in: %s", text_get(at(6)));
    CHECK(ok_snprintf(s, sizeof s, at(6), at(0)) == 2 && !strcmp(s, "~6"), "format stand-in: %s", s);
    CHECK(ok_snprintf(s, sizeof s, "[%s]", at(0x1A2B)) == 7 && !strcmp(s, "[~1A2B]"), "argument stand-in: %s", s);

    /* a flash that stays busy: stand-ins at once, no hang, the texts once it is ready */
    memcpy(spi + OK_ASSETS_OFF, pack, len);
    app_init();
    CHECK(!strcmp(text_get(at(0)), "hello"), "back");
    fake_spi_busy_us = 0xFFFFFFFFu;
    fake_spi_waited_us = 0;
    CHECK(!strcmp(text_get(at(0)), "~0"), "busy: %s", text_get(at(0)));
    for (int i = 0; i < 20; i++)
        ok_snprintf(s, sizeof s, at(6), at(0));
    CHECK(!strcmp(s, "~6") && fake_spi_waited_us <= 1000, "busy: %s, waited %u us", s, fake_spi_waited_us);
    fake_spi_busy_us = 0;
    fake_now += 200;
    CHECK(!strcmp(text_get(at(6)), "world %s!"), "ready again: %s", text_get(at(6)));
    fake_texts_target = false;
    free(pack);
}

void test_texts(void)
{
    formatter();
    resolver();
}

/* reads a moved text directly: the process must crash before it prints */
int misuse_suite(const char *what)
{
    TEXTS static const char table[][8] = {"one", "planted"};
    const char *volatile p = T("planted");

    fake_text_crash_quietly();
    if (!strcmp(what, "table"))
        p = table[1];
    printf("misuse %s: not caught, %u\n", what, (unsigned)strlen(p));
    return 0;
}
