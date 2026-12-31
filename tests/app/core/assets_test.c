/* SPDX-License-Identifier: MIT */
/* The asset pack: finding the own one, reading, receiving it in the .uf2, slots across updates. */
#include "test.h"

#include <setjmp.h>

#include "assets.h"
#include "boot.h"
#include "fake_text.h"

typedef struct {
    uint8_t *data;
    uint32_t len, id;
} pack_t;

static pack_t pk_a, pk_b, pk_c, pk_b2;
static img_t ap_a, ap_b, ap_c, ap_b2, ap_a_app, ap_b_app;

static pack_t pack(const char *name)
{
    pack_t p;
    ok_asset_header_t h;

    p.data = load(name, "bin", &p.len);
    memcpy(&h, p.data, sizeof h);
    p.id = h.id;
    return p;
}

static uint8_t *slot(int i)
{
    return spi + OK_ASSETS_OFF + (uint32_t)i * OK_ASSET_SLOT_SIZE;
}

static void put_pack(int i, const pack_t *p)
{
    memset(slot(i), 0xFF, OK_ASSET_SLOT_SIZE);
    memcpy(slot(i), p->data, p->len);
}

static bool holds(int i, const pack_t *p)
{
    return !memcmp(slot(i), p->data, p->len);
}

/* a unit with this app and these packs (NULL: slot erased) */
static void unit_with(const img_t *app, const pack_t *s0, const pack_t *s1)
{
    blank(true);
    put_app(app);
    memset(slot(0), 0xFF, 2 * OK_ASSET_SLOT_SIZE);
    if (s0)
        put_pack(0, s0);
    if (s1)
        put_pack(1, s1);
    next_lba = 200;
    fake_now = 1000;
    fake_spi_busy_us = 0;
    app_init();
}

/* the blocks straight to the receiver, without the drive */
static void feed(const img_t *i, uint32_t blocks)
{
    for (uint32_t n = 0; n < blocks; n++) {
        uint8_t b[512];
        memcpy(b, i->uf2 + 512u * n, 512);
        update_block(b, fake_now);
    }
}

static void stall(void)
{
    fake_now += 20000;
    app_step(fake_now, true);
}

static const char *reason(void)
{
    return update_state() == UPDATE_BAD ? update_reason() : "-";
}

static void finding(void)
{
    uint32_t off, len;

    unit_with(&ap_a, NULL, NULL);
    CHECK(!assets_ok() && assets_slot() < 0 && !assets_section(OK_SECTION_FONTS, &off, &len), "no pack");
    unit_with(&ap_a, &pk_a, NULL);
    CHECK(assets_slot() == 0, "own pack in slot 0");
    CHECK(assets_section(OK_SECTION_FONTS, &off, &len) && off == OK_ASSETS_OFF + 256 && len == 15000,
          "fonts section at %X, %u bytes", off, len);
    CHECK(!assets_section(OK_SECTION_STRINGS, &off, &len), "no strings section");
    CHECK(!assets_section(OK_SECTION_IMAGES, &off, &len), "no images section");
    unit_with(&ap_a, NULL, &pk_a);
    CHECK(assets_slot() == 1, "own pack in slot 1");
    unit_with(&ap_a, &pk_b, &pk_c);
    CHECK(!assets_ok(), "packs of other apps");
    unit_with(&ap_a, &pk_a, &pk_a);
    CHECK(assets_slot() == 0, "two of them");

    /* damage */
    unit_with(&ap_a, &pk_a, NULL);
    slot(0)[5000] ^= 0x10;
    app_init();
    CHECK(!assets_ok(), "wrong CRC");
    slot(0)[5000] ^= 0x10;
    memset(slot(0), 0xFF, 256);
    app_init();
    CHECK(!assets_ok(), "no header: half written");
    memcpy(slot(0), pk_a.data, 60);
    app_init();
    CHECK(!assets_ok(), "header cut short");
    put_pack(0, &pk_a);
    slot(0)[17] ^= 1; /* length, with its header CRC wrong */
    app_init();
    CHECK(!assets_ok(), "header damaged");
    put_pack(0, &pk_a);
    put_pack(1, &pk_a);
    slot(0)[300] ^= 1;
    app_init();
    CHECK(assets_slot() == 1, "a damaged one, then a whole one");

    /* an app that names no pack */
    unit_with(&old_s, &pk_a, &pk_b);
    CHECK(!assets_ok(), "an app without a pack");
}

