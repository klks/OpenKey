/* SPDX-License-Identifier: MIT */
/* LVGL 9.6 for the app. Budget: docs/UI.md. Unused parts are off to keep the build small. */
#ifndef LV_CONF_H
#define LV_CONF_H

#define LV_COLOR_FORMAT_DEFAULT      LV_COLOR_FORMAT_RGB565
#define LV_MEM_SIZE                  (16 * 1024)
#define LV_DEF_REFR_PERIOD           33
#define LV_USE_OS                    LV_OS_NONE

#define LV_DRAW_SW_SUPPORT_RGB565             1
#define LV_DRAW_SW_SUPPORT_RGB565_SWAPPED     0
#define LV_DRAW_SW_SUPPORT_RGB565A8           0
#define LV_DRAW_SW_SUPPORT_RGB888             0
#define LV_DRAW_SW_SUPPORT_XRGB8888           0
#define LV_DRAW_SW_SUPPORT_ARGB8888           0
#define LV_DRAW_SW_SUPPORT_ARGB8888_PREMULTIPLIED 0
#define LV_DRAW_SW_SUPPORT_L8                 0
#define LV_DRAW_SW_SUPPORT_AL88               0
#define LV_DRAW_SW_SUPPORT_A8                 1
#define LV_DRAW_SW_SUPPORT_I1                 0
#define LV_DRAW_SW_COMPLEX                    1 /* rounded corners */

#define LV_USE_ASSERT_NULL           1
#define LV_USE_ASSERT_MALLOC         1
#define LV_USE_LOG                   0

/* the app's fonts read their glyphs from the asset pack (fonts.h); unscii stands in without it */
#ifndef LV_FONT_MONTSERRAT_14 /* the PC tests compare with it */
#define LV_FONT_MONTSERRAT_14        0
#endif
#define LV_FONT_UNSCII_8             1
#define LV_FONT_UNSCII_16            1
#define LV_FONT_CUSTOM_DECLARE       extern lv_font_t font_14;
#define LV_FONT_DEFAULT              &font_14

#define LV_USE_THEME_DEFAULT         0
#define LV_USE_THEME_SIMPLE          0
#define LV_USE_THEME_MONO            0
#define LV_USE_FLEX                  0
#define LV_USE_GRID                  0
#define LV_USE_OBSERVER              0

#define LV_USE_LABEL                 1
#define LV_USE_BAR                   1
#define LV_USE_ANIMIMG               0
#define LV_USE_ARC                   0
#define LV_USE_ARCLABEL              0
#define LV_USE_BUTTON                0
#define LV_USE_BUTTONMATRIX          0
#define LV_USE_CALENDAR              0
#define LV_USE_CANVAS                0
#define LV_USE_CHART                 0
#define LV_USE_CHECKBOX              0
#define LV_USE_DROPDOWN              0
#define LV_USE_IMAGE                 1
#define LV_USE_IMAGEBUTTON           0
#define LV_USE_KEYBOARD              0
#define LV_USE_LED                   0
#define LV_USE_LINE                  0
#define LV_USE_LIST                  0
#define LV_USE_LOTTIE                0
#define LV_USE_MENU                  0
#define LV_USE_MSGBOX                0
#define LV_USE_ROLLER                0
#define LV_USE_SCALE                 0
#define LV_USE_SLIDER                0
#define LV_USE_SPAN                  0
#define LV_USE_SPINBOX               0
#define LV_USE_SPINNER               0
#define LV_USE_SWITCH                0
#define LV_USE_TABLE                 0
#define LV_USE_TABVIEW               0
#define LV_USE_TEXTAREA              0
#define LV_USE_TILEVIEW              0
#define LV_USE_WIN                   0

#define LV_BUILD_EXAMPLES            0
#define LV_BUILD_DEMOS               0

#endif
