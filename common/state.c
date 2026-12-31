/* SPDX-License-Identifier: MIT */
#include "state.h"

#include <stddef.h>
#include <string.h>

#include "crc32.h"
#include "ok_spi.h"

static ok_layout_t layout_expected(void)
{
    static const ok_area_t areas[OK_AREA_COUNT] = {
#define OK_AREA_ENTRY(name, off, size) {(off), (size)},
        OK_AREA_TABLE(OK_AREA_ENTRY)
#undef OK_AREA_ENTRY
    };
    ok_layout_t l = {.magic = OK_LAYOUT_MAGIC, .version = OK_LAYOUT_VERSION, .count = OK_AREA_COUNT};
    memcpy(l.area, areas, sizeof areas);
    l.crc = ok_crc32(0, &l, offsetof(ok_layout_t, crc));
    return l;
}

bool ok_layout_present(void)
{
    ok_layout_t want = layout_expected(), have;

    for (uint32_t i = 0; i < 2; i++) {
        if (ok_spi_read(OK_LAYOUT_OFF + i * OK_SPI_SECTOR, &have, sizeof have) &&
            memcmp(&have, &want, sizeof have) == 0)
            return true;
    }
    return false;
}

bool ok_layout_create(void)
{
    ok_layout_t l = layout_expected();

    /* stale state records must not survive into the new layout */
    for (uint32_t i = 0; i < 2; i++) {
        if (!ok_spi_erase(OK_STATE_OFF + i * OK_SPI_SECTOR))
            return false;
    }
    for (uint32_t i = 0; i < 2; i++) {
        uint32_t off = OK_LAYOUT_OFF + i * OK_SPI_SECTOR;
        if (!ok_spi_erase(off) || !ok_spi_program(off, &l, sizeof l))
            return false;
    }
    return ok_layout_present();
}

/* index of the newest valid copy, or -1 */
static int newest(ok_state_t *out)
{
    int best = -1;
    ok_state_t r;

    for (int i = 0; i < 2; i++) {
        if (!ok_spi_read(OK_STATE_OFF + i * OK_SPI_SECTOR, &r, sizeof r))
            continue;
        if (r.magic != OK_STATE_MAGIC || r.crc != ok_crc32(0, &r, offsetof(ok_state_t, crc)))
            continue;
        if (best < 0 || (int32_t)(r.seq - out->seq) > 0) {
            *out = r;
            best = i;
        }
    }
    return best;
}

ok_state_t ok_state_read(void)
{
    ok_state_t s = {.state = OK_STATE_NONE};

    if (!ok_layout_present() || newest(&s) < 0)
        s = (ok_state_t){.state = OK_STATE_NONE};
    return s;
}

bool ok_state_write(uint8_t state, uint8_t attempts)
{
    ok_state_t cur = {0};

    if (!ok_layout_present())
        return false;

    int i = newest(&cur);
    uint32_t off = OK_STATE_OFF + (i == 0 ? OK_SPI_SECTOR : 0);
    ok_state_t r = {.magic = OK_STATE_MAGIC, .seq = cur.seq + 1, .state = state, .attempts = attempts};
    r.crc = ok_crc32(0, &r, offsetof(ok_state_t, crc));

    return ok_spi_erase(off) && ok_spi_program(off, &r, sizeof r);
}