static void reading(void)
{
    uint8_t buf[64];
    uint32_t off, len;

    unit_with(&ap_a, &pk_a, NULL);
    assets_section(OK_SECTION_FONTS, &off, &len);
    CHECK(assets_read(off + 100, buf, sizeof buf) && !memcmp(buf, pk_a.data + 356, sizeof buf), "read");

    /* busy beyond the limit: no data, a short wait once, then none for a while */
    fake_spi_busy_us = 1000000;
    fake_spi_waited_us = 0;
    CHECK(!assets_read(off, buf, sizeof buf), "busy: refused");
    uint32_t first = fake_spi_waited_us;
    CHECK(first > 0 && first <= 1000, "busy: waited %u us", first);
    for (int i = 0; i < 300; i++)
        CHECK(!assets_read(off, buf, sizeof buf), "still busy");
    CHECK(fake_spi_waited_us == first, "no more waits: %u us", fake_spi_waited_us);
    fake_now += 150;
    CHECK(!assets_read(off, buf, sizeof buf) && fake_spi_waited_us > first, "a wait again later");
    fake_spi_busy_us = 300;
    fake_now += 150;
    CHECK(assets_read(off, buf, sizeof buf) && !fake_spi_busy_us, "a short program: waited for it");
}

static void receiving(void)
{
    static uint32_t order[1000];
    img_t x;

    /* the normal update: the pack goes into the other slot, the running one stays */
    unit_with(&ap_a, &pk_a, NULL);
    uint32_t changes = assets_changes();
    copy(&ap_b);
    CHECK(update_state() == UPDATE_READY, "update with its pack: %d %s", update_state(), reason());
    CHECK(holds(0, &pk_a) && holds(1, &pk_b), "pack in the other slot");
    CHECK(assets_slot() == 0 && assets_changes() == changes, "the running pack is still in use");
    CHECK(!app_update_confirm(), "confirm");

    unit_with(&ap_b, &pk_a, &pk_b);
    copy(&ap_a);
    CHECK(update_state() == UPDATE_READY && holds(0, &pk_a) && holds(1, &pk_b), "running from slot 1: into slot 0");

    /* the same pack again: into the other slot all the same */
    unit_with(&ap_a, &pk_a, &pk_b);
    copy(&ap_a);
    CHECK(update_state() == UPDATE_READY && holds(0, &pk_a) && holds(1, &pk_a), "same app and pack: offered");

    /* the app alone: offered if its pack is on the unit */
    unit_with(&ap_a, &pk_a, &pk_b);
    copy(&ap_b_app);
    CHECK(update_state() == UPDATE_READY, "app alone, its pack there: %s", reason());
    unit_with(&ap_a, &pk_a, NULL);
    copy(&ap_b_app);
    CHECK(update_state() == UPDATE_RECEIVING && app_update_confirm() != NULL, "app alone: waits for a pack");
    stall();
    CHECK(update_state() == UPDATE_BAD && strstr(TX(reason()), "asset pack is missing"), "app alone, no pack: %s",
          reason());
    CHECK(app_update_confirm() != NULL, "not confirmed");
    unit_with(&ap_a, &pk_a, NULL);
    copy(&old_s);
    CHECK(update_state() == UPDATE_READY, "an app that needs no pack");

    /* the pack is gone again before OK */
    unit_with(&ap_a, &pk_a, NULL);
    copy(&ap_b);
    memset(slot(1), 0xFF, 256);
    CHECK(app_update_confirm() != NULL && ok_state_read().state == OK_STATE_NONE, "OK without the pack");
    CHECK(update_state() == UPDATE_BAD && strstr(TX(reason()), "missing"), "says why: %s", reason());

    /* damaged pack in the file */
    unit_with(&ap_a, &pk_a, NULL);
    x = ap_b;
    x.uf2 = malloc(ap_b.blocks * 512u);
    memcpy(x.uf2, ap_b.uf2, ap_b.blocks * 512u);
    x.uf2[512 * 30 + 100] ^= 1;
    copy(&x);
    CHECK(update_state() == UPDATE_BAD && strstr(TX(reason()), "asset pack is damaged"), "damaged pack: %s", reason());
    CHECK(holds(0, &pk_a) && assets_find(pk_b.id) < 0, "nothing usable written");
    copy(&ap_b);
    CHECK(update_state() == UPDATE_READY && holds(1, &pk_b), "good file after a damaged one: %s", reason());

    /* a pack block missing: the app waits, then the file is incomplete */
    unit_with(&ap_a, &pk_a, NULL);
    uint32_t n = 0, packs = (pk_b.len + 255) / 256;
    for (uint32_t i = 0; i < ap_b.blocks; i++) {
        if (i != 40)
            order[n++] = i;
    }
    for (uint32_t at = 0; at < n; at += 8)
        write4k(&ap_b, order, at, n);
    CHECK(update_state() == UPDATE_RECEIVING && app_update_confirm() != NULL, "a pack block missing: waits");
    stall();
    CHECK(update_state() == UPDATE_BAD && strstr(TX(reason()), "incomplete"), "then incomplete: %s", reason());
    copy(&ap_b);
    CHECK(update_state() == UPDATE_READY, "copied again: %s", reason());

    /* the app first, then the pack */
    unit_with(&ap_a, &pk_a, NULL);
    uint32_t apps = ap_b.blocks - packs;
    for (uint32_t i = 0; i < ap_b.blocks; i++)
        order[i] = (i + packs) % ap_b.blocks;
    for (uint32_t at = 0; at < apps; at += 8)
        write4k(&ap_b, order, at, apps);
    CHECK(update_state() == UPDATE_RECEIVING && app_update_confirm() != NULL, "the app whole: waits for its pack");
    for (uint32_t at = apps; at < ap_b.blocks; at += 8)
        write4k(&ap_b, order, at, ap_b.blocks);
    CHECK(update_state() == UPDATE_READY && holds(1, &pk_b), "the pack after the app: %s", reason());

    /* in any order, a block or a 4 KB write at a time */
    for (uint32_t i = 0; i < ap_c.blocks; i++)
        order[i] = i;
    for (int round = 0; round < 20; round++) {
        unit_with(&ap_a, &pk_a, NULL);
        shuffle(order, ap_c.blocks, round & 1 ? 1 : 8);
        for (uint32_t at = 0; at < ap_c.blocks; at += 8) {
            write4k(&ap_c, order, at, ap_c.blocks);
            update_step(fake_now);
        }
        CHECK(update_state() == UPDATE_READY && holds(1, &pk_c) && holds(0, &pk_a), "any order, round %d: %s",
              round, reason());
    }

    /* the same file again: nothing written */
    unit_with(&ap_a, &pk_a, NULL);
    feed(&ap_b, ap_b.blocks);
    long before = spi_writes;
    feed(&ap_b, ap_b.blocks);
    CHECK(update_state() == UPDATE_READY && spi_writes == before, "the same file again: %ld writes",
          spi_writes - before);

    /* another file of the same size that starts the same */
    copy(&ap_b2);
    if (update_state() != UPDATE_READY) { /* the app part after a repeated file: one more copy */
        stall();
        copy(&ap_b2);
    }
    CHECK(update_state() == UPDATE_READY && update_version() == ap_b2.version && holds(1, &pk_b2),
          "then one that starts the same: %s", reason());
    copy_part(&ap_b, (pk_b.len + 255) / 256 / 2);
    copy(&ap_b2);
    if (update_state() != UPDATE_READY) { /* one more copy must always do */
        stall();
        copy(&ap_b2);
    }
    CHECK(update_state() == UPDATE_READY && holds(1, &pk_b2), "half a pack, then another: %s", reason());

    /* a pause, then the rest */
    unit_with(&ap_a, &pk_a, NULL);
    copy_part(&ap_b, 40);
    stall();
    CHECK(update_state() == UPDATE_BAD, "pause: incomplete");
    for (uint32_t at = 40; at < ap_b.blocks; at += 8)
        write4k(&ap_b, NULL, at, ap_b.blocks);
    CHECK(update_state() == UPDATE_READY && holds(1, &pk_b), "resumed after a pause: %s", reason());

    /* BACK while the pack arrives: the rest is ignored, nothing asked */
    unit_with(&ap_a, &pk_a, NULL);
    copy_part(&ap_b, 16);
    update_drop();
    for (uint32_t at = 16; at < ap_b.blocks; at += 8)
        write4k(&ap_b, NULL, at, ap_b.blocks);
    CHECK(update_state() == UPDATE_IDLE, "cancelled: it does not ask");
    copy(&ap_c);
    CHECK(update_state() == UPDATE_READY, "next file after a cancel: %s", reason());

    /* the slots belong to the install and the trial in these states */
    static const uint8_t busy[] = {OK_STATE_WAITING, OK_STATE_INSTALLING, OK_STATE_TRIAL};
    for (int i = 0; i < 3; i++) {
        unit_with(&ap_a, &pk_a, &pk_c);
        ok_state_write(busy[i], 1);
        copy(&ap_b);
        CHECK(holds(1, &pk_c) && holds(0, &pk_a) && update_state() != UPDATE_READY, "slots written in state %u",
              busy[i]);
    }
    free(x.uf2);
}

