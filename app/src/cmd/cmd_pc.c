/* SPDX-License-Identifier: MIT */
#include "cmd_pc.h"

#include <stdio.h>
#include <string.h>

#include "card.h"
#include "cmd_int.h"
#include "pcraw.h"
#include "plat.h"
#include "text.h"

#define WORDS  10u
#define RAW    "hf raw <b|f> <hex> [crc] [bits=n] [keep] [nosel] [ok]"
#define BLOCK  "mf block read|write <b|f> <block> <a|b> <key> [<32 hex> [force] ok]"
#define GEN1A  "mf gen1a read <b|f> <block>"

static bool side(const char *s, uint8_t *reader)
{
    if (strcmp(s, "b") && strcmp(s, "f"))
        return false;
    *reader = *s == 'f';
    return true;
}

static bool block_number(const char *s, uint8_t *out)
{
    uint32_t v = 0;
    bool ok = cmd_number(s, 255, &v);

    *out = (uint8_t)v;
    return ok;
}

static const char *parse_raw(char *word[], uint32_t n, pcraw_job_t *j)
{
    if (n < 4 || !side(word[2], &j->reader))
        return RAW;
    j->op = PCRAW_FRAME;
    j->len = (uint8_t)cmd_hex(word[3], j->tx, 0, FM_TX_MAX);
    if (!j->len)
        return RAW;
    for (uint32_t i = 4; i < n; i++) {
        const char *w = word[i];
        if (!strcmp(w, "crc"))
            j->crc = true;
        else if (!strcmp(w, "keep"))
            j->keep = true;
        else if (!strcmp(w, "nosel"))
            j->nosel = true;
        else if (!strcmp(w, "ok"))
            j->ok = true;
        else if (!strncmp(w, "bits=", 5) && w[5] >= '1' && w[5] <= '8' && !w[6])
            j->bits = (uint8_t)((w[5] - '0') % 8);
        else
            return RAW;
    }
    if (j->crc && (j->bits || j->len > FM_TX_MAX - 2))
        return T("no CRC on a part byte, and at most 32 bytes with it");
    if (!j->ok && iso_pc_writes(j->tx, j->len, j->bits))
        return T("hf raw: writes to the card: add ok");
    return NULL;
}

static const char *parse_block(char *word[], uint32_t n, pcraw_job_t *j)
{
    bool write = n > 2 && !strcmp(word[2], "write");

    if (n < 7 || (!write && strcmp(word[2], "read")) || !side(word[3], &j->reader) || !block_number(word[4], &j->block) ||
        word[5][1] || !strchr("abAB", word[5][0]) || !cmd_hex(word[6], j->key, 6, 6))
        return BLOCK;
    j->slot = (word[5][0] | 0x20) == 'b';
    j->op = write ? PCRAW_WRITE : PCRAW_READ;
    if (!write)
        return n == 7 ? NULL : BLOCK;
    bool force = false;
    if (n < 8 || !cmd_hex(word[7], j->data, 16, 16))
        return BLOCK;
    for (uint32_t i = 8; i < n; i++) {
        if (!strcmp(word[i], "force"))
            force = true;
        else if (!strcmp(word[i], "ok"))
            j->ok = true;
        else
            return BLOCK;
    }
    if (!j->ok)
        return T("mf block write: writes to the card: add ok");
    bool trailer = j->block < 128 ? j->block % 4 == 3 : j->block % 16 == 15;
    if (!force && (!j->block || trailer))
        return T("block 0 and trailers need force");
    return NULL;
}

bool cmd_pc(char *line, const char **why)
{
    char *word[WORDS + 1] = {0};
    pcraw_job_t j = {0};

    /* cut up in place, so only a line that is ours */
    size_t first = strcspn(line, " \t");
    const char *second = line + first + strspn(line + first, " \t");
    size_t len = strcspn(second, " \t");
    if (first != 2 || (strncmp(line, "hf", 2) != 0 &&
                       (strncmp(line, "mf", 2) != 0 || !((len == 5 && !strncmp(second, "block", 5)) ||
                                                        (len == 5 && !strncmp(second, "gen1a", 5))))))
        return false;
    uint32_t n = cmd_words(line, word, WORDS + 1);
    bool hf = !strcmp(word[0], "hf");
    if (n > WORDS) {
        *why = T("too many words");
    } else if (hf) {
        *why = n > 1 && !strcmp(word[1], "raw") ? parse_raw(word, n, &j) : RAW;
    } else if (!strcmp(word[1], "block")) {
        *why = parse_block(word, n, &j);
    } else {
        j.op = PCRAW_GEN1A;
        *why = n == 5 && !strcmp(word[2], "read") && side(word[3], &j.reader) && block_number(word[4], &j.block)
                   ? NULL : GEN1A;
    }
    if (!*why)
        *why = pcraw_start(plat_millis(), &j);
    return true;
}

static void say_hex(void (*print)(const char *), const char *name, const uint8_t *p, uint32_t n)
{
    char s[8 + 2 * FM_RX_MAX];
    int at = ok_snprintf(s, sizeof s, "%s ", name);

    card_hex(s + at, p, n, 0);
    print(s);
}

static void say_frame(void (*print)(const char *), const pcraw_result_t *r)
{
    TEXTS static const char names[][TEXT_ROW(10)] = {"protocol", "parity", "crc", "collision", "overflow"};
    const fm_io_t *io = &r->io;
    char s[96];

    if (r->end == FM_DEAD) {
        print(T("reader silent"));
    } else if (r->end == FM_TIMEOUT) {
        print(T("no answer"));
    } else {
        uint32_t bits = io->rx_len * 8 - (io->rx_bits && io->rx_len ? 8u - io->rx_bits : 0u);
        const char *crc = io->rx_len <= 2 || io->rx_bits ? T("none") : iso_crc_ok(io->rx, io->rx_len) ? "ok" : T("bad");
        int at = ok_snprintf(s, sizeof s, T("rx %u bits %lu crc %s errors"), (unsigned)io->rx_len, (unsigned long)bits, crc);
        for (uint32_t i = 0; i < 5; i++) {
            if (io->errors >> i & 1)
                at += ok_snprintf(s + at, sizeof s - (size_t)at, " %s", names[i]);
        }
        if (!io->errors)
            ok_snprintf(s + at, sizeof s - (size_t)at, T(" none"));
        print(s);
        if (io->rx_len)
            say_hex(print, T("data"), io->rx, io->rx_len);
    }
    print(pcraw_held() ? T("field on") : T("field off"));
}

const char *cmd_pc_say(void (*print)(const char *))
{
    const pcraw_result_t *r = pcraw_result();
    const pcraw_job_t *j = pcraw_job();
    char s[64], uid[2 * ISO_UID_MAX + 1];

    if (r->why)
        return r->why;
    if (r->selected) {
        card_hex(uid, r->id.uid, r->id.uid_len, 0);
        ok_snprintf(s, sizeof s, T("card %s atqa %02X%02X sak %02X"), uid, r->id.atqa[0], r->id.atqa[1], r->id.sak);
        print(s);
    }
    if (j->op == PCRAW_FRAME)
        say_frame(print, r);
    else if (j->op == PCRAW_WRITE)
        print(T("written"));
    else
        say_hex(print, T("data"), r->data, 16);
    return NULL;
}
