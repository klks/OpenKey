/* SPDX-License-Identifier: MIT */
/* Every line is checked against the ones before: IDm, PMm, IC, systems, services, then the blocks in order. */
#include "felica_file.h"

#include <string.h>

#include "felica.h"
#include "text.h"

enum { F_IDM = 1, F_PMM = 2, F_IC = 4 };

static uint32_t spaced(char *out, const char *name, const uint8_t *p, uint32_t n)
{
    char hex[3 * 16 + 1];

    card_hex(hex, p, n, ' ');
    return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "%s: %s\n", name, hex);
}

uint32_t felica_file_line(const card_t *c, uint32_t i, char out[CARDFILE_LINE])
{
    const card_fel_t *f = &c->fel;
    char hex[3 * 16 + 1];

    switch (i) {
    case 0:
        return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "Filetype: " FELICA_TYPE "\n");
    case 1:
        return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "Version: 1\n");
    case 2:
        return spaced(out, "IDm", f->idm, FEL_ID);
    case 3:
        return spaced(out, "PMm", f->pmm, FEL_ID);
    case 4:
        return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "IC: %s\n", f->ic == FEL_IC_LITE_S ? "Lite-S" : "Standard");
    default:
        break;
    }
    i -= 5;
    if (i < f->systems) {
        card_hex(hex, f->sys_idm[i], FEL_ID, ' ');
        return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "System %u: %04X IDm %s\n", (unsigned)i, f->sys[i], hex);
    }
    i -= f->systems;
    if (i < f->services) {
        card_fel_service_t s = card_fel_service(c, i);
        return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "Service %u: %04X system %u %s %u%s%s\n", (unsigned)i, s.code,
                                     s.system, s.flags & FEL_SV_OPEN ? "open" : "locked", s.blocks,
                                     s.flags & FEL_SV_CUT ? " cut" : "", s.flags & FEL_SV_FAIL ? " error" : "");
    }
    i -= f->services;
    uint32_t service, block;
    const uint8_t *d;
    if (!fel_block_at(c, i, &service, &block, &d))
        return 0;
    card_hex(hex, d, 16, ' ');
    return (uint32_t)ok_snprintf(out, CARDFILE_LINE, "Block %u %X: %s\n", (unsigned)service, (unsigned)block, hex);
}

/* ---- reading ---- */

static const char *after(const char *s, const char *word)
{
    size_t n = strlen(word);

    return !strncmp(s, word, n) ? s + n : NULL;
}

/* exactly n hex bytes, one space between */
static bool bytes(const char *s, uint8_t *out, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        int hi = card_hex_digit(s[0]), lo = hi < 0 ? -1 : card_hex_digit(s[1]);
        if (lo < 0)
            return false;
        out[i] = (uint8_t)(hi << 4 | lo);
        s += 2;
        if (i + 1 < n && *s++ != ' ')
            return false;
    }
    return !*s;
}

/* a number up to most, in this base; *end after it */
static bool number(const char **s, uint32_t base, uint32_t most, uint32_t *out)
{
    uint32_t v = 0, n = 0;
    int d;

    while ((d = card_hex_digit(**s)) >= 0 && (uint32_t)d < base && n < 6) {
        v = v * base + (uint32_t)d;
        (*s)++;
        n++;
    }
    *out = v;
    return n && n < 6 && v <= most;
}

static bool word(const char **s, const char *w)
{
    const char *e = after(*s, w);

    if (!e)
        return false;
    *s = e;
    return true;
}

static const char *system_line(cardfile_t *p, const char *s)
{
    card_fel_t *f = &p->card->fel;
    uint32_t i, code;

    if (p->fel_services || !number(&s, 10, FEL_SYSTEMS - 1, &i) || i != f->systems || !word(&s, ": ") ||
        !number(&s, 16, 0xFFFF, &code) || !word(&s, " IDm ") || !bytes(s, f->sys_idm[i], FEL_ID))
        return "bad system line";
    f->sys[i] = (uint16_t)code;
    f->systems++;
    return NULL;
}