/* after a recovery install: the app runs, its pack is missing */
static void pack_only(void)
{
    unit_with(&ap_a, NULL, &pk_c);
    uint32_t changes = assets_changes();
    CHECK(!assets_ok(), "missing");
    copy_part(&ap_a, (pk_a.len + 255) / 256);
    CHECK(assets_ok() && assets_slot() == 0 && assets_changes() == changes + 1, "the pack in use at once");
    CHECK(holds(1, &pk_c), "the other slot kept");
    copy(&ap_a);
    CHECK(update_state() == UPDATE_PACK, "the same app: pack only: %d %s", update_state(), reason());
    CHECK(app_update_confirm() != NULL && ok_state_read().state == OK_STATE_NONE, "nothing to install");
    for (int i = 0; i < 100; i++)
        app_step(fake_now += 100, true);
    CHECK(!fake_reboots, "no restart");
    update_drop();
    CHECK(update_state() == UPDATE_IDLE, "BACK");
    app_init();
    CHECK(assets_slot() == 0, "found at the next start");

    /* the same app alone cannot help */
    unit_with(&ap_a, NULL, NULL);
    copy(&ap_a_app);
    stall();
    CHECK(update_state() == UPDATE_BAD && strstr(TX(reason()), "missing") && !assets_ok(), "the app alone: %s",
          reason());

    /* another app with its pack: an ordinary update, the running app stays without */
    unit_with(&ap_a, NULL, &pk_a);
    slot(1)[1000] ^= 1;
    app_init();
    copy(&ap_c);
    CHECK(update_state() == UPDATE_READY && !assets_ok(), "another app: %s", reason());
    CHECK(holds(0, &pk_c), "into an empty slot");

    /* the pack where the previous app's is not */
    unit_with(&ap_a, &pk_b, &pk_c);
    memcpy(spi + OK_PREVIOUS_OFF, ap_b.bin, ap_b.len);
    app_init();
    copy(&ap_a);
    CHECK(update_state() == UPDATE_PACK && assets_slot() == 1 && holds(0, &pk_b), "the previous app's pack kept");
}

