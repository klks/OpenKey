/* SPDX-License-Identifier: MIT */
/* What is answered about the card in memory, the readers and the measurements. */
#include "lf_em.h"
#include "cmd_int.h"

#include <stdio.h>

#include "card.h"
#include "cardmode.h"
#include "felica.h"
#include "memcard.h"
#include "nsc.h"
#include "cards.h"
#include "cmd_hts.h"
#include "lf_fdxb.h"
#include "lf_id.h"
#include "mfc.h"
#include "ntag.h"
#include "reading.h"
#include "t5577.h"
#include "text.h"

#define LINES_PER_STEP      8u   /* of the long answers */

static const char *card_state_name(read_state_t s)
{
    TEXTS static const char names[][TEXT_ROW(10)] = {"none", "searching", "reading", "done", "removed"};

    return names[s];
}

static void file_status(void)
{
    cards_op_t op = cards_op();

    if (cards_busy() && (op == CARDS_SAVE || op == CARDS_REPLACE || op == CARDS_RENAME || op == CARDS_DELETE))
        cmd_print(T("file saving"));
    else if (cards_failed())
        cmd_printfl(T("file error %s"), cards_error());
    else {
        cmd_put(T("file "));
        cmd_print(cards_file() ? cards_file() : T("none"));
    }
}

static void changed_status(void)
{
    cmd_printfl(T("changed %s"), memcard_changed() ? T("yes") : "no");
    file_status();
}

/* "-": not read, or not to be believed */
static void t55_status(const card_t *c)
{
    uint32_t unread, used = card_t55_used(c, &unread);
    int set = t55_settings(c->t55[T55_PAGE0], c->t55_known >> T55_PAGE0 & 1, c->periods,
                            c->t55_known & T55_TERMINATOR);
    char s[96];

    cmd_print(T("type T5577"));
    cmd_printfl(T("periods %u"), c->periods);
    if (set < 0)
        cmd_print(T("settings -"));
    else
        cmd_printfl(T("settings %s %08lX"), set ? T("factory") : T("changed"), (unsigned long)c->t55[T55_PAGE0]);
    if (unread == 7)
        cmd_print(T("blocks in use -"));
    else if (unread)
        cmd_printfl(T("blocks in use %lu of 7, %lu not read"), (unsigned long)used, (unsigned long)unread);
    else
        cmd_printfl(T("blocks in use %lu of 7"), (unsigned long)used);
    t55_made_t m;
    bool second = c->t55_known >> 1 & 1;
    t55_made(c->t55[0], second ? c->t55[1] : 0, &m);
    cmd_printfl(T("maker %02X %s"), m.maker, t55_maker(m.maker));
    cmd_printfl(T("type %u revision %u"), m.type, m.revision);
    cmd_printfl(T("year %u quarter %u"), m.year, m.quarter);
    if (second)
        cmd_printfl(T("lot %u wafer %u die %u"), m.lot, m.wafer, m.die);
    else
        cmd_print(T("lot - wafer - die -"));
    size_t o = (size_t)ok_snprintf(s, sizeof s, T("page0"));
    for (uint32_t i = T55_PAGE0; i < T55_WORDS; i++) {
        if (c->t55_known >> i & 1)
            o += (size_t)ok_snprintf(s + o, sizeof s - o, " %08lX", (unsigned long)c->t55[i]);
        else
            o += (size_t)ok_snprintf(s + o, sizeof s - o, " -");
    }
    cmd_print(s);
}

static uint32_t services_of; /* the card whose services are being said */

/* up to the services: they take several rounds */
static void felica_status(const card_t *c)
{
    const card_fel_t *f = &c->fel;
    char hex[2 * FEL_ID + 1], s[64];

    cmd_printfl(T("type %s"), fel_ic_name(c));
    card_hex(hex, f->idm, FEL_ID, 0);
    cmd_printfl("idm %s", hex);
    card_hex(hex, f->pmm, FEL_ID, 0);
    cmd_printfl("pmm %s", hex);
    cmd_printfl(T("ic %02X rom %02X"), f->pmm[1], f->pmm[0]);
    int n = ok_snprintf(s, sizeof s, T("systems"));
    for (uint32_t i = 0; i < f->systems; i++)
        n += ok_snprintf(s + n, sizeof s - (size_t)n, " %04X", f->sys[i]);
    cmd_print(s);
    services_of = memcard_generation();
}

