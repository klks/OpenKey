/* SPDX-License-Identifier: MIT */
/* The page simulate (docs/SIMULATE.md). Opening it starts nothing. */
#include <stdio.h>
#include <string.h>

#include "card.h"
#include "cardmode.h"
#include "cards.h"
#include "felica.h"
#include "lf_id.h"
#include "memcard.h"
#include "mfc.h"
#include "ntag.h"
#include "sim.h"
#include "sim_lf.h"
#include "sim_save.h"
#include "text.h"
#include "ui_int.h"

static lv_obj_t *title_label, *text_label, *big_label, *below_label, *hint_label;
#define BELOW_Y (HEADER + 150)
#define LINE    18

static const char *note; /* why a start was refused */
static bool to_card;     /* BACK leads there */

static void build(lv_obj_t *box)
{
    title_label = ui_label(box, &font_16, BRASS, MARGIN, HEADER + 10, WIDE, LV_TEXT_ALIGN_LEFT);
    text_label = ui_label(box, &font_16, TEXT, MARGIN, HEADER + 40, WIDE, LV_TEXT_ALIGN_LEFT);
    big_label = ui_label(box, &font_24, TEXT, 0, HEADER + 76, UI_WIDTH, LV_TEXT_ALIGN_CENTER);
    below_label = ui_label(box, &font_16, TEXT, MARGIN, BELOW_Y, WIDE, LV_TEXT_ALIGN_LEFT);
    hint_label = ui_label(box, &font_14, BRASS, MARGIN, 280, WIDE, LV_TEXT_ALIGN_CENTER);
}

/* an ISO 14443-A or FeliCa card: its name */
static void iso_name(const card_t *c, char *to, size_t size)
{
    if (c->kind == CARD_CLASSIC)
        ok_snprintf(to, size, T("Mifare Classic %s"), mfc_types[c->type].name);
    else if (c->kind == CARD_FELICA)
        ok_snprintf(to, size, "%s", fel_ic_name(c));
    else if (c->kind == CARD_ULTRALIGHT && c->nt.pages)
        ok_snprintf(to, size, "%s", nt_types[c->nt.type].name);
    else if (c->kind == CARD_ULTRALIGHT)
        ok_snprintf(to, size, T("Ultralight or NTAG"));
    else
        ok_snprintf(to, size, "%s", card_bare_name(&c->id) ? card_bare_name(&c->id) : T("ISO 14443-A"));
}

/* in large type: spaced if it fits a line, else in two */
static void iso_big(const card_t *c, char *to, size_t size)
{
    uint32_t n = c->id.uid_len;

    if (n <= 5) {
        card_hex(to, c->id.uid, n, ' ');
    } else if (n <= 7) {
        card_hex(to, c->id.uid, n, 0);
    } else {
        char hex[2 * ISO_UID_MAX + 1];
        card_hex(hex, c->id.uid, n, 0);
        ok_snprintf(to, size, "%.*s\n%s", (int)n, hex, hex + n);
    }
}

#define SYSTEMS_SHOWN 3u /* on its line */

static void felica_text(const card_t *c, const char *name, const char *carrier, char *to, size_t size)
{
    char idm[2 * FEL_ID + 1], pmm[2 * FEL_ID + 1], systems[SYSTEMS_SHOWN * 5 + 4] = "";
    size_t n = 0;

    card_hex(idm, c->fel.idm, FEL_ID, 0);
    card_hex(pmm, c->fel.pmm, FEL_ID, 0);
    for (uint32_t i = 0; i < c->fel.systems && i < SYSTEMS_SHOWN; i++)
        n += (size_t)ok_snprintf(systems + n, sizeof systems - n, " %04X", c->fel.sys[i]);
    ok_snprintf(to, size, T("%s\nIDm %s\nPMm %s\nSystem%s%s\n%s"), name, idm, pmm, n ? systems : " -",
                c->fel.systems > SYSTEMS_SHOWN ? " .." : "", carrier);
}

/* where the reader's writes are: "Saved:" and the file, or why not */
static void saved_text(char *to, size_t size)
{
    char name[CARDS_NAME_MAX + 1] = "";
    const char *why = sim_not_saved(), *file = sim_saved();

    if (file)
        ui_stem(file, name, sizeof name);
    if (why)
        ok_snprintf(to, size, T("Not saved:\n%s."), why);
    else if (file)
        ok_snprintf(to, size, T("Saved:\n%s"), name);
    else
        ok_snprintf(to, size, "%s", sim_busy() || !memcard_changed() ? "" : sim_save_last() ? T("Saving...") : T("Not saved."));
}

/* after a run in which a reader wrote */
static void changed_text(char *to, size_t size, const char *after)
{
    uint32_t n = sim_changed();
    char saved[64];

    saved_text(saved, sizeof saved);
    ok_snprintf(to, size,
                sim_pages() ? n == 1 ? T("%s%sReader changed %lu page.\n%s") : T("%s%sReader changed %lu pages.\n%s")
                : n == 1    ? T("%s%sReader changed %lu block.\n%s")
                            : T("%s%sReader changed %lu blocks.\n%s"),
                after ? after : "", after ? "\n" : "", (unsigned long)n, saved);
}

