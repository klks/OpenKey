/* SPDX-License-Identifier: MIT */
/* Set-up, format, update, install, drive and hostile input. */
#include "test.h"
#include "fake_text.h"

/* ---- suite: setup ---- */

void test_nothing_before_ok(void)
{
    old_data();
    fake_snapshot();
    long before = spi_writes;
    fake_now = 0;
    app_init();
    cmd_init();
    CHECK(!app_layout() && !app_medium_present(), "no layout, no medium");
    copy(&new_s);
    for (int i = 0; i < 2000; i++)
        app_step(fake_now += 10, true);
    for (const char *c = "info\nupdate\nupdate ok\nupdate cancel\nformat ok\nkey OK\nkey BACK\n"; *c; c++)
        cmd_byte((uint8_t)*c);
    app_step(fake_now += 1000, true);
    CHECK(app_format() && app_update_confirm(), "format and install refused without a layout");
    CHECK(spi_writes == before, "SPI written before OK (%ld times)", spi_writes - before);
}

static void after_cut(const char *what, long cut)
{
    fake_arm(-1, 0);
    app_init();
    if (app_layout()) {
        CHECK(volume_good(), "%s cut %ld: layout header without a drive", what, cut);
    } else {
        CHECK(!app_medium_present(), "%s cut %ld: medium without a layout", what, cut);
        CHECK(!app_setup(), "%s cut %ld: setup offered again", what, cut);
        run_job();
        CHECK(!job_error() && app_layout() && volume_good(), "%s cut %ld: second setup", what, cut);
    }
}

void test_setup(void)
{
    uint32_t free_kb = 0;

    old_data();
    fake_snapshot();
    fake_now = 0;
    app_init();
    fake_arm(-1, 0);
    CHECK(!app_setup(), "setup starts");
    CHECK(app_setup() != NULL, "not twice");
    CHECK(!app_medium_present(), "medium absent while the firmware writes");
    uint32_t steps = 0, last = 0;
    while (job_running() != JOB_NONE && steps++ < 100000) {
        long before = ops;
        app_step(fake_now += 10, true);
        if (job_running() != JOB_NONE) {
            uint32_t p = job_percent();
            CHECK(p >= last && p < 100, "percent %u after %u", p, last);
            last = p;
            if (p < 90)
                CHECK(ops - before <= 1, "one erase per step");
        }
    }
    long total = ops;
    CHECK(!job_error(), "setup: %s", job_error() ? job_error() : "");
    CHECK(app_layout() && app_medium_present() && app_medium_changed() && !app_medium_changed(), "medium back, once");
    CHECK(app_drive(&free_kb) == DRIVE_READY && free_kb > 5800 && free_kb < 6144, "free %u KB", free_kb);
    CHECK(volume_good(), "volume");
    CHECK(app_setup() != NULL, "no setup over a layout");
    check_erased_outside_drive("setup");
    save_drive("setup.img");

    long runs = 0;
    for (long cut = 0; cut < total; cut++) {
        for (int torn = 0; torn < 2; torn++) {
            fake_restore();
            app_init();
            fake_arm(cut, torn);
            if (setjmp(power_lost) == 0) {
                app_setup();
                run_job();
                CHECK(0, "cut %ld never happened", cut);
            }
            after_cut("setup", cut);
            runs++;
        }
    }
    printf("  %-44s %5ld writes/erases, %6ld cut runs\n", "first setup", total, runs);
}

static void set_up(void)
{
    old_data();
    put_app(&old_m);
    next_lba = 200;
    app_init();
    app_setup();
    run_job();
    fake_plat_reset();
}

