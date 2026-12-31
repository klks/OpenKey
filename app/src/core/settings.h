/* SPDX-License-Identifier: MIT */
/* The user's settings, stored as a log in the "settings" area. No hardware of its own. */
#ifndef OK_APP_SETTINGS_H
#define OK_APP_SETTINGS_H

#include <stdbool.h>
#include <stdint.h>

/* dim and off in seconds, 0 = never; sound: SOUND_SET_*; battery: line in battery_types;
 * keymem: 1 on; mlock: MLOCK_* */
typedef enum {
    SET_BRIGHTNESS, SET_DIM, SET_OFF, SET_SOUND, SET_BATTERY, SET_PASSWORD, SET_KEYMEM, SET_MLOCK, SET_COUNT
} setting_t;
/* the password written T5577 tags get */
enum { PASSWORD_OFF, PASSWORD_MAKER, PASSWORD_OWN, PASSWORDS };
#define PASSWORD_MAKER_VALUE 0x19920427u /* docs/spec/lf_125k.md */
enum { SOUND_SET_ALL, SOUND_SET_RESULTS, SOUND_SET_OFF, SOUND_SETS };
/* M+ lock: which data blocks become read only, with block 0 (docs/WRITE.md) */
enum { MLOCK_NONE, MLOCK_OWN, MLOCK_ALL, MLOCKS };

extern const char *const settings_sound_names[SOUND_SETS]; /* in commands */
extern const char *const settings_password_names[PASSWORDS];
extern const char *const settings_mlock_names[MLOCKS];

#define SETTINGS_DELAY_MS   1000u
#define SETTINGS_MAGIC      0x45534B4Fu /* "OKSE" */
#define SETTINGS_VERSION    1u /* raised only when a byte changes its meaning, not for new ones */
#define SETTINGS_DATA       16u

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t length; /* bytes of data the writer knew */
    uint32_t seq;
    /* brightness u8, battery not chosen u8, dim u16, off u16, battery u8, sound u8, password u8, own set u8, own u32,
     * keymem u8, mlock u8 */
    uint8_t data[SETTINGS_DATA];
    uint32_t crc; /* of all fields above */
} settings_record_t;

_Static_assert(sizeof(settings_record_t) == 32, "settings record");

void settings_init(void); /* defaults without a layout or a record */
const char *settings_name(setting_t s);
int settings_find(const char *name); /* -1 if unknown */
uint32_t settings_get(setting_t s);
bool settings_set(setting_t s, uint32_t value, uint32_t now); /* false: not a value of it */
/* false: the battery kind is the default and nobody has set it */
bool settings_battery_chosen(void);
/* one step through the menu's values; wrap: from the last to the first */
void settings_turn(setting_t s, int dir, bool wrap, uint32_t now);
void settings_touch(uint32_t now); /* store again a moment later: the area may have been erased */
/* the own password; false: none was entered. PASSWORD_OWN can be chosen only with one */
bool settings_own(uint32_t *password);
void settings_set_own(uint32_t password, uint32_t now); /* and chooses it */
void settings_step(uint32_t now);
void settings_flush(void); /* now; before switching off or restarting */

#endif
