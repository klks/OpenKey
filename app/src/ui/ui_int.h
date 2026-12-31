/* SPDX-License-Identifier: MIT */
/* What the pages share. Only for the ui*.c files. */
#ifndef OK_APP_UI_INT_H
#define OK_APP_UI_INT_H

#include "card.h"
#include "fonts.h"
#include "lvgl.h"
#include "ui.h"
#include "ui_list.h"
#include "write.h"

#define GROUND      0x101418
#define COIL        0x212831
#define TILE        0x212429
#define TEXT        0xEFF3F7
#define BRASS       0xEFB64A
#define RED         0xE5604D

#define MARGIN      8
#define HEADER      26
#define WIDE        ((int32_t)UI_WIDTH - 2 * MARGIN)

/* a page of text */
typedef struct {
    char title[32];
    char guide[72]; /* two short lines in place of the title, or none */
    char text[256];
    char red[200]; /* below the text: what forbids */
    char hint[56];
    int percent; /* -1: no bar */
} view_t;

typedef struct page page_t;

/* One set of widgets per kind; only the present page's exists. */
typedef struct {
    void (*build)(lv_obj_t *box);
    void (*refresh)(const page_t *p); /* redraws only what changed */
    void (*texts)(ui_print_t print);
} ui_kind_t;

struct page {
    const char *id, *title;
    const ui_kind_t *kind;
    void (*key)(ok_key_t k);
    void (*fill)(view_t *v); /* text pages */
    const ui_list_t *list;   /* list pages */
};

extern const ui_kind_t ui_view_kind, ui_menu_kind, ui_list_kind, ui_name_kind, ui_about_kind, ui_keytest_kind,
    ui_screentest_kind, ui_freq_kind, ui_sim_kind, ui_join_kind;
extern const ui_list_t ui_settings_list, ui_keys_list, ui_saved_list, ui_card_menu_list, ui_found_list, ui_test_list, ui_scan_list;

/* ui.c */
void ui_go(const char *id);
void ui_back(void); /* to the menu or the settings, wherever this page was opened from */
void ui_bare(lv_obj_t *o);
lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, uint32_t colour, int32_t x, int32_t y, int32_t w,
                   lv_text_align_t align);
void ui_set_text(lv_obj_t *l, const char *s);
void ui_show(lv_obj_t *o, bool yes);
void ui_say(ui_print_t print, const char *mark, const char *s);

/* ui_menu.c */
void ui_menu_init(void);
void ui_menu_key(ok_key_t k);

/* ui_settings.c */
void ui_settings_init(void);
void ui_settings_key(ok_key_t k);

/* ui_card.c */
void ui_card_init(void);
void ui_card_opened(const char *from, const char *id);
void ui_card_step(void);
void ui_read(void);                  /* a pass for a card, on its page */
void ui_detect(void);                /* a pass for all of them, on its page */
void ui_card_open(const char *file); /* a saved card into memory, asking first */
bool ui_card_from_saved(void);
void ui_card_fill(view_t *v);
void ui_card_key(ok_key_t k);
void ui_card_menu_key(ok_key_t k);
void ui_detect_key(ok_key_t k);
void ui_keys_key(ok_key_t k);

/* ui_edit.c */
extern const ui_kind_t ui_value_kind, ui_access_kind;
extern const ui_list_t ui_edit_list;
void ui_edit_init(void);
void ui_edit_opened(const char *from, const char *id);
void ui_edit_key(ok_key_t k);
void ui_value_key(ok_key_t k);
void ui_access_key(ok_key_t k);

/* ui_saved.c */
void ui_saved_init(void);
void ui_saved_opened(const char *from, const char *id); /* another page is shown */
void ui_saved_step(uint32_t now);
void ui_saved_save(void);    /* the card in memory, on card_name */
void ui_saved_replace(void); /* into the file it came from */
void ui_saved_rename(const char *file);
void ui_saved_key(ok_key_t k);
void ui_name_key(ok_key_t k);
void ui_delete_fill(view_t *v);
void ui_delete_key(ok_key_t k);
void ui_stem(const char *file, char *out, size_t size); /* a file name as shown */