/* the first setup erases the whole chip but the own pack */
static void setup_keeps(void)
{
    blank(false);
    put_app(&ap_a);
    put_pack(0, &pk_c);
    put_pack(1, &pk_a);
    memset(slot(1) + OK_ASSET_SLOT_SIZE - OK_SPI_SECTOR, 0x5A, OK_SPI_SECTOR);
    app_init();
    CHECK(assets_slot() == 1, "own pack");
    CHECK(!app_setup(), "setup");
    run_job();
    uint32_t kept = (pk_a.len + OK_SPI_SECTOR - 1) / OK_SPI_SECTOR * OK_SPI_SECTOR;
    CHECK(!job_error() && app_layout(), "set up");
    CHECK(holds(1, &pk_a) && all(slot(1) + kept, OK_ASSET_SLOT_SIZE - kept, 0xFF) &&
          all(slot(0), OK_ASSET_SLOT_SIZE, 0xFF), "own pack kept, the rest erased");
    app_init();
    CHECK(assets_slot() == 1, "found after setup");
}

static long boots;

/* one start: the bootloader, then the app, which marks itself good if it is the good one */
static void start(const img_t *good)
{
    ok_boot_in_t in = {false};

    ok_boot_run(&in);
    fake_now = 0;
    app_init();
    if (!memcmp(iflash + (OK_APP_BASE - OK_FLASH_BASE), good->bin, good->len))
        app_step(fake_now = APP_GOOD_AFTER_MS, true);
    boots++;
}