bool cmd_card_services(void)
{
    const card_t *c = memcard();
    const card_fel_t *f = &c->fel;

    if (c->kind != CARD_FELICA || services_of != memcard_generation()) { /* another card by now */
        cmd_done(T("stopped"));
        return true;
    }
    for (uint32_t n = 0; cmd_next < f->services && n < LINES_PER_STEP; cmd_next++, n++) {
        card_fel_service_t v = card_fel_service(c, cmd_next);
        cmd_printfl(T("service %04X system %u %s %u blocks%s%s"), v.code, v.system,
                    v.flags & FEL_SV_OPEN ? T("open") : T("locked"), v.blocks, v.flags & FEL_SV_CUT ? T(", cut") : "",
                    v.flags & FEL_SV_FAIL ? T(", stopped by an error") : "");
    }
    if (cmd_next < f->services)
        return false;
    if (f->more)
        cmd_printfl(T("more services than %u"), FEL_SERVICES);
    cmd_printfl(T("read %lu blocks, %lu services locked"), (unsigned long)fel_blocks_read(c),
                (unsigned long)fel_locked(c));
    if (memcard_from_reader())
        cmd_printfl(T("side %s"), card_side_name(c->side));
    if (reading_partial())
        cmd_print(T("partial"));
    changed_status();
    cmd_done(NULL);
    return true;
}

/* service, block, 16 bytes */
static void felica_line(const card_t *c, uint32_t k)
{
    uint32_t s, b;
    const uint8_t *d;
    char hex[2 * 16 + 1];

    if (fel_block_at(c, k, &s, &b, &d)) {
        card_hex(hex, d, 16, 0);
        cmd_printfl("%04X %lX %s", card_fel_service(c, s).code, (unsigned long)b, hex);
    }
}

