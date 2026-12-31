/* SPDX-License-Identifier: MIT */
#include "update.h"

#include <stddef.h>
#include <string.h>

#include "assets.h"
#include "sectors.h"
#include "image.h"
#include "ok_layout.h"
#include "ok_spi.h"
#include "plat.h"
#include "state.h"
#include "uf2.h"
#include "work.h"

#define STALL_MS      10000u
#define NO_PACK       "its asset pack is missing: copy the whole openkey.uf2"
#define BLOCKS_SECTOR (OK_SPI_SECTOR / OK_UF2_PAYLOAD)
#define SLOT_SECTORS  (OK_APP_MAX / OK_SPI_SECTOR)

_Static_assert(OK_SPI_SECTOR <= WORK_SIZE, "work area too small");

static struct {
    ok_uf2_rx_t rx;
    uint8_t again[OK_UF2_MAX_BLOCKS / 8]; /* arrived once more, same content */
    uint8_t erased[(SLOT_SECTORS + 7) / 8];
    update_state_t state;
    bool stalled, muted;
    bool checked, same; /* the app part is whole and sound; it is the running app */
    uint32_t last_ms, version, changes;
    uint32_t need; /* asset pack the new app needs */
    const char *reason;
} u;

static bool bit(const uint8_t *map, uint32_t n)
{
    return map[n / 8] & (1u << (n & 7));
}

static void set(uint8_t *map, uint32_t n)
{
    map[n / 8] |= (uint8_t)(1u << (n & 7));
}

void update_init(void)
{
    memset(&u, 0, sizeof u);
}

static void reset(void)
{
    ok_uf2_reset(&u.rx);
    memset(u.again, 0, sizeof u.again);
    assets_rx_reset();
    u.state = UPDATE_IDLE;
    u.stalled = u.muted = u.checked = false;
}

static void bad(const char *why)
{
    u.state = UPDATE_BAD;
    u.reason = why;
    u.changes++;
}

/* A new file. keep: blocks already seen again belong to it. */
static void restart(uint32_t blocks, bool keep)
{
    ok_uf2_reset(&u.rx);
    u.rx.blocks = blocks;
    for (uint32_t i = 0; keep && i < blocks; i++) {
        if (bit(u.again, i)) {
            set(u.rx.seen, i);
            u.rx.count++;
        }
    }
    memset(u.again, 0, sizeof u.again);
    memset(u.erased, 0, sizeof u.erased);
    u.state = UPDATE_RECEIVING;
    u.stalled = u.muted = u.checked = false;
    u.changes++;
}

static bool same_as_stored(uint32_t off, const uint8_t *data)
{
    uint8_t have[OK_UF2_PAYLOAD];

    return ok_spi_read(OK_NEW_OFF + off, have, sizeof have) && memcmp(have, data, sizeof have) == 0;
}

/* Erase the block's sector once per file, carrying over blocks that are already part of it. */
static bool erase_once(uint32_t off, uint32_t current)
{
    uint32_t s = off / OK_SPI_SECTOR, first = s * BLOCKS_SECTOR, base = OK_NEW_OFF + s * OK_SPI_SECTOR;

    if (bit(u.erased, s))
        return true;
    bool carry = false;
    for (uint32_t i = 0; i < BLOCKS_SECTOR; i++)
        carry |= first + i != current && first + i < u.rx.blocks && bit(u.rx.seen, first + i);
    uint8_t *old = carry ? work_take(WORK_UPDATE) : NULL;
    if (carry && !ok_spi_read(base, old, OK_SPI_SECTOR))
        return false;
    if (!ok_spi_erase(base))
        return false;
    for (uint32_t i = 0; carry && i < BLOCKS_SECTOR; i++) {
        uint32_t n = first + i;
        if (n != current && n < u.rx.blocks && bit(u.rx.seen, n) &&
            !ok_spi_program(base + i * OK_UF2_PAYLOAD, old + i * OK_UF2_PAYLOAD, OK_UF2_PAYLOAD))
            return false;
    }
    set(u.erased, s);
    return true;
}

/* The app part and the asset part together: offer, wait, refuse. */
static void decide(void)
{
    asset_rx_state_t a = assets_rx_state();

    if (a == ASSET_RX_BAD) {
        bad(assets_rx_reason());
        return;
    }
    if (!u.checked || a == ASSET_RX_RECEIVING) {
        u.state = UPDATE_RECEIVING;
        return;
    }
    if (u.need && !(a == ASSET_RX_DONE && assets_rx_id() == u.need) && assets_find(u.need) < 0) {
        u.state = UPDATE_RECEIVING; /* it may still come */
        return;
    }
    u.state = u.same && assets_rx_adopted() ? UPDATE_PACK : UPDATE_READY;
    u.changes++;
}

static void check(void)
{
    ok_image_header_t h, me;

    if (u.muted) {
        reset();
        return;
    }
    memset(u.again, 0, sizeof u.again);
    if (!ok_spi_read(OK_NEW_OFF + OK_HDR_OFFSET, &h, sizeof h))
        bad("flash error");
    else if (h.magic != OK_HDR_MAGIC || h.header_version != OK_HDR_VERSION)
        bad("not an OpenKey app");
    else if (h.board_id != OK_BOARD_ID)
        bad("made for another board");
    else if (h.length > u.rx.blocks * OK_UF2_PAYLOAD)
        bad("the file is cut short");
    else if (!ok_image_check_spi(OK_NEW_OFF, &h))
        bad("the file is damaged");
    else {
        plat_app_header(&me);
        u.checked = true;
        u.version = h.version;
        u.need = h.assets;
        u.same = me.magic == OK_HDR_MAGIC && me.length == h.length && me.crc32 == h.crc32;
        decide();
    }
}