/* a restart or switch-off on its way, an update arriving: no format; a job under way is waited for */
static void format_meanwhile(void)
{
    static const action_t acts[] = {ACTION_REBOOT, ACTION_OFF, ACTION_RECOVERY};

    for (uint32_t i = 0; i < 3; i++) {
        set_up();
        app_later(acts[i]);
        app_step(fake_now += 100, true);
        CHECK(app_format() && app_setup(), "format during action %u", (unsigned)i);
        CHECK(job_running() == JOB_NONE, "a job started during action %u", (unsigned)i);
        for (int k = 0; k < 100; k++)
            app_step(fake_now += 10, true);
        CHECK(fake_reboots + fake_recoveries + fake_offs == 1 && volume_good(), "action %u", (unsigned)i);
    }

    /* the PC copies an update */
    set_up();
    copy_part(&new_m, 64);
    CHECK(update_state() == UPDATE_RECEIVING, "receiving");
    CHECK(app_format() && job_running() == JOB_NONE, "format while an update arrives");
    copy(&new_m);
    CHECK(update_state() == UPDATE_READY && volume_good(), "the update after a refused format");

    /* switched off by the POWER key while it formats: after it */
    set_up();
    CHECK(!app_format(), "format starts");
    app_later(ACTION_OFF);
    for (int k = 0; k < 1000 && !fake_offs; k++) {
        app_step(fake_now += 200, true);
        CHECK(!fake_offs || job_running() == JOB_NONE, "off in the middle of the format");
    }
    CHECK(fake_offs == 1 && !job_error() && volume_good(), "formatted, then off");

    /* a job that does not end does not keep it on */
    fake_plat_reset();
    job_hold(JOB_REPORT);
    uint32_t from = fake_now;
    app_later(ACTION_OFF);
    while (!fake_offs && fake_now - from < 60000)
        app_step(fake_now += 10, true);
    CHECK(fake_offs == 1 && fake_now - from >= 10000 && fake_now - from < 11000, "off after %u ms",
          (unsigned)(fake_now - from));
    job_release();
}

void test_format(void)
{
    old_data();
    app_init();
    app_setup();
    run_job();
    memset(spi + OK_NEW_OFF, 0x5A, 0x1000);
    fake_snapshot();
    fake_arm(-1, 0);
    CHECK(!app_format(), "format starts");
    run_job();
    long total = ops;
    CHECK(!job_error() && volume_good(), "formatted");
    CHECK(all(spi + OK_NEW_OFF, 0x1000, 0x5A), "format left the firmware's part alone");

    for (long cut = 0; cut < total; cut++) {
        for (int torn = 0; torn < 2; torn++) {
            fake_restore();
            app_init();
            fake_arm(cut, torn);
            if (setjmp(power_lost) == 0) {
                app_format();
                run_job();
            }
            fake_arm(-1, 0);
            app_init();
            CHECK(app_layout(), "format cut %ld: layout gone", cut);
            CHECK(!app_format(), "format cut %ld: again", cut);
            run_job();
            CHECK(!job_error() && volume_good(), "format cut %ld: second format", cut);
        }
    }
    printf("  %-44s %5ld writes/erases, %6ld cut runs\n", "format", total, total * 2);
    format_meanwhile();
}

/* ---- suite: update ---- */

static void ready_app(const img_t *present)
{
    blank(true);
    put_app(present);
    next_lba = 200;
    fake_now = 1000;
    app_init();
}

static void stall(void)
{
    fake_now += 20000;
    app_step(fake_now, true);
}

static void expect_ready(const img_t *i, const char *what)
{
    CHECK(update_state() == UPDATE_READY, "%s: state %d %s", what, update_state(),
          update_state() == UPDATE_BAD ? update_reason() : "");
    CHECK(update_version() == i->version, "%s: version %X", what, update_version());
    CHECK(slot_is(i), "%s: slot content", what);
}

static void expect_bad(const char *part, const char *what)
{
    CHECK(update_state() == UPDATE_BAD && strstr(TX(update_reason()), part), "%s: state %d, %s", what, update_state(),
          update_state() == UPDATE_BAD ? update_reason() : "-");
    CHECK(app_update_confirm() != NULL, "%s: confirmed", what);
    CHECK(ok_state_read().state == OK_STATE_NONE, "%s: state written", what);
}