bool cmd_card_status(void)
{
    const card_t *c = memcard();
    read_state_t st = reading_state();
    char hex[3 * ISO_UID_MAX + 1];

    cmd_printfl(T("state %s"), card_state_name(st));
    if (st == READ_NONE || st == READ_SEARCHING) {
        file_status();
        return true;
    }
    if (c->kind == CARD_T5577) {
        t55_status(c);
        changed_status();
        return true;
    }
    if (c->kind == CARD_EM4100) {
        cmd_print(T("type EM4100"));
        card_hex(hex, c->em_id, EM4100_ID, 0);
        cmd_printfl("id %s", hex);
        cmd_printfl(T("decimal %010lu"), (unsigned long)card_em_decimal(c));
        cmd_printfl(T("number %03u,%05lu"), c->em_id[2], (unsigned long)card_em_number(c));
        if (c->khz_high)
            cmd_printfl(T("answers %u-%u"), c->khz_low, c->khz_high);
        else
            cmd_print(T("answers none"));
        uint32_t from = c->khz_high ? lf_made_from(c->khz_low, c->khz_high) : 0;
        if (from && from != c->khz_high) /* as measured it can only be told so far */
            cmd_printfl(T("made_for %u-%u"), (unsigned)from, c->khz_high);
        else if (c->khz)
            cmd_printfl(T("made_for %u"), from ? (unsigned)from : c->khz);
        else
            cmd_print(T("made_for none"));
        cmd_printfl(T("periods %u"), c->periods);
        changed_status();
        return true;
    }
    if (c->kind == CARD_NSC) {
        cmd_print(T("type NSC"));
        card_hex(hex, c->em_id, EM4100_ID, 0);
        cmd_printfl("id %s", hex);
        cmd_printfl(T("decimal3 %08lu"), (unsigned long)(card_em_decimal(c) & 0xFFFFFFu)); /* last 3 bytes */
        cmd_printfl(T("decimal4 %010lu"), (unsigned long)card_em_decimal(c));
        if (memcard_from_reader())
            cmd_print(T("side back"));
        changed_status();
        return true;
    }
    if (card_is_id(c)) {
        uint8_t data[LFID_BYTES];
        char text[2 * LFID_BYTES + 1];
        card_hex(text, data, lfid_bytes(c, data), 0);
        cmd_printfl(T("type %s"), lfid_name(c->kind));
        cmd_printfl(T("periods %u"), c->periods);
        cmd_printfl(T("data %s"), text);
        changed_status();
        return true;
    }
    if (c->kind == CARD_HID) {
        char bits[HID_DIGITS + 1];
        hid_hex(bits, c->hid);
        cmd_print(T("type HID"));
        cmd_printfl(T("bits %s"), bits);
        if (hid_is_26(c->hid)) {
            cmd_printfl(T("facility %u"), (unsigned)hid_facility(c->hid));
            cmd_printfl(T("number %u"), (unsigned)hid_number(c->hid));
        }
        changed_status();
        return true;
    }
    if (c->kind == CARD_FDXB) {
        char number[FDXB_DIGITS + 1];
        card_fdxb_digits(number, c->fdx_number);
        cmd_print(T("type FDX-B"));
        cmd_printfl(T("country %03u"), c->fdx_country);
        cmd_printfl(T("number %s"), number);
        cmd_printfl(T("animal %s"), c->fdx_animal ? T("yes") : "no");
        if (c->fdx_app)
            cmd_printfl(T("application %06lX"), (unsigned long)c->fdx_app);
        changed_status();
        return true;
    }
    if (c->kind == CARD_14443B) {
        char atqb[2 * ISO_B_ATQB + 1];
        cmd_print(T("type ISO 14443-B"));
        card_hex(hex, c->b.atqb + 1, ISO_B_PUPI, 0);
        cmd_printfl(T("pupi %s"), hex);
        card_hex(atqb, c->b.atqb, ISO_B_ATQB, 0);
        cmd_printfl(T("atqb %s"), atqb);
        if (c->b.has_number) {
            card_hex(hex, c->b.number, ISO_B_NUMBER, 0);
            cmd_printfl(T("number %s"), hex);
        }
        if (memcard_from_reader())
            cmd_printfl(T("side %s"), card_side_name(c->side));
        changed_status();
        return true;
    }
    if (c->kind == CARD_FELICA) {
        felica_status(c);
        return false;
    }
    if (c->kind == CARD_ULTRALIGHT) {
        nt_status(c, memcard_from_reader(), cmd_print);
        if (reading_partial())
            cmd_print(T("partial"));
        changed_status();
        return true;
    }
    if (c->kind == CARD_CLASSIC)
        cmd_printfl(T("type Mifare Classic %s%s"), mfc_types[c->type].name, card_plus_cpu(&c->id));
    else if (c->kind == CARD_OTHER && card_bare_name(&c->id))
        cmd_printfl(T("type %s"), card_bare_name(&c->id));
    else
        cmd_print(c->kind == CARD_OTHER ? T("type not supported") : T("type unknown"));
    card_hex(hex, c->id.uid, c->id.uid_len, 0);
    cmd_printfl(T("uid %s"), hex);
    card_hex(hex, c->id.atqa, 2, 0);
    cmd_printfl(T("atqa %s"), hex);
    cmd_printfl(T("sak %02X"), c->id.sak);
    if (memcard_from_reader())
        cmd_printfl(T("side %s"), card_side_name(c->side));
    if (c->kind == CARD_CLASSIC) {
        unsigned sectors = mfc_types[c->type].sectors;
        cmd_printfl(T("sectors %lu of %u read"), (unsigned long)mfc_sectors_read(c), sectors);
        cmd_printfl(T("keys %lu of %u found"), (unsigned long)mfc_keys_found(c), 2 * sectors);
        cmd_printfl(T("key B readable %lu"), (unsigned long)mfc_keys_readable(c));
        char list[MFC_LIST];
        mfc_gen1a_list(c, list);
        if (list[0])
            cmd_printfl(T("Gen1a: read without keys, sectors %.100s"), list);
        if (c->chip)
            cmd_printfl(T("chip %s"), mfc_chip_names[c->chip]);
        if (mfc_maker_sectors(c)) {
            mfc_maker_list(c, list);
            cmd_printfl(T("maker key sectors %.100s"), list);
            cmd_printfl(T("maker key sectors without keys %lu"), (unsigned long)mfc_maker_unkeyed(c));
        }
    }
    if (reading_partial())
        cmd_print(T("partial"));
    changed_status();
    return true;
}

