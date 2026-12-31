/* SPDX-License-Identifier: MIT */
/* The real pages with LVGL, the app's logic and the commands, on a panel in memory.
 * Arguments: folder with the test images, folder for the screenshots. */
#include "ui_test.h"
#include "lvgl_private.h"

long checks, failures;

static const char *images, *shots;

/* ---- the unit ---- */

void run_ms(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 10) {
        fake_now += 10;
        input_step(fake_now);
        for (ok_key_t k; input_next(&k);)
            ui_key(k);
        app_step(fake_now, true);
        ui_step(fake_now);
    }
}

/* as run_ms, for long waits */
void wait_s(uint32_t s)
{
    for (uint32_t i = 0; i < s * 10; i++) {
        fake_now += 100;
        app_step(fake_now, true);
        ui_step(fake_now);
    }
}

const char *say(const char *line)
{
    out_len = 0;
    out[0] = 0;
    while (*line)
        cmd_byte((uint8_t)*line++);
    cmd_byte('\n');
    while (cmd_busy())
        cmd_step();
    return out;
}

bool ok_answer(const char *s)
{
    size_t n = strlen(s);
    return n >= 4 && !strcmp(s + n - 4, "ok\r\n");
}

static void no_overlap(const char *where);

void press(const char *key)
{
    char line[40];

    snprintf(line, sizeof line, "key %s", key);
    CHECK(ok_answer(say(line)), "%s: %s", line, out);
    run_ms(150);
    no_overlap(line);
}

void open_page(const char *id)
{
    char line[40];

    snprintf(line, sizeof line, "open %s", id);
    CHECK(ok_answer(say(line)), "%s: %s", line, out);
    run_ms(150);
}

bool page_is(const char *id)
{
    return !strcmp(ui_page(), id);
}

bool shows(const char *part)
{
    return strstr(say("texts"), part) != NULL;
}

void power_on(void)
{
    if (lv_is_initialized())
        lv_deinit();
    input_init(0);
    app_init();
    cmd_init();
    ui_init();
    run_ms(200);
}

/* a set-up drive, made once and copied from then on */
static void with_drive(void)
{
    static uint8_t made[0x240000]; /* the firmware's part and the start of the drive */
    static bool have;

    if (have) {
        memcpy(spi, made, sizeof made);
        return;
    }
    app_init();
    app_setup();
    for (int i = 0; i < 100000 && job_running() != JOB_NONE; i++)
        app_step(fake_now += 10, true);
    memcpy(made, spi, sizeof made);
    have = true;
}