void test_update(void)
{
    static uint32_t order[4000];
    img_t x;

    CHECK(sib_a.blocks == sib_b.blocks && !memcmp(sib_a.uf2, sib_b.uf2, 512), "the siblings share block 0");

    /* a time taken before the last write must not look like a long pause */
    ready_app(&old_m);
    fake_now += 100;
    copy_part(&new_m, 8);
    app_step(fake_now - 50, true);
    update_step(fake_now - 50);
    CHECK(update_state() == UPDATE_RECEIVING, "an earlier time is not a stall");

    ready_app(&old_m);
    uint32_t changes = update_changes();
    copy_part(&new_m, 8);
    CHECK(update_state() == UPDATE_RECEIVING && update_changes() != changes, "receiving");
    copy(&new_m);
    expect_ready(&new_m, "complete file");

    ready_app(&old_m);
    copy_part(&new_m, new_m.blocks - 1);
    CHECK(update_state() == UPDATE_RECEIVING && update_percent() < 100, "short: still receiving");
    CHECK(app_update_confirm() != NULL, "short: not confirmable");
    stall();
    expect_bad("incomplete", "short file");
    copy(&new_m);
    expect_ready(&new_m, "copied again after a short file");

    /* a pause, then the rest */
    ready_app(&old_m);
    copy_part(&new_m, 16);
    stall();
    for (uint32_t at = 16; at < new_m.blocks; at += 8)
        write4k(&new_m, NULL, at, new_m.blocks);
    expect_ready(&new_m, "resumed after a pause");

    for (uint32_t i = 0; i < new_m.blocks; i++)
        order[i] = i;
    for (int round = 0; round < 20; round++) {
        ready_app(&old_m);
        shuffle(order, new_m.blocks, round & 1 ? 1 : 8);
        for (uint32_t at = 0; at < new_m.blocks; at += 8)
            write4k(&new_m, order, at, new_m.blocks);
        expect_ready(&new_m, round & 1 ? "blocks in any order" : "4 KB writes in any order");
    }

    ready_app(&old_m);
    x = new_m;
    x.uf2 = malloc(new_m.blocks * 512u);
    memcpy(x.uf2, new_m.uf2, new_m.blocks * 512u);
    x.uf2[512 * 20 + 100] ^= 1;
    copy(&x);
    expect_bad("damaged", "damaged file");
    copy(&new_m);
    expect_ready(&new_m, "good file after a damaged one");

    ready_app(&old_s);
    copy(&other_board);
    expect_bad("another board", "foreign board");

    ready_app(&old_m);
    memcpy(x.uf2, new_m.uf2, new_m.blocks * 512u);
    for (uint32_t i = 0; i < new_m.blocks; i++)
        x.uf2[512 * i + 28] ^= 1; /* family */
    copy(&x);
    CHECK(update_state() == UPDATE_IDLE, "another family: ignored");
    CHECK(all(spi + OK_NEW_OFF, OK_NEW_SIZE, 0xFF), "another family: nothing stored");
    free(x.uf2);

    ready_app(&old_m);
    copy(&new_m);
    copy(&older_m);
    expect_ready(&older_m, "two files in a row, same size");
    copy(&new_s);
    expect_ready(&new_s, "two files in a row, another size");

    ready_app(&old_m);
    copy_part(&new_m, new_m.blocks / 2);
    copy(&older_m);
    if (update_state() != UPDATE_READY) { /* one more copy must always do */
        stall();
        copy(&older_m);
    }
    expect_ready(&older_m, "half a file, then another of the same size");

    ready_app(&old_m);
    copy_part(&sib_a, sib_a.blocks / 2);
    copy(&sib_b);
    expect_ready(&sib_b, "half a file, then one that starts the same");
    copy(&sib_a);
    expect_ready(&sib_a, "a whole file, then one that starts the same");

    ready_app(&old_m);
    copy(&new_m);
    fake_arm(-1, 0);
    long before = spi_writes;
    changes = update_changes();
    for (uint32_t i = 0; i < new_m.blocks; i++) { /* the same UF2 sectors into the same places */
        uint8_t b[512];
        memcpy(b, new_m.uf2 + 512u * i, 512);
        update_block(b, fake_now);
    }
    CHECK(spi_writes == before && update_changes() == changes, "repeated file: nothing to do");
    expect_ready(&new_m, "repeated file");
    update_drop();
    CHECK(update_state() == UPDATE_IDLE, "dropped");
    copy(&new_m);
    expect_ready(&new_m, "the same file after BACK");

    ready_app(&old_m);
    copy_part(&new_m, 16);
    update_drop();
    for (uint32_t at = 16; at < new_m.blocks; at += 8)
        write4k(&new_m, NULL, at, new_m.blocks);
    CHECK(update_state() == UPDATE_IDLE, "cancelled while receiving: it does not ask");
    copy(&older_m);
    expect_ready(&older_m, "next file after a cancel");

    static const uint8_t busy[] = {OK_STATE_WAITING, OK_STATE_INSTALLING, OK_STATE_TRIAL};
    for (int i = 0; i < 3; i++) {
        ready_app(&old_m);
        memset(spi + OK_NEW_OFF, 0x5A, OK_NEW_SIZE);
        ok_state_write(busy[i], 1);
        copy(&new_m);
        CHECK(all(spi + OK_NEW_OFF, OK_NEW_SIZE, 0x5A), "NEW written in state %u", busy[i]);
        CHECK(update_state() != UPDATE_READY, "offered in state %u", busy[i]);
    }

    ready_app(&old_m);
    copy(&new_m);
    ok_state_write(OK_STATE_TRIAL, 1);
    CHECK(app_update_confirm() != NULL && ok_state_read().state == OK_STATE_TRIAL, "OK while on trial");
    ok_state_write(OK_STATE_GOOD, 0);
    fake_usb = false;
    fake_mv = 3599;
    CHECK(app_update_confirm() != NULL && ok_state_read().state == OK_STATE_GOOD, "OK on a low battery");
    fake_mv = 3600;
    CHECK(!app_update_confirm(), "OK at 3.6 V");
    CHECK(ok_state_read().state == OK_STATE_WAITING, "waiting");
    CHECK(app_update_confirm() != NULL, "not twice");
    app_step(fake_now += 100, true);
    CHECK(!fake_reboots, "the answer gets out first");
    app_step(fake_now += 1000, true);
    CHECK(fake_reboots == 1, "restart");
}