/* sector, key A, key B, access bits */
static void key_line(const card_t *c, uint32_t s)
{
    char key[2][13] = {"-", "-"}, access[7] = "-";
    uint32_t t = (mfc_first_block(s) + mfc_blocks(s) - 1) * 16;

    for (uint32_t i = 0; i < 2; i++) {
        if (c->found[s] >> i & 1)
            card_hex(key[i], c->key[s][i], 6, 0);
    }
    if (card_byte_known(c, t + 6))
        card_hex(access, c->data + t + 6, 3, 0);
    cmd_printfl("%lu %s %s %s", (unsigned long)s, key[0], key[1], access);
}

static void data_line(const card_t *c, uint32_t block)
{
    char s[64];
    int n = ok_snprintf(s, sizeof s, "%lu", (unsigned long)block);

    for (uint32_t at = block * 16; at < block * 16 + 16; at++) {
        if (card_byte_known(c, at))
            n += ok_snprintf(s + n, sizeof s - (size_t)n, " %02X", c->data[at]);
        else
            n += ok_snprintf(s + n, sizeof s - (size_t)n, " ??");
    }
    cmd_print(s);
}

bool cmd_readers(void)
{
    const read_chip_t *chip = reading_chips();

    if (!chip) {
        cmd_done(T("stopped"));
        return true;
    }
    for (uint32_t i = 0; i < FM_READERS; i++)
        cmd_printfl(T("reader %lu version %02X %02X %02X fifo %s%s"), (unsigned long)i + 1, chip[i].version[0],
                    chip[i].version[1], chip[i].version[2], chip[i].fifo ? "ok" : T("failed"),
                    chip[i].card_mode == CM_YES ? T(" card mode yes") : chip[i].card_mode == CM_NO ? T(" card mode no") : "");
    cmd_done(NULL);
    return true;
}

/* false while there is more to send */
bool cmd_block_status(void)
{
    const read_block_t *b = reading_block();

    if (!b) {
        cmd_done(T("stopped"));
        return true;
    }
    const char *mark = b->terminator ? T(", terminator") : "";
    if (b->answered)
        cmd_printfl(T("word %08lX periods %lu %s, bit at %lu us, first edge %lu us%s"), (unsigned long)b->word,
                    (unsigned long)b->periods, b->inverted ? T("inverted") : T("upright"), (unsigned long)b->bit_us,
                    (unsigned long)b->edge_us, mark);
    else if (b->heard)
        cmd_printfl(T("heard %08lX periods %lu %s%s"), (unsigned long)b->word, (unsigned long)b->periods,
                    b->inverted ? T("inverted") : T("upright"), mark);
    else
        cmd_print(T("no answer"));
    const hts_heard_t *raw = reading_block_raw();
    if (raw && raw->edges)
        cmd_hts_heard(T("read"), raw, cmd_print);
    else if (raw)
        cmd_print(T("read: no edge"));
    cmd_done(NULL);
    return true;
}

static void em_half(const char *name, const lf_half_t *h)
{
    if (h->n)
        cmd_printfl(T("%s %lu us, %lu to %lu"), name, (unsigned long)(h->sum / h->n), (unsigned long)h->least,
                    (unsigned long)h->most);
    else
        cmd_printfl(T("%s none"), name);
}

