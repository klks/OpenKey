/* SPDX-License-Identifier: MIT */
#include "assets.h"

#include <stddef.h>
#include <string.h>

#include "crc32.h"
#include "ok_layout.h"
#include "ok_spi.h"
#include "plat.h"

#define SLOT_SECTORS (OK_ASSET_SLOT_SIZE / OK_SPI_SECTOR)
#define STAGE        OK_ASSET_MAX /* block 0 waits here until the pack is whole */
#define HDR_BYTES    offsetof(ok_asset_header_t, hcrc)
#define READY_US     1000u /* for one read */
#define BUSY_MS      100u  /* after a wait in vain, no waits for this long */

_Static_assert(OK_ASSET_HDR_SIZE == OK_UF2_PAYLOAD, "the header is block 0");
_Static_assert(STAGE % OK_SPI_SECTOR == 0 && STAGE + OK_SPI_SECTOR <= OK_ASSET_SLOT_SIZE, "staging sector");

static struct {
    uint32_t own, changes, busy_at;
    int slot; /* -1: none */
    bool busy;
} s = {.slot = -1};

static struct {
    asset_rx_state_t state;
    uint32_t blocks, count, id;
    int target;
    bool adopted;
    const char *reason;
    uint8_t seen[(ASSET_MAX_BLOCKS + 7) / 8];
    uint8_t erased[(SLOT_SECTORS + 7) / 8];
} rx;

static bool bit(const uint8_t *map, uint32_t n)
{
    return map[n / 8] & (1u << (n & 7));
}

static void set(uint8_t *map, uint32_t n)
{
    map[n / 8] |= (uint8_t)(1u << (n & 7));
}

static uint32_t slot_off(int i)
{
    return OK_ASSETS_OFF + (uint32_t)i * OK_ASSET_SLOT_SIZE;
}

static bool header_sound(const ok_asset_header_t *h)
{
    if (h->magic != OK_ASSET_MAGIC || h->version != OK_ASSET_VERSION || h->hcrc != ok_crc32(0, h, HDR_BYTES))
        return false;
    if (h->length < OK_ASSET_HDR_SIZE || h->length > OK_ASSET_MAX || h->count > OK_ASSET_SECTIONS || !h->id ||
        h->id == 0xFFFFFFFFu)
        return false;
    for (uint32_t i = 0; i < h->count; i++) {
        const ok_asset_section_t *t = &h->section[i];
        if (t->offset < OK_ASSET_HDR_SIZE || t->offset > h->length || t->length > h->length - t->offset)
            return false;
    }
    return true;
}

/* the contents after the header against its CRC */
static bool contents_sound(uint32_t base, const ok_asset_header_t *h)
{
    uint8_t buf[256];
    uint32_t crc = 0;

    for (uint32_t at = OK_ASSET_HDR_SIZE, n; at < h->length; at += n) {
        n = h->length - at < sizeof buf ? h->length - at : (uint32_t)sizeof buf;
        if (!ok_spi_read(base + at, buf, n))
            return false;
        crc = ok_crc32(crc, buf, n);
    }
    return crc == h->crc;
}

static bool slot_header(int i, ok_asset_header_t *h)
{
    return ok_spi_read(slot_off(i), h, sizeof *h) && header_sound(h);
}

int assets_find(uint32_t id)
{
    ok_asset_header_t h;

    for (int i = 0; id && i < (int)ASSET_SLOTS; i++) {
        if (slot_header(i, &h) && h.id == id && contents_sound(slot_off(i), &h))
            return i;
    }
    return -1;
}

void assets_init(uint32_t own)
{
    s.own = own;
    s.busy = false;
    s.slot = assets_find(own);
    s.changes++;
    assets_rx_reset();
}

bool assets_keeps(uint32_t off)
{
    ok_asset_header_t h;

    return s.slot >= 0 && off >= slot_off(s.slot) && slot_header(s.slot, &h) && off - slot_off(s.slot) < h.length;
}

bool assets_ok(void)
{
    return s.slot >= 0;
}

int assets_slot(void)
{
    return s.slot;
}

uint32_t assets_changes(void)
{
    return s.changes;
}

bool assets_section(uint32_t id, uint32_t *off, uint32_t *len)
{
    ok_asset_header_t h;

    if (s.slot < 0 || !slot_header(s.slot, &h))
        return false;
    for (uint32_t i = 0; i < h.count; i++) {
        if (h.section[i].id == id) {
            *off = slot_off(s.slot) + h.section[i].offset;
            *len = h.section[i].length;
            return true;
        }
    }
    return false;
}

bool assets_read(uint32_t off, void *buf, uint32_t len)
{
    uint32_t now = plat_millis();
    bool waited = !(s.busy && now - s.busy_at < BUSY_MS);

    if (!ok_spi_ready(waited ? READY_US : 0)) {
        if (waited) {
            s.busy = true;
            s.busy_at = now;
        }
        return false;
    }
    s.busy = false;
    return ok_spi_read(off, buf, len);
}

/* ---- receiving ---- */