/* ---- suite: install ---- */

/* one start of the unit; a good app runs long enough to mark itself. Returns what runs. */
static ok_boot_action_t boot(const img_t *good)
{
    ok_boot_in_t in = {false};
    ok_boot_action_t a = ok_boot_run(&in);

    if (a != OK_BOOT_RECOVERY) {
        fake_now = 0;
        app_init();
        if (app_is(good))
            app_step(fake_now = APP_GOOD_AFTER_MS, true);
    }
    return a;
}

void test_install(void)
{
    ready_app(&old_m);
    copy(&new_m);
    CHECK(!app_update_confirm(), "confirm");
    ok_boot_in_t in = {false};
    CHECK(ok_boot_run(&in) == OK_BOOT_APP_TRIAL && app_is(&new_m), "installed, on trial");
    fake_now = 0;
    app_init();
    CHECK(app_report() == REPORT_INSTALLED, "reports the install");
    app_step(APP_GOOD_AFTER_MS - 1, true);
    CHECK(ok_state_read().state == OK_STATE_TRIAL, "not good before 5 s");
    app_step(APP_GOOD_AFTER_MS + 100, false);
    CHECK(ok_state_read().state == OK_STATE_TRIAL, "not good while something does not work");
    app_step(APP_GOOD_AFTER_MS + 200, true);
    CHECK(ok_state_read().state == OK_STATE_GOOD, "good");
    CHECK(ok_boot_run(&in) == OK_BOOT_APP && app_is(&new_m), "stays");
    app_init();
    CHECK(app_report() == REPORT_NONE, "told once");

    /* an app that fails */
    ready_app(&old_m);
    copy(&new_m);
    app_update_confirm();
    int starts = 0;
    for (int i = 0; i < 8; i++) {
        boot(&old_m); /* the new one never marks itself */
        if (!app_is(&new_m))
            break;
        starts++;
    }
    CHECK(starts == OK_TRIAL_ATTEMPTS && app_is(&old_m), "returned after %d starts", starts);
    CHECK(app_report() == REPORT_RETURNED, "reports the return");
    CHECK(ok_state_read().state == OK_STATE_GOOD, "good again");
    boot(&old_m);
    CHECK(app_report() == REPORT_NONE && app_is(&old_m), "told once");
}