static uint8_t *file(const char *name, uint32_t *len)
{
    char path[1024];

    snprintf(path, sizeof path, "%s/%s", images, name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("cannot open %s\n", path);
        exit(2);
    }
    fseek(f, 0, SEEK_END);
    *len = (uint32_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *p = malloc(*len);
    if (fread(p, 1, *len, f) != *len)
        exit(2);
    fclose(f);
    return p;
}

void put_assets(void)
{
    static uint8_t *pack, *app;
    static uint32_t pack_len, app_len;

    if (!pack) {
        pack = file("assets.bin", &pack_len);
        app = file("ui_app.bin", &app_len);
    }
    memcpy(spi + OK_ASSETS_OFF, pack, pack_len);
    memcpy(iflash + (OK_APP_BASE - OK_FLASH_BASE), app, app_len);
}

/* a fresh flash */
void unit(bool layout, bool usb, uint32_t mv)
{
    fake_arm(-1, 0);
    memset(spi, 0xFF, sizeof spi);
    if (layout)
        with_drive();
    put_assets();
    fake_plat_reset();
    fake_rf_reset();
    fake_test_hw_reset();
    fake_freq_reset();
    fake_usb = usb;
    fake_mv = mv;
    fake_now = 1000;
    power_on();
}

static int32_t text_width(const char *s)
{
    lv_text_attributes_t a;

    lv_text_attributes_init(&a);
    return lv_text_get_width(s, (uint32_t)strlen(s), &font_16, &a);
}

/* a list row is a box with two labels: name and value */
static void rows_under(lv_obj_t *o, list_rows_t *r)
{
    uint32_t n = lv_obj_get_child_count(o);

    if (lv_obj_is_hidden(o))
        return;
    if (n == 2 && lv_obj_check_type(lv_obj_get_child(o, 0), &lv_label_class) &&
        lv_obj_check_type(lv_obj_get_child(o, 1), &lv_label_class)) {
        lv_obj_t *name = lv_obj_get_child(o, 0), *value = lv_obj_get_child(o, 1);
        const char *a = lv_label_get_text(name), *b = lv_label_get_text(value);
        lv_area_t box, x, y;

        lv_obj_get_coords(o, &box);
        lv_obj_get_coords(name, &x);
        lv_obj_get_coords(value, &y);
        r->rows++;
        if (*b && (x.x2 >= y.x1 || y.x2 > box.x2 || x.x1 < box.x1))
            r->overlaps++;
        if (text_width(a) > lv_area_get_width(&x) || text_width(b) > lv_area_get_width(&y))
            r->cut++;
        return;
    }
    for (uint32_t i = 0; i < n; i++)
        rows_under(lv_obj_get_child(o, (int32_t)i), r);
}

list_rows_t list_boxes(void)
{
    list_rows_t r = {0, 0, 0};

    lv_obj_update_layout(lv_screen_active());
    rows_under(lv_screen_active(), &r);
    return r;
}

/* on every picture and after every key */
static void no_overlap(const char *where)
{
    list_rows_t r = list_boxes();

    CHECK(!r.overlaps, "%s: %u rows with name and value overlapping", where, r.overlaps);
}

void shot(const char *name)
{
    char path[1024];

    lv_refr_now(NULL);
    no_overlap(name);
    snprintf(path, sizeof path, "%s/%s.rgb565", shots, name);
    FILE *f = fopen(path, "wb");
    if (!f) {
        CHECK(0, "cannot write %s", path);
        return;
    }
    fwrite(fake_panel, 1, sizeof fake_panel, f);
    fclose(f);
}

void send_file(const char *name, uint32_t most)
{
    char path[1024];
    static uint8_t sector[4096];

    snprintf(path, sizeof path, "%s/%s.uf2", images, name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("cannot open %s\n", path);
        exit(2);
    }
    for (uint32_t i = 0; i < most; i++) {
        memset(sector, 0, sizeof sector);
        if (!fread(sector, 1, sizeof sector, f))
            break;
        CHECK(app_usb_write(200 + i, sector), "usb write");
    }
    fclose(f);
}

/* ---- heap ---- */

static void test_heap(void)
{
    uint32_t used, peak, size, first = 0, least = ~0u, most = 0;

    unit(true, true, 3900);
    for (int round = 0; round < 50; round++) {
        for (uint32_t i = 0; i < ui_pages(); i++) {
            open_page(ui_page_id(i));
            press("DOWN");
        }
        open_page("home");
        ui_heap(&used, &peak, &size);
        if (!round)
            first = used;
        least = used < least ? used : least;
        most = used > most ? used : most;
    }
    ui_heap(&used, &peak, &size);
    /* the TLSF allocator's own bookkeeping can move by a block or so */
    CHECK(most - least <= 256 && used <= first + 256, "heap %u first, %u..%u, %u last", first, least, most, used);
    CHECK(peak < HEAP_MOST, "peak %u of %u", peak, size);
    printf("  heap (%u-bit pointers): %u on the menu after round 1, %u after round 50, peak %u of %u\n",
           (unsigned)(8 * sizeof(void *)), first, used, peak, size);
}

int main(int argc, char **argv)
{
    if (argc < 3)
        return 2;
    images = argv[1];
    shots = argv[2];
    fake_texts_need_pack = true; /* every unit here has the app's pack */
    test_heap(); /* first, so that the peak is of the pages alone */
    test_menu();
    test_pages();
    test_first_start();
    test_first_start_no_pack();
    test_update_pages();
    test_settings_page();
    test_list_part();
    test_screen_times();
    test_sounds();
    test_battery();
    test_read_pages();
    test_felica_pages();
    test_edit_pages();
    test_no_number_pages();
    test_t55_pages();
    test_lfx_pages();
    test_hitag_write_pages();
    test_nothing_runs();
    test_saved_pages();
    test_keys_back();
    test_hwtest_pages();
    test_hwtest_log_no_pack();
    test_wifi_pages();
    test_freq_page();
    test_big_number();
    test_write_pages();
    test_phone_pages();
    test_erase_pages();
    test_clone_pages();
    test_sim_pages();
    test_lf_pages();
    test_fonts();
    test_images();
    CHECK(!fake_rf_total() && !fake_freq_total(), "%u reader and %u frequency violations", (unsigned)fake_rf_total(),
          (unsigned)fake_freq_total());
    printf("  ui: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}