bool assets_rx_ours(const ok_uf2_block_t *b)
{
    return b->magic0 == UF2_MAGIC_START0 && b->magic1 == UF2_MAGIC_START1 && b->magic_end == UF2_MAGIC_END &&
           (b->flags & UF2_FLAG_FAMILYID) && !(b->flags & (UF2_FLAG_NOFLASH | UF2_FLAG_CONTAINER)) &&
           b->family == OK_UF2_ASSET_FAMILY_ID && b->size == OK_UF2_PAYLOAD && b->blocks &&
           b->blocks <= ASSET_MAX_BLOCKS && b->block < b->blocks &&
           b->addr == OK_UF2_ASSET_BASE + b->block * OK_UF2_PAYLOAD;
}

void assets_rx_reset(void)
{
    memset(&rx, 0, sizeof rx);
    rx.target = -1;
}

static void rx_bad(const char *why)
{
    rx.state = ASSET_RX_BAD;
    rx.reason = why;
}

/* the slot for a new pack: not the own one; else an empty one; else not the one of the previous app */
static int target(void)
{
    ok_asset_header_t h;
    ok_image_header_t prev;
    int other = -1;

    if (s.slot >= 0)
        return (int)ASSET_SLOTS - 1 - s.slot;
    if (!ok_spi_read(OK_PREVIOUS_OFF + OK_HDR_OFFSET, &prev, sizeof prev) || prev.magic != OK_HDR_MAGIC)
        prev.assets = 0;
    for (int i = 0; i < (int)ASSET_SLOTS; i++) {
        if (!slot_header(i, &h))
            return i;
        if (other < 0 && h.id != prev.assets)
            other = i;
    }
    return other < 0 ? 0 : other;
}

static uint32_t where(uint32_t block)
{
    return block ? block * OK_UF2_PAYLOAD : STAGE;
}

static bool start(uint32_t blocks)
{
    assets_rx_reset();
    rx.state = ASSET_RX_RECEIVING;
    rx.blocks = blocks;
    rx.target = target();
    if (!ok_spi_erase(slot_off(rx.target))) { /* its old header first */
        rx_bad("flash error");
        return false;
    }
    set(rx.erased, 0);
    return true;
}

static bool same_as_stored(const ok_uf2_block_t *b)
{
    uint8_t have[OK_UF2_PAYLOAD];
    uint32_t at = b->block == 0 && rx.state == ASSET_RX_DONE ? 0 : where(b->block);

    return ok_spi_read(slot_off(rx.target) + at, have, sizeof have) && memcmp(have, b->data, sizeof have) == 0;
}

/* whole: check it, then write its header */
static void finish(void)
{
    uint32_t base = slot_off(rx.target);
    uint8_t page[OK_ASSET_HDR_SIZE];
    ok_asset_header_t h;

    if (!ok_spi_read(base + STAGE, page, sizeof page)) {
        rx_bad("flash error");
        return;
    }
    memcpy(&h, page, sizeof h);
    if (!header_sound(&h) || h.length > rx.blocks * OK_UF2_PAYLOAD ||
        h.length <= (rx.blocks - 1) * OK_UF2_PAYLOAD || !contents_sound(base, &h)) {
        rx_bad("the asset pack is damaged");
        return;
    }
    if (!ok_spi_program(base, page, sizeof page)) {
        rx_bad("flash error");
        return;
    }
    rx.state = ASSET_RX_DONE;
    rx.id = h.id;
    if (h.id == s.own && s.slot < 0) {
        s.slot = rx.target;
        s.changes++;
        rx.adopted = true;
    }
}

asset_rx_result_t assets_rx_block(const ok_uf2_block_t *b, bool again)
{
    asset_rx_result_t res = ASSET_RX_STORED;
    bool dup = rx.state != ASSET_RX_NONE && rx.blocks == b->blocks && bit(rx.seen, b->block);
    bool fresh = rx.state == ASSET_RX_NONE || rx.state == ASSET_RX_BAD || rx.blocks != b->blocks || (dup && again);

    if (!fresh && dup) {
        if (same_as_stored(b))
            return ASSET_RX_IGNORED;
        fresh = true; /* another pack with the same block count */
    }
    if (fresh) {
        if (!start(b->blocks))
            return ASSET_RX_ENDED;
        res = ASSET_RX_FIRST;
    }

    uint32_t base = slot_off(rx.target), at = where(b->block), sector = at / OK_SPI_SECTOR;
    if (!bit(rx.erased, sector)) {
        if (!ok_spi_erase(base + sector * OK_SPI_SECTOR)) {
            rx_bad("flash error");
            return ASSET_RX_ENDED;
        }
        set(rx.erased, sector);
    }
    if (!ok_spi_program(base + at, b->data, OK_UF2_PAYLOAD)) {
        rx_bad("flash error");
        return ASSET_RX_ENDED;
    }
    set(rx.seen, b->block);
    if (++rx.count < rx.blocks)
        return res;
    finish();
    return ASSET_RX_ENDED;
}

asset_rx_state_t assets_rx_state(void)
{
    return rx.state;
}

const char *assets_rx_reason(void)
{
    return rx.reason;
}

uint32_t assets_rx_id(void)
{
    return rx.id;
}

uint32_t assets_rx_blocks(void)
{
    return rx.state == ASSET_RX_NONE ? 0 : rx.blocks;
}

uint32_t assets_rx_count(void)
{
    return rx.count;
}

bool assets_rx_adopted(void)
{
    return rx.adopted;
}