/* power lost anywhere while receiving, confirming and installing */
void test_install_power_loss(void)
{
    ready_app(&old_s);
    fake_snapshot();
    fake_arm(-1, 0);
    copy(&new_s);
    CHECK(!app_update_confirm(), "confirm");
    CHECK(boot(&new_s) == OK_BOOT_APP_TRIAL, "trial");
    long total = ops, runs = 0, ended_new = 0;
    CHECK(app_is(&new_s), "new app");

    for (long cut = 0; cut < total; cut++) {
        for (int torn = 0; torn < 2; torn++) {
            fake_restore();
            next_lba = 200;
            fake_now = 1000;
            app_init();
            fake_arm(cut, torn);
            if (setjmp(power_lost) == 0) {
                copy(&new_s);
                app_update_confirm();
                boot(&new_s);
                CHECK(0, "cut %ld never happened", cut);
            }
            fake_arm(-1, 0);
            for (int i = 0; i < 6; i++)
                CHECK(boot(&new_s) != OK_BOOT_RECOVERY, "cut %ld: recovery drive", cut);
            CHECK(app_is(&old_s) || app_is(&new_s), "cut %ld: no working app", cut);
            ended_new += app_is(&new_s);
            /* the user copies the file again */
            if (!app_is(&new_s)) {
                copy(&new_s);
                CHECK(!app_update_confirm(), "cut %ld: second try: %s", cut,
                      update_state() == UPDATE_BAD ? update_reason() : "");
                for (int i = 0; i < 3; i++)
                    boot(&new_s);
                CHECK(app_is(&new_s), "cut %ld: new app at the second try", cut);
            }
            runs++;
        }
    }
    printf("  %-44s %5ld writes/erases, %6ld cut runs (%ld ended new at once)\n", "receive, confirm, install",
           total, runs, ended_new);
}

/* ---- suite: drive ---- */

void test_drive(void)
{
    static uint8_t s[DRIVE_SECTOR_SIZE], r[DRIVE_SECTOR_SIZE];

    blank(true);
    app_init();
    memset(spi, 0x5A, OK_DRIVE_OFF);
    fake_snapshot();
    fake_arm(-1, 0);
    for (uint32_t lba = 0; lba < DRIVE_SECTORS; lba++) {
        for (uint32_t i = 0; i < sizeof s; i++)
            s[i] = (uint8_t)(lba + i * 7);
        CHECK(drive_write(lba, s) && drive_read(lba, r) && !memcmp(s, r, sizeof s), "sector %u", lba);
    }
    long before = spi_writes;
    CHECK(drive_write(DRIVE_SECTORS - 1, s) && spi_writes == before, "the same content is not written");
    memset(s, 0xFF, sizeof s);
    CHECK(drive_write(0, s) && spi_writes == before + 1, "a blank sector is only erased");
    static const uint32_t outside[] = {DRIVE_SECTORS, DRIVE_SECTORS + 1, 0x800, 0x7FFFFFFF, 0xFFFFFFFF,
                                       0xFFF00000};
    before = spi_writes;
    for (uint32_t i = 0; i < sizeof outside / sizeof outside[0]; i++) {
        CHECK(!drive_write(outside[i], s) && !drive_read(outside[i], r), "lba %u accepted", outside[i]);
        CHECK(!app_usb_write(outside[i], s), "lba %u accepted from the PC", outside[i]);
    }
    CHECK(spi_writes == before, "written outside the drive");
    CHECK(all(spi, OK_DRIVE_OFF, 0x5A), "the first 2 MB changed");
    CHECK(OK_DRIVE_OFF + DRIVE_SECTORS * DRIVE_SECTOR_SIZE == SPI_SIZE, "drive ends with the chip");
}