/* blocks: as many as the line says; the block lines are counted against it */
static const char *service_line(cardfile_t *p, const char *s)
{
    card_fel_t *f = &p->card->fel;
    uint32_t i, code, system, blocks;
    bool open;

    if (!f->systems || p->fel_used || !number(&s, 10, FEL_SERVICES - 1, &i) || i != f->services || !word(&s, ": ") ||
        !number(&s, 16, 0xFFFF, &code) || !word(&s, " system ") || !number(&s, 10, f->systems - 1u, &system))
        return "bad service line";
    open = word(&s, " open ");
    if ((!open && !word(&s, " locked ")) || !number(&s, 10, FEL_BLOCKS, &blocks) || (!open && blocks))
        return "bad service line";
    card_fel_service_t v = {.code = (uint16_t)code, .blocks = (uint16_t)blocks, .system = (uint8_t)system,
                            .flags = open ? FEL_SV_OPEN : 0};
    if (word(&s, " cut"))
        v.flags |= FEL_SV_CUT;
    if (word(&s, " error"))
        v.flags |= FEL_SV_FAIL;
    if (*s)
        return "bad service line";
    f->services++;
    card_fel_set(p->card, i, &v);
    return NULL;
}

/* the services before this one have all their blocks; on to it */
static bool filled(cardfile_t *p, uint32_t sv)
{
    for (; p->fel_at < sv; p->fel_at++, p->fel_got = 0) {
        if (card_fel_service(p->card, p->fel_at).blocks != p->fel_got)
            return false;
    }
    return true;
}

static const char *block_line(cardfile_t *p, const char *s)
{
    card_t *c = p->card;
    card_fel_t *f = &c->fel;
    uint32_t sv, b;
    uint8_t d[16];

    if (!f->services || !number(&s, 10, f->services - 1u, &sv) || !word(&s, " ") || !number(&s, 16, 0xFFFF, &b) ||
        !word(&s, ": ") || !bytes(s, d, 16))
        return "bad block line";
    card_fel_service_t v = card_fel_service(c, sv);
    if (f->ic == FEL_IC_LITE_S) {
        if (sv != 1 || b >= FEL_LITE_BLOCKS || card_byte_known(c, b * 16u) || p->fel_got >= v.blocks)
            return "bad block line";
        card_put(c, b * 16u, d, 16);
        p->fel_at = 1;
        p->fel_got++;
        return NULL;
    }
    /* the services one after the other, each from block 0 on */
    if (sv < p->fel_at)
        return "blocks out of order";
    if (!filled(p, sv))
        return "blocks missing";
    if (b != p->fel_got || p->fel_got >= v.blocks || p->fel_used >= card_fel_room(c))
        return "bad block line";
    if (!p->fel_got++) {
        v.first = p->fel_used;
        card_fel_set(c, sv, &v);
    }
    card_put(c, 16u * p->fel_used++, d, 16);
    return NULL;
}

const char *felica_file_take(cardfile_t *p, const char *s)
{
    card_fel_t *f = &p->card->fel;
    const char *v;

    if ((v = after(s, "IDm: ")) != NULL) {
        if (p->have & F_IDM || !bytes(v, f->idm, FEL_ID))
            return "bad IDm";
        p->have |= F_IDM;
    } else if ((v = after(s, "PMm: ")) != NULL) {
        if (p->have & F_PMM || !bytes(v, f->pmm, FEL_ID))
            return "bad PMm";
        p->have |= F_PMM;
    } else if ((v = after(s, "IC: ")) != NULL) {
        if (p->have & F_IC || (strcmp(v, "Lite-S") && strcmp(v, "Standard")))
            return "bad IC";
        f->ic = !strcmp(v, "Lite-S") ? FEL_IC_LITE_S : FEL_IC_OTHER;
        p->have |= F_IC;
    } else if (p->have != (F_IDM | F_PMM | F_IC)) {
        return "file incomplete";
    } else if ((v = after(s, "System ")) != NULL) {
        return system_line(p, v);
    } else if ((v = after(s, "Service ")) != NULL) {
        p->fel_services = true;
        return service_line(p, v);
    } else if ((v = after(s, "Block ")) != NULL) {
        return block_line(p, v);
    } else {
        return "unknown line";
    }
    return NULL;
}

const char *felica_file_done(cardfile_t *p)
{
    card_t *c = p->card;
    card_fel_t *f = &c->fel;

    if (p->have != (F_IDM | F_PMM | F_IC) || !f->systems)
        return "file incomplete";
    if (!filled(p, f->services))
        return "blocks missing";
    if (f->ic == FEL_IC_LITE_S && (f->services != 2 || card_fel_service(c, 0).code != FEL_LITE_RW ||
                                   card_fel_service(c, 1).code != FEL_LITE_RO || card_fel_service(c, 0).blocks))
        return "not the services of a Lite-S";
    c->kind = CARD_FELICA;
    c->id.uid_len = FEL_ID;
    memcpy(c->id.uid, f->idm, FEL_ID);
    return NULL;
}
