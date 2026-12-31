/* SPDX-License-Identifier: MIT */
/* The page "frequency" (docs/FREQUENCY.md). */
#include <stdio.h>
#include <string.h>

#include "freq.h"
#include "text.h"
#include "ui_int.h"

#define GREY    0x7A8088
#define LAST_Y  54
#define VALUE_Y 76
#define BAR_Y   166
#define HF_Y    200


static lv_obj_t *last_label, *number_label, *value_label, *usual_label, *level_label, *bar, *hf_name, *hf_label, *hint_label;
static bool number_grey;

static void freq_build(lv_obj_t *box)
{
    number_grey = false;
    lv_obj_t *t = ui_label(box, &font_16, BRASS, MARGIN, HEADER + 10, WIDE, LV_TEXT_ALIGN_LEFT);
    lv_label_set_text_static(t, "Frequency");
    last_label = ui_label(box, &font_14, GREY, MARGIN, LAST_Y, WIDE, LV_TEXT_ALIGN_CENTER);
    /* the whole width: the widest number leaves 8 px on each side */
    number_label = ui_label(box, &font_big, TEXT, 0, VALUE_Y, (int32_t)UI_WIDTH, LV_TEXT_ALIGN_CENTER);
    lv_label_set_long_mode(number_label, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_height(number_label, lv_font_get_line_height(&font_big));
    value_label = ui_label(box, &font_16, TEXT, MARGIN, VALUE_Y + 6, WIDE, LV_TEXT_ALIGN_CENTER);
    usual_label = ui_label(box, &font_14, TEXT, MARGIN, VALUE_Y + 42, WIDE, LV_TEXT_ALIGN_CENTER);
    level_label = ui_label(box, &font_14, TEXT, MARGIN, BAR_Y - 20, WIDE, LV_TEXT_ALIGN_LEFT);
    bar = lv_bar_create(box);
    ui_bare(bar);
    lv_obj_set_size(bar, WIDE, 12);
    lv_obj_set_pos(bar, MARGIN, BAR_Y);
    lv_obj_set_style_bg_color(bar, lv_color_hex(TILE), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, lv_color_hex(BRASS), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
    hf_name = ui_label(box, &font_14, BRASS, MARGIN, HF_Y, WIDE, LV_TEXT_ALIGN_LEFT);
    hf_label = ui_label(box, &font_16, TEXT, MARGIN, HF_Y + 20, WIDE, LV_TEXT_ALIGN_LEFT);
    hint_label = ui_label(box, &font_14, BRASS, MARGIN, 296, WIDE, LV_TEXT_ALIGN_CENTER);
}


static const char *usual(uint32_t khz10)
{
    if (khz10 >= 1240 && khz10 <= 1260)
        return T("Usual for 125 kHz tags");
    if (khz10 >= 1330 && khz10 <= 1355)
        return T("Animal tags");
    return T("Unusual frequency");
}

static void freq_refresh(const page_t *p)
{
    char value[64] = "", number[16] = "", level[16] = "";
    const char *use = "";
    bool grey = false;
    uint32_t percent = 0;
    freq_t f;

    (void)p;
    freq_get(&f);
    bool idle = f.state == FREQ_IDLE, running = f.state == FREQ_MEASURING;
    bool no_u8 = f.u8_known && !f.u8;
    bool lf_now = f.hz && running && f.age < FREQ_GONE_MS;
    bool hf_now = f.hf && running && f.hf_age < FREQ_GONE_MS;

    if (idle) {
        ok_snprintf(value, sizeof value, T("Hold the back of the unit\nto the reader. OK starts."));
    } else if (no_u8) {
        ok_snprintf(value, sizeof value, T("125 kHz needs the U8 circuit."));
    } else if (f.hz) {
        uint32_t khz10 = (f.hz + 50) / 100;
        grey = !lf_now;
        ok_snprintf(number, sizeof number, T("%lu.%lu kHz"), (unsigned long)(khz10 / 10),
                 (unsigned long)(khz10 % 10));
        use = usual(khz10);
        if (lf_now)
            percent = f.level >= FREQ_FULL ? 100 : f.level * 100 / FREQ_FULL;
    } else if (f.hf) {
        grey = !hf_now;
        ok_snprintf(number, sizeof number, T("13.56 MHz"));
    } else {
        ok_snprintf(value, sizeof value, T("No field"));
    }
    ui_set_text(value_label, value);
    ui_set_text(last_label, grey ? T("last") : "");
    if (grey != number_grey) { /* a style change redraws, also with the same colour */
        number_grey = grey;
        lv_obj_set_style_text_color(number_label, lv_color_hex(grey ? GREY : TEXT), 0);
    }
    ui_set_text(number_label, number);
    ui_set_text(usual_label, use);

    bool meter = !idle && !no_u8;
    ui_show(level_label, meter);
    ui_show(bar, meter);
    if (meter) {
        ok_snprintf(level, sizeof level, T("Level %lu %%"), (unsigned long)percent);
        ui_set_text(level_label, level);
        if (lv_bar_get_value(bar) != (int32_t)percent)
            lv_bar_set_value(bar, (int32_t)percent, LV_ANIM_OFF);
    }
    ui_set_text(hf_name, idle ? "" : T("13.56 MHz"));
    ui_set_text(hf_label, idle ? ""
                          : f.no_reader ? T("No reader chip")
                          : hf_now ? T("Reader is calling cards") : T("Not noticed"));
    ui_set_text(hint_label, running ? T("OK stop    BACK stop") : T("OK start    BACK"));
}

static void freq_texts(ui_print_t print)
{
    ui_say(print, "  ", T("Frequency"));
    ui_say(print, "  ", lv_label_get_text(last_label));
    ui_say(print, "  ", lv_label_get_text(number_label));
    ui_say(print, "  ", lv_label_get_text(value_label));
    ui_say(print, "  ", lv_label_get_text(usual_label));
    if (!lv_obj_is_hidden(level_label))
        ui_say(print, "  ", lv_label_get_text(level_label));
    ui_say(print, "  ", lv_label_get_text(hf_name));
    ui_say(print, "  ", lv_label_get_text(hf_label));
    ui_say(print, "  ", lv_label_get_text(hint_label));
}

const ui_kind_t ui_freq_kind = {freq_build, freq_refresh, freq_texts};

void ui_freq_key(ok_key_t k)
{
    if (k == K_OK || k == K_DETECT) {
        if (freq_busy())
            freq_stop();
        else
            freq_start();
    } else if (k == K_BACK) {
        if (freq_busy())
            freq_stop();
        else
            ui_back();
    }
}

void ui_freq_opened(const char *from, const char *id)
{
    if (!strcmp(id, "frequency"))
        freq_reset();
    else if (!strcmp(from, "frequency"))
        freq_stop(); /* it only measures on its page */
}