static bool runs(const img_t *i)
{
    return !memcmp(iflash + (OK_APP_BASE - OK_FLASH_BASE), i->bin, i->len);
}

static void rollback(void)
{
    /* installed: the new app finds its pack in the other slot */
    unit_with(&ap_a, &pk_a, NULL);
    copy(&ap_b);
    CHECK(!app_update_confirm(), "confirm");
    start(&ap_b);
    CHECK(runs(&ap_b) && assets_slot() == 1, "new app, its pack");
    copy(&ap_c);
    CHECK(update_state() == UPDATE_READY && holds(0, &pk_c) && holds(1, &pk_b), "next one into slot 0");

    /* one that never runs: back to the old app, which finds its own pack */
    unit_with(&ap_a, &pk_a, NULL);
    copy(&ap_b);
    app_update_confirm();
    for (int i = 0; i < 8; i++) {
        start(&ap_a);
        if (runs(&ap_a))
            break;
    }
    CHECK(runs(&ap_a) && assets_slot() == 0 && holds(0, &pk_a), "returned: the old pack");
    CHECK(app_report() == REPORT_RETURNED, "reports the return");
}

static bool header_sound(int i)
{
    ok_asset_header_t h;

    memcpy(&h, slot(i), sizeof h);
    return h.magic == OK_ASSET_MAGIC && h.hcrc == ok_crc32(0, &h, offsetof(ok_asset_header_t, hcrc));
}

/* power lost at every write while the pack arrives */
static void power_cuts(void)
{
    uint32_t packs = (pk_b.len + 255) / 256;
    long runs_done = 0;

    unit_with(&ap_a, &pk_a, &pk_c);
    fake_snapshot();
    fake_arm(-1, 0);
    copy_part(&ap_b, packs);
    long total = ops;
    CHECK(assets_rx_state() == ASSET_RX_DONE && holds(1, &pk_b), "received");
    for (long cut = 0; cut < total; cut++) {
        for (int torn = 0; torn < 2; torn++) {
            fake_restore();
            next_lba = 200;
            fake_now = 1000;
            app_init();
            fake_arm(cut, torn);
            if (setjmp(power_lost) == 0) {
                copy_part(&ap_b, packs);
                CHECK(0, "cut %ld never happened", cut);
            }
            fake_arm(-1, 0);
            app_init();
            CHECK(assets_slot() == 0 && holds(0, &pk_a), "cut %ld: the running pack", cut);
            CHECK(!header_sound(1) || holds(1, &pk_b) || holds(1, &pk_c), "cut %ld: a header over a pack not whole",
                  cut);
            copy(&ap_b);
            CHECK(update_state() == UPDATE_READY && holds(1, &pk_b), "cut %ld: copied again: %s", cut, reason());
            runs_done++;
        }
    }
    printf("  %-44s %5ld writes/erases, %6ld cut runs\n", "receiving the asset pack", total, runs_done);
}

void test_assets(void)
{
    pk_a = pack("pk_a");
    pk_b = pack("pk_b");
    pk_c = pack("pk_c");
    pk_b2 = pack("pk_b2");
    ap_a = image("ap_a");
    ap_b = image("ap_b");
    ap_c = image("ap_c");
    ap_b2 = image("ap_b2");
    ap_a_app = image("ap_a_app");
    ap_b_app = image("ap_b_app");
    CHECK(pk_b.len == pk_b2.len && memcmp(pk_b.data, pk_b2.data, 256) != 0 &&
          !memcmp(pk_b.data + 256, pk_b2.data + 256, 20000), "b and b2: same size, same start after the header");
    finding();
    reading();
    receiving();
    pack_only();
    setup_keeps();
    rollback();
    power_cuts();
}
