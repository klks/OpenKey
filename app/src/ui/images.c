/* SPDX-License-Identifier: MIT */
#include "images.h"

#include "assets.h"
#include "fonts.h"
#include "ok_layout.h"
#include "ok_spi.h"
#include "src/image/lv_image_decoder_private.h"

static uint32_t images_at, images_len; /* the images section in the SPI flash; 0: none */
static lv_draw_buf_t rows;             /* the rows being drawn, in the buffer of the glyphs */
static bool left_out;                  /* the flash did not answer */

static uint32_t start_of(const lv_image_dsc_t *i)
{
    return *(const uint32_t *)(const void *)i->data;
}

/* Yes without a pack too: LVGL's own decoder would draw what data points to. */
static lv_result_t image_info(lv_image_decoder_t *decoder, lv_image_decoder_dsc_t *d, lv_image_header_t *header)
{
    const lv_image_dsc_t *i = d->src;

    (void)decoder;
    if (d->src_type != LV_IMAGE_SRC_VARIABLE || !(i->header.flags & IMAGE_IN_PACK))
        return LV_RESULT_INVALID;
    *header = i->header;
    return LV_RESULT_OK;
}

static lv_result_t image_open(lv_image_decoder_t *decoder, lv_image_decoder_dsc_t *d)
{
    const lv_image_dsc_t *i = d->src;
    uint32_t at = start_of(i);

    (void)decoder;
    return images_at && at <= images_len && i->data_size <= images_len - at ? LV_RESULT_OK : LV_RESULT_INVALID;
}

/* the next rows of the wanted part, whole rows; LVGL draws them before it asks for more */
static lv_result_t image_rows(lv_image_decoder_t *decoder, lv_image_decoder_dsc_t *d, const lv_area_t *wanted,
                              lv_area_t *got)
{
    const lv_image_dsc_t *i = d->src;
    uint32_t size, w = i->header.w;
    uint8_t *buf = fonts_buffer(&size);
    int32_t y = got->x1 == LV_COORD_MIN ? wanted->y1 : got->y2 + 1;
    int32_t n = LV_MIN(wanted->y2 - y + 1, (int32_t)(size / w));

    (void)decoder;
    if (n <= 0)
        return LV_RESULT_INVALID; /* all drawn */
    if (!assets_read(images_at + start_of(i) + (uint32_t)y * w, buf, (uint32_t)n * w)) {
        left_out = true;
        return LV_RESULT_INVALID;
    }
    rows.header = i->header;
    rows.header.h = (uint16_t)n;
    rows.data_size = (uint32_t)n * w;
    rows.data = buf;
    d->decoded = &rows;
    *got = (lv_area_t){0, y, (int32_t)w - 1, y + n - 1};
    return LV_RESULT_OK;
}

void images_init(void)
{
    lv_image_decoder_t *d = lv_image_decoder_create(); /* asked before LVGL's own */

    lv_image_decoder_set_info_cb(d, image_info);
    lv_image_decoder_set_open_cb(d, image_open);
    lv_image_decoder_set_get_area_cb(d, image_rows);
    left_out = false;
    images_update();
}

bool images_update(void)
{
    uint32_t off = 0, len = 0;

    if (!assets_section(OK_SECTION_IMAGES, &off, &len))
        off = len = 0;
    bool changed = off != images_at || len != images_len;
    images_at = off;
    images_len = len;
    return changed;
}

static lv_obj_tree_walk_res_t draw_again(lv_obj_t *o, void *unused)
{
    (void)unused;
    if (lv_obj_check_type(o, &lv_image_class))
        lv_obj_invalidate(o);
    return LV_OBJ_TREE_WALK_NEXT;
}

void images_step(void)
{
    if (!left_out || !ok_spi_ready(0))
        return;
    left_out = false;
    lv_obj_tree_walk(lv_screen_active(), draw_again, NULL);
}