/* ui_test_pages.c */
void ui_test_init(void);
void ui_test_opened(const char *from, const char *id); /* another page is shown */
void ui_test_step(uint32_t now);
void ui_test_key(ok_key_t k);
void ui_keytest_key(ok_key_t k);
void ui_screentest_key(ok_key_t k);
void ui_soundtest_fill(view_t *v);
void ui_soundtest_key(ok_key_t k);
void ui_cardtest_fill(view_t *v);
void ui_cardtest_key(ok_key_t k);

/* ui_write.c */
void ui_write(void);   /* WRITE: step 1, on its page */
const char *ui_write_note(void);
void ui_write_fill(view_t *v);
void ui_write_asks(write_state_t state); /* every fill of a write page */
void ui_write_key(ok_key_t k);

/* ui_write.c: the lines of a job on a text page, in parts; returns how many */
typedef void (*ui_lines_t)(void (*line)(void *ctx, const char *s, bool red), void *ctx);
uint32_t ui_parts(view_t *v, ui_lines_t lines, const char *note, uint32_t part);

/* ui_phone.c */
void ui_phone_start(void); /* from the card page */
void ui_phone_fill(view_t *v);
void ui_phone_key(ok_key_t k);
void ui_phone_add_fill(view_t *v);
void ui_phone_add_key(ok_key_t k);
void ui_phone_write_fill(view_t *v); /* of both writes, told apart by the page */
void ui_phone_write_key(ok_key_t k);

/* ui_erase.c */
void ui_erase_fill(view_t *v);
void ui_erase_key(ok_key_t k);

/* ui_clone.c */
void ui_clone_start(void);
void ui_clone_end(void);
bool ui_clone_on(void);
void ui_clone_step(void);      /* watches for the end of a detect */
bool ui_clone_back(void);      /* one step of the guide back; false: it was at the first */
void ui_clone_card(view_t *v); /* v->guide of the card page */
const char *ui_clone_found(void); /* the line of the detect page, NULL: none */
void ui_clone_write(view_t *v);

/* ui_freq.c */
void ui_freq_key(ok_key_t k);
void ui_freq_opened(const char *from, const char *id);

/* ui_sim.c */
void ui_sim_init(void);
void ui_sim_key(ok_key_t k);
void ui_sim_opened(const char *from, const char *id); /* another page is shown */

/* ui_capture.c */
void ui_capture_init(void);
void ui_capture_fill(view_t *v);
void ui_capture_key(ok_key_t k);
void ui_capture_opened(const char *from, const char *id); /* another page is shown */

/* ui_wifi.c */
void ui_wifi_opened(const char *from, const char *id); /* also when it is the same page */
void ui_wifi_fill(view_t *v);
void ui_wifi_key(ok_key_t k);
void ui_scan_key(ok_key_t k);
void ui_join_key(ok_key_t k);
void ui_net_fill(view_t *v); /* page "wifi_info" */
void ui_net_key(ok_key_t k);

/* ui_pages.c: an OK that erases, overwrites or restarts is taken only a while after the question */
#define ASK_WAIT_MS 600u   /* a double press does not confirm */
#define SEAL_WAIT_MS 1000u /* nor seal */
void ui_ask_now(void); /* a question is shown from now on; also by ui_pages_reset */
bool ui_may_confirm(uint32_t wait);
void ui_pages_reset(void); /* forget why an update was refused */
void ui_setup_fill(view_t *v);
void ui_setup_key(ok_key_t k);
void ui_format_fill(view_t *v);
void ui_format_key(ok_key_t k);
void ui_update_fill(view_t *v);
void ui_update_key(ok_key_t k);
void ui_about_fill(view_t *v);
void ui_recovery_fill(view_t *v);
void ui_recovery_key(ok_key_t k);
void ui_power_fill(view_t *v);
void ui_forget_fill(view_t *v);
void ui_forget_key(ok_key_t k);
void ui_back_key(ok_key_t k);

#endif
