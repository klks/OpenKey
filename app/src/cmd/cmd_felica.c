/* SPDX-License-Identifier: MIT */
/* `felica poll|read|tune|listen`: one Polling on the back, a read, the modulation registers; as a card, what a reader
 * sends. docs/READ.md. The answers are parsed by scripts: no T(). */
#include <string.h>

#include "app.h"
#include "card.h"
#include "cardmode.h"
#include "cmd_int.h"
#include "felica.h"
#include "plat.h"
#include "reading.h"
#include "text.h"

#define WORDS 9u

static const char usage[] = "felica poll [212|424], read <service> <block> [block] [block] [212|424], "
                            "tune [<27> <29> <26> <19>|first] [212|424], listen [<18> <19> <1C> <26>]";
static uint32_t told_at; /* while listening: the last line */

/* the speed as the last word, if it is one */
static uint32_t speed_of(char *word[], uint32_t n, fel_speed_t *speed)
{
    *speed = FEL_212;
    if (n && (!strcmp(word[n - 1], "212") || !strcmp(word[n - 1], "424"))) {
        *speed = word[n - 1][0] == '4' ? FEL_424 : FEL_212;
        n--;
    }
    return n;
}

/* 1 to 4 hex digits */
static bool hex16(const char *s, uint16_t *out)
{
    uint32_t v = 0, n = 0;

    for (; s[n] && n < 5; n++) {
        int d = card_hex_digit(s[n]);
        if (d < 0)
            return false;
        v = v << 4 | (uint32_t)d;
    }
    *out = (uint16_t)v;
    return n && n <= 4;
}

static const char *parse(char *line, read_fel_ask_t *a)
{
    char *word[WORDS + 1];
    uint32_t n = cmd_words(line, word, WORDS + 1);

    memset(a, 0, sizeof *a);
    a->system = FEL_SYS_ANY;
    if (n > WORDS || n < 2)
        return usage;
    if (!strcmp(word[1], "listen")) {
        uint8_t r[4];
        a->listen = true;
        a->receive = cm_fel_rx;
        if (n == 2)
            return NULL;
        if (n != 6)
            return usage;
        for (uint32_t i = 0; i < 4; i++) {
            if (!cmd_hex(word[2 + i], &r[i], 1, 1))
                return usage;
        }
        a->receive = (fel_receive_t){r[0], r[1], r[2], r[3]};
        return NULL;
    }
    n = speed_of(word, n, &a->speed);
    if (!strcmp(word[1], "poll"))
        return n == 2 ? NULL : usage;
    if (!strcmp(word[1], "read")) {
        if (n < 4 || n > 3 + FEL_READ_MAX || !hex16(word[2], &a->service))
            return usage;
        for (uint32_t i = 3; i < n; i++) {
            if (!hex16(word[i], &a->block[a->blocks++]))
                return usage;
        }
        return NULL;
    }
    if (strcmp(word[1], "tune") != 0)
        return usage;
    if (n == 3 && !strcmp(word[2], "first")) {
        a->tune = true;
        a->tuning = fel_tune_first;
        return NULL;
    }
    if (n == 2)
        return NULL;
    uint8_t v[4];
    if (n != 6)
        return usage;
    for (uint32_t i = 0; i < 4; i++) {
        if (!cmd_hex(word[2 + i], &v[i], 1, 1))
            return usage;
    }
    a->tune = true;
    a->tuning = (fel_tune_t){v[0], v[1], v[2], v[3]};
    return NULL;
}

bool cmd_felica(char *line, const char **why)
{
    read_fel_ask_t a;

    *why = parse(line, &a);
    if (*why)
        return false;
    if (app_busy() || !reading_felica(plat_millis(), &a)) {
        *why = T("busy");
        return false;
    }
    told_at = plat_millis();
    return true;
}

static void hex_line(const char *name, const uint8_t *p, uint32_t n)
{
    char hex[2 * 16 + 1];

    card_hex(hex, p, n, 0);
    cmd_printfl("%s %s", name, hex);
}

static void listen_say(const read_fel_t *f, const fel_receive_t *r)
{
    const cm_listen_t *l = cm_listened();

    if (!l) { /* something else was started before this was said */
        cmd_done(T("stopped"));
        return;
    }
    cmd_printfl("chip %02X", f->version);
    cmd_printfl("receive 18=%02X 19=%02X 1C=%02X 26=%02X", r->threshold, r->demod, r->miller, r->rfcfg);
    cmd_printfl("heard %lu", (unsigned long)l->heard);
    for (uint32_t i = 8; i--;) {
        if (l->error[i])
            cmd_printfl("error bit %lu: %u", (unsigned long)i, l->error[i]);
    }
    uint32_t kept = l->heard < CM_LISTEN_LAST ? l->heard : CM_LISTEN_LAST;
    for (uint32_t i = l->heard - kept; i < l->heard; i++) {
        char hex[2 * CM_LISTEN_DATA + 1];
        uint32_t at = i % CM_LISTEN_LAST, n = l->frame[at].level;
        card_hex(hex, l->frame[at].data, n < CM_LISTEN_DATA ? n : CM_LISTEN_DATA, 0);
        cmd_printfl("frame level %u error %02X%s%s", l->frame[at].level, l->frame[at].error, n ? " " : "", hex);
    }
    if (l->heard > 1)
        cmd_printfl("gap %lu us", (unsigned long)l->gap_us);
    cmd_done(NULL);
}

bool cmd_felica_say(void)
{
    const read_fel_t *f = reading_felica_result();
    const read_fel_ask_t *a = reading_felica_asked();

    if (reading_checking()) {
        if (a->listen && plat_millis() - told_at >= 1000) {
            told_at = plat_millis();
            cmd_printfl("listening");
        }
        return false;
    }
    if (!f) {
        cmd_done(T("stopped"));
        return true;
    }
    if (!f->chip) {
        cmd_printfl("chip %02X", f->version);
        cmd_done(T("reader 1 is no FM17550: no FeliCa"));
        return true;
    }
    if (a->listen) {
        listen_say(f, &a->receive);
        return true;
    }
    cmd_printfl("chip %02X", f->version);
    cmd_printfl("speed %s", a->speed == FEL_424 ? "424" : "212");
    cmd_printfl("tune 27=%02X 29=%02X 26=%02X 19=%02X", f->tuning.gsn, f->tuning.modgsp, f->tuning.rfcfg,
                f->tuning.demod);
    if (f->end == FEL_OK) {
        hex_line("idm", f->poll.idm, FEL_ID);
        hex_line("pmm", f->poll.pmm, FEL_ID);
        if (f->poll.has_req)
            cmd_printfl("system %02X%02X", f->poll.req[0], f->poll.req[1]);
        cmd_printfl("fifo %u errors %02X", f->rx.fifo, f->rx.errors);
    } else {
        cmd_printfl("poll %s fifo %u errors %02X", f->end == FEL_NONE ? "none" : f->end == FEL_BAD ? "bad" : "dead",
                    f->rx.fifo, f->rx.errors);
    }
    if (f->read) {
        cmd_printfl("read %04X status %02X %02X%s", a->service, f->status[0], f->status[1],
                    f->read_end == FEL_OK ? "" : f->read_end == FEL_NONE ? " none" : " bad");
        for (uint32_t i = 0; f->read_end == FEL_OK && !f->status[0] && i < a->blocks; i++) {
            char name[12];
            ok_snprintf(name, sizeof name, "block %X", a->block[i]);
            hex_line(name, f->data + 16 * i, 16);
        }
    }
    cmd_done(NULL);
    return true;
}