bool cmd_em_status(void)
{
    const lf_em_t *m = reading_em();
    char id[2 * EM4100_ID + 1];

    if (!m) {
        cmd_done(T("stopped"));
        return true;
    }
    cmd_printfl(T("khz %u"), m->khz);
    if (m->tag.frames) {
        card_hex(id, m->tag.id, EM4100_ID, 0);
        cmd_printfl("id %s", id);
        cmd_printfl(T("periods %u"), m->tag.periods);
    } else {
        cmd_print(T("id none"));
    }
    cmd_printfl(T("frames %u"), m->tag.frames);
    cmd_printfl(T("misfit %lu"), (unsigned long)m->misfit);
    em_half(T("high"), &m->half[1]);
    em_half(T("low"), &m->half[0]);
    cmd_printfl(T("level %lu"), (unsigned long)m->level);
    cmd_done(NULL);
    return true;
}

bool cmd_tag_status(void)
{
    const read_tag_t *m = reading_tag();

    if (!m) {
        cmd_done(T("stopped"));
        return true;
    }
    if (!m->fdxb) {
        char bits[HID_DIGITS + 1];
        hid_hex(bits, m->data);
        cmd_printfl("pb3 %s", m->low ? T("low") : T("high"));
        cmd_printfl(T("bits %s"), m->found ? bits : T("none"));
    } else if (m->found) {
        char number[FDXB_DIGITS + 1];
        card_fdxb_digits(number, m->data & FDXB_NUMBER_MOST);
        cmd_printfl(T("country %03u"), (unsigned)(m->data >> 38) & 0x3FFu);
        cmd_printfl(T("number %s"), number);
        cmd_printfl(T("application %06lX"), (unsigned long)m->app);
    } else {
        cmd_print(T("number none"));
    }
    cmd_printfl(T("frames %lu"), (unsigned long)m->frames);
    cmd_printfl("%s %lu", m->fdxb ? T("crc errors") : T("bad pairs"), (unsigned long)m->bad);
    for (uint32_t k = 0; k < 2; k++) {
        const char *name = k ? T("long") : T("short");
        if (m->n[k])
            cmd_printfl("%s %lu us, %lu", name, (unsigned long)(m->sum[k] / m->n[k]), (unsigned long)m->n[k]);
        else
            cmd_printfl(T("%s none"), name);
    }
    cmd_done(NULL);
    return true;
}

bool cmd_lf_table(void)
{
    const read_lf_t *lf = reading_lf();

    if (!lf) {
        cmd_done(T("stopped"));
        return true;
    }
    if (!cmd_next)
        cmd_printfl(T("edges %lu lost %lu"), (unsigned long)lf->edges, (unsigned long)lf->lost);
    for (uint32_t n = 0; cmd_next < LF_BINS && n < LINES_PER_STEP; cmd_next++) {
        if (lf->bin[cmd_next]) {
            cmd_printfl("%lu us %u", (unsigned long)(cmd_next * LF_BIN_US), lf->bin[cmd_next]);
            n++;
        }
    }
    if (cmd_next < LF_BINS)
        return false;
    if (lf->longer)
        cmd_printfl(T("%lu us or more %lu"), (unsigned long)(LF_BINS * LF_BIN_US), (unsigned long)lf->longer);
    cmd_done(NULL);
    return true;
}

static void page_line(const card_t *c, uint32_t page)
{
    char s[32];
    int n = ok_snprintf(s, sizeof s, "%lu", (unsigned long)page);

    for (uint32_t at = page * 4; at < page * 4 + 4; at++) {
        if (card_byte_known(c, at))
            n += ok_snprintf(s + n, sizeof s - (size_t)n, " %02X", c->data[at]);
        else
            n += ok_snprintf(s + n, sizeof s - (size_t)n, " ??");
    }
    cmd_print(s);
}