static void refresh(const page_t *p)
{
    const card_t *c = memcard();
    const char *why = sim_card_refused();
    bool nsc = c->kind == CARD_NSC, fdxb = c->kind == CARD_FDXB, hid = c->kind == CARD_HID, sending = sim_busy();
    bool fel = sim_felica(), iso = sim_iso_a() || fel;
    char text[200] = "", big[48] = "", below[160] = "", hint[56], number[FDXB_DIGITS + 1], hex[3 * EM4100_ID + 1];
    char carrier[24], bits[HID_DIGITS + 1], form[40] = "", content[24] = "", uid[3 * ISO_UID_MAX + 1], name[32] = "";
    char known[28] = "";
    int n;

    (void)p;
    if (nsc || iso)
        ok_snprintf(carrier, sizeof carrier, T("13.56 MHz"));
    else if (fdxb)
        ok_snprintf(carrier, sizeof carrier, T("134.2 kHz"));
    else
        ok_snprintf(carrier, sizeof carrier, T("%u kHz"), (unsigned)sim_carrier());
    if (!why) {
        card_fdxb_digits(number, c->fdx_number);
        card_hex(hex, c->em_id, EM4100_ID, ' ');
        hid_hex(bits, c->hid);
        if (hid && hid_is_26(c->hid))
            ok_snprintf(form, sizeof form, T("Facility %u\nNumber %u\n"), (unsigned)hid_facility(c->hid),
                     (unsigned)hid_number(c->hid));
        if (card_is_id(c))
            lfid_short(c, content, sizeof content);
        card_hex(uid, c->id.uid, c->id.uid_len, ' ');
        if (iso)
            iso_name(c, name, sizeof name);
    }
    if (why) {
        ok_snprintf(text, sizeof text, "%s", why);
        ok_snprintf(hint, sizeof hint, T("EDIT    BACK"));
    } else if (sending && iso) {
        uint32_t s = sim_seconds();
        cm_counts_t k;
        cm_counts(&k);
        ok_snprintf(text, sizeof text, T("Sending %s"), name);
        iso_big(c, big, sizeof big);
        if (!sim_card_mode())
            memset(&k, 0, sizeof k);
        n = ok_snprintf(below, sizeof below, "%s%s%lu:%02lu\n", carrier, sim_written() ? "   " : "\n",
                        (unsigned long)(s / 60), (unsigned long)(s % 60));
        char saved[64];
        saved_text(saved, sizeof saved);
        if (sim_sectors())
            ok_snprintf(below + n, sizeof below - (size_t)n, T("Selected: %lu\nLogins: %lu  Reads: %lu\nWritten: %lu  %s"),
                        (unsigned long)k.selects, (unsigned long)k.logins, (unsigned long)k.reads, (unsigned long)k.writes, saved);
        else if (!fel)
            n += ok_snprintf(below + n, sizeof below - (size_t)n, T("Selected: %lu"), (unsigned long)k.selects);
        if (fel)
            n += ok_snprintf(below + n, sizeof below - (size_t)n, T("Polled: %lu"), (unsigned long)k.polls);
        if (sim_pages() || sim_blocks())
            n += ok_snprintf(below + n, sizeof below - (size_t)n, T("\nReads: %lu"), (unsigned long)k.reads);
        if (!sim_sectors() && sim_written())
            ok_snprintf(below + n, sizeof below - (size_t)n, T("\nWritten: %lu  %s"), (unsigned long)k.writes, saved);
        ok_snprintf(hint, sizeof hint, T("OK stop    BACK"));
    } else if (sending) {
        uint32_t s = sim_seconds();
        ok_snprintf(text, sizeof text, nsc ? T("Sending NSC") : T("Sending"));
        if (fdxb)
            ok_snprintf(big, sizeof big, "%03u\n%s", c->fdx_country, number);
        else
            ok_snprintf(big, sizeof big, "%s", card_is_id(c) ? content : hid ? bits : hex);
        ok_snprintf(below, sizeof below, "%s\n%lu:%02lu%s", carrier, (unsigned long)(s / 60), (unsigned long)(s % 60),
                 nsc && !sim_card_mode() ? T("\nNot tested on a real reader.") : "");
        ok_snprintf(hint, sizeof hint, T("OK stop    BACK"));
    } else {
        if (fel)
            felica_text(c, name, carrier, text, sizeof text);
        else if (iso)
            ok_snprintf(text, sizeof text, T("%s\nUID %s\nATQA %02X %02X  SAK %02X\n%s"), name, uid, c->id.atqa[0],
                        c->id.atqa[1], c->id.sak, carrier);
        else if (nsc)
            ok_snprintf(text, sizeof text, T("NSC\nID %s\n%s"), hex, carrier);
        else if (fdxb)
            ok_snprintf(text, sizeof text, T("FDX-B\nCountry %03u\nNumber %s\n%s"), c->fdx_country, number, carrier);
        else if (hid)
            ok_snprintf(text, sizeof text, T("HID\n%s\n%s%s"), bits, form, carrier);
        else if (card_is_id(c))
            ok_snprintf(text, sizeof text, T("%s\n%u bytes, %u periods\n%s\n%s"), lfid_name(c->kind),
                     (unsigned)(4 * lfid_words(c)), c->periods, content + 4, carrier);
        else
            ok_snprintf(text, sizeof text, T("EM4100\nID %s\nDecimal %010lu\n< %s >\n%u periods per bit"), hex,
                     (unsigned long)card_em_decimal(c), carrier, c->periods);
        const char *after = sim_state() == SIM_ENDED     ? T("Ended after 5 minutes.")
                            : sim_state() == SIM_NO_CHIP ? T("The reader does not answer.")
                                                         : note;
        uint32_t pages = sim_pages() ? nt_pages_read(c) : 0;
        bool sectors = sim_sectors();
        if (pages && pages < c->nt.pages)
            ok_snprintf(known, sizeof known, T("%lu of %u pages known.\n"), (unsigned long)pages, c->nt.pages);
        if (sectors && mfc_sectors_read(c) < mfc_types[c->type].sectors)
            ok_snprintf(known, sizeof known, T("%lu of %u sectors known.\n"), (unsigned long)mfc_sectors_read(c),
                        (unsigned)mfc_types[c->type].sectors);
        const char *newer = sim_written() ? sim_save_newer() : NULL;
        const char *served = !sim_written() ? fel ? T("Blocks served, read only.\n") : T("Pages served, read only.\n")
                             : sectors      ? T("Sectors served,\na reader may write.\n")
                             : fel          ? T("Blocks served,\na reader may write.\n")
                                            : T("Pages served,\na reader may write.\n");
        if (sim_changed())
            changed_text(below, sizeof below, after);
        else if (newer)
            ok_snprintf(below, sizeof below, cards_file() ? T("%s%s%sA newer copy exists:\n%s") : T("%s%s%sA copy exists:\n%s"),
                        after ? after : "", after ? "\n" : "", served, newer);
        else
            ok_snprintf(below, sizeof below, "%s%s%s%s%s", after ? after : "", after ? "\n" : "",
                 pages || sectors || sim_blocks() ? served
                 : fel            ? T("IDm only, no blocks.\n")
                 : iso            ? T("Up to the selection only.\n") : "", known,
                 nsc && cm_known() != CM_YES ? T("Not tested on a real reader.") : T("Antenna on the back."));
        ok_snprintf(hint, sizeof hint, T("OK start    EDIT    BACK"));
    }
    ui_set_text(title_label, T("Simulate"));
    ui_set_text(text_label, text);
    ui_set_text(big_label, big);
    ui_set_text(below_label, below);
    lv_obj_set_y(below_label, !why && sim_written() ? BELOW_Y - LINE : BELOW_Y); /* six lines with a long file name */
    ui_set_text(hint_label, hint);
}