/* ---- suite: hostile ---- */

static void look_at_it(void)
{
    uint32_t kb = 0;

    app_init();
    if (volume_free(&kb))
        CHECK(kb <= DRIVE_SECTORS * 4, "free %u KB", kb);
}

void test_hostile(void)
{
    static uint8_t good[0x40000];
    uint8_t *d = spi + OK_DRIVE_OFF;
    uint32_t mounted = 0, kb;

    blank(false);
    app_init();
    app_setup();
    run_job();
    memcpy(good, d, sizeof good);

    /* every byte of the boot sector's fields, the signature and the first FAT and root entries */
    static const uint8_t values[] = {0x00, 0x01, 0x02, 0x7F, 0x80, 0xFF, 0x10, 0x40};
    for (uint32_t at = 0; at < 90; at++) {
        for (uint32_t v = 0; v < sizeof values; v++) {
            d[at] = values[v];
            look_at_it();
            mounted += volume_free(&kb);
            d[at] = good[at];
        }
    }
    /* several fields at once */
    for (int round = 0; round < 4000; round++) {
        for (int k = 0; k < 6; k++)
            d[11 + rnd() % 50] = (uint8_t)(rnd() % 3 ? rnd() : 0xFF);
        if (round % 3 == 0) {
            for (int k = 0; k < 200; k++)
                d[0x1000 + rnd() % 0x8000] = (uint8_t)rnd();
        }
        look_at_it();
        memcpy(d, good, 0x9000);
    }
    /* garbage */
    for (int round = 0; round < 40; round++) {
        for (uint32_t i = 0; i < 0x20000; i++)
            d[i] = (uint8_t)rnd();
        if (round & 1) {
            d[510] = 0x55;
            d[511] = 0xAA;
        }
        if (round & 2)
            memcpy(d + 54, "FAT16   ", 8);
        look_at_it();
    }
    /* a FAT32 volume claiming the whole address space */
    memset(d, 0, 0x2000);
    memcpy(d, "\xEB\x58\x90MSDOS5.0", 11);
    d[12] = 0x10;                         /* 4096 bytes a sector */
    d[13] = 1;
    d[14] = 32;
    d[16] = 1;
    memset(d + 32, 0xFF, 3);              /* sectors */
    d[35] = 0x0F;
    d[37] = 0x00;
    d[38] = 0x04;                         /* FAT size */
    d[44] = 2;
    memcpy(d + 82, "FAT32   ", 8);
    d[510] = 0x55;
    d[511] = 0xAA;
    look_at_it();
    CHECK(!volume_free(&kb), "a volume larger than the drive is not walked");
    /* a PC writing garbage through USB, then the firmware formats */
    static uint8_t s[DRIVE_SECTOR_SIZE];
    for (int i = 0; i < 300; i++) {
        for (uint32_t k = 0; k < sizeof s; k++)
            s[k] = (uint8_t)rnd();
        if (i % 3 == 0)
            memcpy(s + 512 * (i % 8), new_s.uf2, 512); /* a real block among it */
        app_usb_write(rnd() % 40, s);
    }
    look_at_it();
    CHECK(!app_format(), "format");
    run_job();
    CHECK(!job_error() && volume_good(), "format repairs it: %s", job_error() ? job_error() : "");
    printf("  %-44s %u mutated boot sectors still mounted\n", "hostile volumes", mounted);

    /* garbage blocks with the UF2 magic */
    for (int i = 0; i < 100000; i++) {
        uint8_t b[512];
        if (i % 1000 == 0) {
            for (uint32_t k = 0; k < sizeof b; k++)
                b[k] = (uint8_t)rnd();
        }
        memcpy(b, new_m.uf2 + 512u * (rnd() % new_m.blocks), 32);
        for (int k = 0; k < 3; k++)
            b[8 + rnd() % 24] = (uint8_t)rnd();
        update_block(b, fake_now);
    }
    CHECK(app_layout(), "still set up");
}
