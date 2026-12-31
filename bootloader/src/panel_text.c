/* SPDX-License-Identifier: MIT */
#include "panel_text.h"

#include <string.h>

#include "font5x7.h"

const uint8_t panel_scale[3] = {2, 2, 1};

const char *const panel_lines[BOARD_MSG_COUNT][3] = {
    [BOARD_MSG_SAVING] = {"SAVING OLD", "FIRMWARE", "DO NOT SWITCH OFF"},
    [BOARD_MSG_INSTALLING] = {"INSTALLING", "UPDATE", "DO NOT SWITCH OFF"},
    [BOARD_MSG_RESTORING] = {"RESTORING", "FIRMWARE", "DO NOT SWITCH OFF"},
    [BOARD_MSG_RECOVERY] = {"RECOVERY DRIVE", "COPY OPENKEY.UF2", "HOLD RED TO SWITCH OFF"},
    [BOARD_MSG_WRITING] = {"WRITING", "", "DO NOT UNPLUG"},
    [BOARD_MSG_BAD_FILE] = {"BAD FILE", "COPY IT AGAIN", ""},
    [BOARD_MSG_DONE] = {"DONE", "RESTARTING", ""},
};

const uint8_t *panel_glyph(char c)
{
    const char *at = c ? strchr(font_chars, c) : NULL;

    return at ? font_rows[at - font_chars] : NULL;
}