bool cmd_card_lines(void)
{
    const card_t *c = memcard();
    bool keys = cmd_sending == OUT_KEYS;
    uint32_t most = 0;

    if (c->kind == CARD_CLASSIC) {
        uint32_t sectors = mfc_types[c->type].sectors;
        most = keys ? sectors : mfc_first_block(sectors - 1) + mfc_blocks(sectors - 1);
    } else if (c->kind == CARD_ULTRALIGHT && !keys) {
        most = c->nt.pages;
    } else if (c->kind == CARD_FELICA && !keys) {
        most = fel_blocks_read(c);
    }
    for (uint32_t n = 0; cmd_next < most && n < LINES_PER_STEP; cmd_next++, n++) {
        if (keys)
            key_line(c, cmd_next);
        else if (c->kind == CARD_ULTRALIGHT)
            page_line(c, cmd_next);
        else if (c->kind == CARD_FELICA)
            felica_line(c, cmd_next);
        else
            data_line(c, cmd_next);
    }
    if (cmd_next < most)
        return false;
    cmd_done(NULL);
    return true;
}

static void rats_print(void *ctx, const char *s)
{
    (void)ctx;
    cmd_print(s);
}

static void iso_side(const read_nsc_t *r)
{
    char hex[3 * 32 + 1];

    if (r->several && r->why == SEVERAL_OTHER) {
        card_hex(hex, r->other.uid, r->other.uid_len, 0);
        cmd_printfl(T("iso several: also uid %s"), hex);
    } else if (r->several) {
        cmd_print(T("iso several: collision"));
    }
    cmd_printfl(T("iso looks %u, none %u, collision %u"), r->looks, r->none, r->collisions);
    if (r->no_halt)
        cmd_print(T("iso ignores HALT"));
    if (!r->iso) {
        if (!r->several)
            cmd_print(T("iso none"));
    } else {
        card_hex(hex, r->id.uid, r->id.uid_len, 0);
        cmd_printfl(T("iso uid %s atqa %02X%02X sak %02X"), hex, r->id.atqa[0], r->id.atqa[1], r->id.sak);
        if (r->asked)
            iso_rats_say(&r->rats, rats_print, NULL);
    }
}

/* The ISO side (not for `nsc listen`), then the signal: the bits of the last try and its edge distances at 84 MHz */
bool cmd_nsc_status(void)
{
    const read_nsc_t *r = reading_nsc();
    char hex[3 * 32 + 1];

    if (!r) {
        cmd_done(T("stopped"));
        return true;
    }
    if (!r->chip) {
        cmd_done(T("the reader does not answer"));
        return true;
    }
    if (!r->listen)
        iso_side(r);
    nsc_stats_t s = nsc_stats();
    cmd_printfl(T("tries %lu with a frame %lu, edges %lu"), (unsigned long)s.tries, (unsigned long)s.good,
                (unsigned long)s.edges);
    if (s.repeats) {
        card_hex(hex, s.word, 8, 0);
        cmd_printfl(T("repeats %lu: %s"), (unsigned long)s.repeats, hex);
    }
    if (r->heard) {
        card_hex(hex, r->nsc_id, NSC_ID, 0);
        cmd_printfl("id %s", hex);
    } else {
        cmd_print(T("id none"));
    }
    uint8_t bits[24];
    uint32_t n = nsc_bits(s.at, s.edges, bits, sizeof bits);
    card_hex(hex, bits, (n + 7) / 8, 0);
    cmd_printfl(T("bits %lu %s"), (unsigned long)n, hex);
    for (uint32_t i = 1; i < s.edges && i <= 128; i += 16) {
        int at = 0;
        for (uint32_t k = i; k < i + 16 && k < s.edges; k++)
            at += ok_snprintf(hex + at, sizeof hex - (size_t)at, "%s%u", at ? " " : "", (uint16_t)(s.at[k] - s.at[k - 1]));
        cmd_print(hex);
    }
    cmd_done(NULL);
    return true;
}
