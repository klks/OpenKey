/* SPDX-License-Identifier: MIT */
#include "boot.h"

#include <string.h>

#include "board.h"
#include "flash.h"
#include "image.h"
#include "state.h"

#define CHUNK OK_SPI_PAGE
#define STATE_TRIES 3u

bool ok_boot_state(uint8_t state, uint8_t attempts)
{
    for (uint32_t i = 0; i < STATE_TRIES; i++) {
        if (ok_state_write(state, attempts))
            return true;
    }
    return false;
}

static bool app_check(ok_image_header_t *hdr)
{
    return ok_image_check(ok_flash_read_app, 0, hdr);
}

/* running app -> PREVIOUS */
static bool save_previous(uint32_t len)
{
    uint8_t buf[CHUNK];
    ok_image_header_t h;

    board_show(BOARD_MSG_SAVING);
    for (uint32_t off = 0; off < len; off += CHUNK) {
        uint32_t n = len - off < CHUNK ? len - off : CHUNK;
        if (off % OK_SPI_SECTOR == 0 && !ok_spi_erase(OK_PREVIOUS_OFF + off))
            return false;
        ok_flash_read(OK_APP_BASE + off, buf, n);
        if (!ok_spi_program(OK_PREVIOUS_OFF + off, buf, n))
            return false;
    }
    return ok_image_check_spi(OK_PREVIOUS_OFF, &h);
}

/* slot -> app. The first word goes last, so a partial copy never looks startable. */
static bool install(uint32_t slot)
{
    uint8_t buf[CHUNK];
    uint32_t first = 0;
    ok_image_header_t h, app;

    if (!ok_image_check_spi(slot, &h))
        return false;
    /* there already: a state that could not be written must not flash it at every start */
    if (app_check(&app) && app.crc32 == h.crc32 && app.length == h.length)
        return true;
    for (uint32_t s = OK_FLASH_APP_SECTOR; s <= ok_flash_sector_of(OK_APP_BASE + h.length - 1); s++) {
        if (!ok_flash_erase(s))
            return false;
    }
    for (uint32_t off = 0; off < h.length; off += CHUNK) {
        uint32_t n = h.length - off < CHUNK ? h.length - off : CHUNK;
        if (!ok_spi_read(slot + off, buf, n))
            return false;
        if (off == 0) {
            memcpy(&first, buf, 4);
            memset(buf, 0xFF, 4);
        }
        if (!ok_flash_write(OK_APP_BASE + off, buf, n))
            return false;
    }
    return ok_flash_write(OK_APP_BASE, &first, 4) && app_check(0);
}

/* Put back a usable image. failed: CRC of an app that ran its trial out, else NULL. */
static bool restore(const uint32_t *failed)
{
    ok_image_header_t h;

    board_show(BOARD_MSG_RESTORING);
    if (ok_image_check_spi(OK_PREVIOUS_OFF, &h))
        return install(OK_PREVIOUS_OFF);
    if (ok_image_check_spi(OK_NEW_OFF, &h) && !(failed && h.crc32 == *failed))
        return install(OK_NEW_OFF);
    return false;
}

static ok_boot_action_t returned(void)
{
    ok_boot_state(OK_STATE_RETURNED, 0); /* if not: restore() finds the app in place */
    return OK_BOOT_APP;
}

ok_boot_action_t ok_boot_run(const ok_boot_in_t *in)
{
    ok_image_header_t app, slot;

    if (in->recovery_asked)
        return OK_BOOT_RECOVERY;

    bool app_ok = app_check(&app);

    /* no layout: the SPI flash is neither written nor trusted */
    if (!ok_layout_present())
        return app_ok ? OK_BOOT_APP : OK_BOOT_RECOVERY;

    ok_state_t st = ok_state_read();

    if (st.state == OK_STATE_WAITING) {
        /* a bad new image, or no backup of the old one: keep what runs */
        if (!ok_image_check_spi(OK_NEW_OFF, &slot) || (app_ok && !save_previous(app.length)))
            st.state = OK_STATE_RETURNED;
        else
            st.state = OK_STATE_INSTALLING;
        /* still "waiting" after an install, the new app would be saved as the previous one */
        if (!ok_boot_state(st.state, 0) && app_ok)
            return OK_BOOT_APP;
    }

    if (st.state == OK_STATE_INSTALLING) {
        board_show(BOARD_MSG_INSTALLING);
        if (install(OK_NEW_OFF)) {
            st.state = OK_STATE_TRIAL;
            st.attempts = 0;
            ok_boot_state(st.state, st.attempts); /* if not: "installing" is seen again */
        } else {
            st.state = OK_STATE_RETURNED;
            if (app_check(&app))
                return returned();
        }
        app_ok = app_check(&app);
    }

    if (st.state == OK_STATE_TRIAL && app_ok) {
        if (st.attempts < OK_TRIAL_ATTEMPTS) {
            ok_boot_state(OK_STATE_TRIAL, st.attempts + 1); /* uncounted: it starts all the same */
            return OK_BOOT_APP_TRIAL;
        }
        return restore(&app.crc32) ? returned() : OK_BOOT_RECOVERY;
    }

    if (app_ok)
        return OK_BOOT_APP;
    return restore(0) ? returned() : OK_BOOT_RECOVERY;
}
