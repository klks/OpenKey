/* SPDX-License-Identifier: MIT */
/* The menu's icons and the logo (icons.h). Their pixels are in the asset pack and read a few rows at a time;
 * without it they are left out, in the same room. */
#ifndef OK_APP_IMAGES_H
#define OK_APP_IMAGES_H

#include <stdbool.h>

#include "lvgl.h"

/* set in an image's header: data is a uint32_t, where its pixels start in the images section */
#define IMAGE_IN_PACK LV_IMAGE_FLAGS_USER1

void images_init(void);   /* after lv_init() */
bool images_update(void); /* looks for the pack's images; true if that changed them */
void images_step(void);   /* draws again what a busy flash left out */

#endif