/* the "new" area and the asset slots belong to the bootloader and the app on trial in these states */
static bool locked(void)
{
    uint8_t st = ok_state_read().state;

    if (st == OK_STATE_WAITING || st == OK_STATE_INSTALLING)
        return true;
    if (st == OK_STATE_TRIAL) {
        if (u.state != UPDATE_BAD)
            bad("just installed: copy it again");
        return true;
    }
    return false;
}

static void asset_block(const ok_uf2_block_t *b, uint32_t now)
{
    if (locked())
        return;
    asset_rx_result_t r = assets_rx_block(b, u.stalled);
    u.last_ms = now;
    if (r == ASSET_RX_IGNORED)
        return;
    if (u.stalled) {
        u.stalled = false;
        u.changes++;
    }
    if (r == ASSET_RX_FIRST) {
        if (u.state != UPDATE_RECEIVING && u.state != UPDATE_READY) { /* a new file */
            ok_uf2_reset(&u.rx);
            memset(u.again, 0, sizeof u.again);
            u.checked = u.muted = false;
        }
        u.state = UPDATE_RECEIVING;
        u.changes++;
    } else if (r == ASSET_RX_ENDED) {
        u.changes++;
        if (u.muted && u.checked)
            reset();
        else
            decide();
    }
}

void update_block(const uint8_t *block, uint32_t now)
{
    ok_uf2_block_t b;
    ok_uf2_rx_t probe;
    uint32_t off;

    /* most of what a PC writes is not ours */
    if (block[0] != 'U' || block[1] != 'F' || block[2] != '2' || block[3] != '\n')
        return;
    memcpy(&b, block, sizeof b);
    if (assets_rx_ours(&b)) {
        asset_block(&b, now);
        return;
    }
    ok_uf2_reset(&probe);
    if (ok_uf2_feed(&probe, &b, &off) == OK_UF2_REJECT)
        return;
    if (locked())
        return;

    bool same_count = u.rx.blocks == b.blocks;
    bool dup = same_count && bit(u.rx.seen, b.block);
    if (u.state == UPDATE_IDLE || u.state == UPDATE_BAD || u.state == UPDATE_PACK || !same_count ||
        (u.stalled && dup)) {
        bool muted = u.muted && !u.rx.blocks && !u.stalled; /* cancelled during the pack: the same file */
        restart(b.blocks, false);
        u.muted = muted;
    } else if (dup) {
        if (same_as_stored(off, b.data)) {
            set(u.again, b.block);
            u.last_ms = now;
            return;
        }
        restart(b.blocks, true); /* another file with the same block count */
    } else if (u.state == UPDATE_READY || u.checked) {
        restart(b.blocks, true);
    }
    u.last_ms = now;
    if (u.stalled) {
        u.stalled = false;
        u.changes++;
    }

    if (ok_uf2_feed(&u.rx, &b, &off) == OK_UF2_DUPLICATE)
        return;
    if (!erase_once(off, b.block) || !ok_spi_program(OK_NEW_OFF + off, b.data, OK_UF2_PAYLOAD)) {
        bad("flash error");
        return;
    }
    if (ok_uf2_complete(&u.rx))
        check();
}

void update_step(uint32_t now)
{
    if (u.state == UPDATE_RECEIVING && !u.stalled && (int32_t)(now - u.last_ms) > (int32_t)STALL_MS) {
        if (u.muted) {
            reset();
            return;
        }
        if (u.checked && assets_rx_state() != ASSET_RX_RECEIVING) { /* whole, but no pack came for it */
            bad(NO_PACK);
            return;
        }
        u.stalled = true;
        u.changes++;
    }
}

void update_drop(void)
{
    if (u.state == UPDATE_RECEIVING && !u.stalled)
        u.muted = true; /* the rest still arrives; it must not ask again */
    else
        reset();
}

const char *update_confirm(void)
{
    if (update_state() != UPDATE_READY)
        return "no update";
    uint8_t st = ok_state_read().state;
    if (st == OK_STATE_TRIAL)
        return "on trial, wait a moment";
    if (st == OK_STATE_WAITING || st == OK_STATE_INSTALLING)
        return "already installing";
    if (!ok_image_check_spi(OK_NEW_OFF, NULL)) {
        bad("the file is damaged");
        return u.reason;
    }
    if (u.need && assets_find(u.need) < 0) {
        bad(NO_PACK);
        return u.reason;
    }
    if (!ok_state_write(OK_STATE_WAITING, 0))
        return "flash error";
    return NULL;
}

update_state_t update_state(void)
{
    if (u.muted)
        return UPDATE_IDLE;
    return u.stalled ? UPDATE_BAD : u.state;
}

const char *update_reason(void)
{
    return u.stalled ? "the file is incomplete" : u.reason;
}

uint32_t update_version(void)
{
    return u.version;
}

uint32_t update_percent(void)
{
    uint32_t total = u.rx.blocks, got = u.rx.count;

    if (assets_rx_state() == ASSET_RX_RECEIVING) {
        total += assets_rx_blocks();
        got += assets_rx_count();
    }
    return total ? got * 100 / total : 0;
}

uint32_t update_changes(void)
{
    return u.changes;
}