static void texts(ui_print_t print)
{
    ui_say(print, "  ", lv_label_get_text(title_label));
    ui_say(print, "  ", lv_label_get_text(text_label));
    ui_say(print, "  ", lv_label_get_text(big_label));
    ui_say(print, "  ", lv_label_get_text(below_label));
    ui_say(print, "  ", lv_label_get_text(hint_label));
}

const ui_kind_t ui_sim_kind = {build, refresh, texts};

void ui_sim_key(ok_key_t k)
{
    if (k == K_OK || k == K_SIMULATE) {
        note = NULL;
        if (sim_busy())
            sim_stop();
        else
            note = sim_start(false);
    } else if ((k == K_LEFT || k == K_RIGHT) && memcard()->kind == CARD_EM4100) {
        note = NULL;
        sim_stop();
        sim_next_carrier(k == K_RIGHT);
    } else if (k == K_EDIT && !sim_busy()) {
        ui_go("edit");
    } else if (k == K_BACK) {
        note = NULL;
        if (sim_busy())
            sim_stop();
        else if (to_card)
            ui_go("card");
        else
            ui_back();
    }
}

void ui_sim_init(void)
{
    note = NULL;
    to_card = false;
}

void ui_sim_opened(const char *from, const char *id)
{
    sim_save_look(!strcmp(id, "simulate"));
    if (!strcmp(id, "simulate")) {
        note = NULL;
        sim_probe();
        if (strcmp(from, "edit") != 0) {
            to_card = !strcmp(from, "card");
            sim_own_carrier();
        }
    }
    if (!strcmp(from, "simulate"))
        sim_stop(); /* it only sends on its page */
}
