/* SPDX-License-Identifier: MIT */
#include "battery.h"

/* the first one is the default; the stored setting is the line number */
const battery_type_t battery_types[] = {
    /* name, label, low, empty, update, most */
    {"lipo", "LiPo (X6)", 3500, 3300, 3600, 4500},
    {"aa", "4x AA (X100)", 4100, 3700, 4400, 0},
};
const uint32_t battery_type_count = sizeof battery_types / sizeof battery_types[0];
