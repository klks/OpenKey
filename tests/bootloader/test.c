/* SPDX-License-Identifier: MIT */
/* Runs the real bootloader sources against the fakes. Argument: folder with the test images. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "boot.h"
#include "crc32.h"
#include "drive.h"
#include "fake.h"
#include "flash.h"
#include "image.h"
#include "panel_text.h"
#include "state.h"

static long checks, failures;

#define CHECK(cond, ...)                                      \
    do {                                                      \
        checks++;                                             \
        if (!(cond)) {                                        \
            if (failures++ < 15) {                            \
                printf("FAIL %s:%d: ", __FILE__, __LINE__);   \
                printf(__VA_ARGS__);                          \
                printf("\n");                                 \
            }                                                 \
        }                                                     \
    } while (0)

/* ---- images ---- */

typedef struct {
    uint8_t *bin, *uf2;
    uint32_t len, uf2_len;
    bool good; /* marks itself good when started */
} img_t;

static img_t old_s, new_s, older_s, old_m, new_m, older_m, other_board;
static const char *dir;

static uint8_t *load(const char *name, const char *ext, uint32_t *len)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.%s", dir, name, ext);
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("cannot open %s\n", path);
        exit(2);
    }
    fseek(f, 0, SEEK_END);
    *len = (uint32_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *p = malloc(*len);
    if (fread(p, 1, *len, f) != *len)
        exit(2);
    fclose(f);
    return p;
}

static img_t image(const char *name)
{
    img_t i = {.good = true};
    i.bin = load(name, "bin", &i.len);
    i.uf2 = load(name, "uf2", &i.uf2_len);
    return i;
}

/* ---- set-up ---- */

#define APP (iflash + (OK_APP_BASE - OK_FLASH_BASE))

static void blank(bool layout)
{
    fake_arm(-1, 0);
    memset(iflash, 0xFF, sizeof iflash);
    memset(iflash, 0xB0, OK_APP_BASE - OK_FLASH_BASE); /* the bootloader */
    memset(spi, 0xFF, sizeof spi);
    if (layout)
        ok_layout_create();
}

static void put_app(const img_t *i) { memcpy(APP, i->bin, i->len); }

static bool all(const uint8_t *p, uint32_t n, uint8_t v)
{
    while (n--) {
        if (*p++ != v)
            return false;
    }
    return true;
}
static void put_slot(uint32_t off, const img_t *i) { memcpy(spi + off, i->bin, i->len); }

static bool app_is(const img_t *i)
{
    return i && ok_image_check(ok_flash_read_app, 0, 0) && memcmp(APP, i->bin, i->len) == 0;
}

static void check_boot_sectors(void)
{
    for (uint32_t i = 0; i < OK_APP_BASE - OK_FLASH_BASE; i++) {
        if (iflash[i] != 0xB0) {
            CHECK(0, "bootloader area changed at 0x%X", i);
            return;
        }
    }
}

/* ---- restarting until stable ---- */

typedef struct {
    const img_t *old, *fresh, *prev; /* images that may ever run */
} world_t;

typedef enum { END_OLD, END_NEW, END_PREV, END_RECOVERY, END_BAD } end_t;

static const char *end_name[] = {"old app", "new app", "previous app", "recovery drive", "broken"};
static int new_trial_starts;

static end_t which(const world_t *w)
{
    if (app_is(w->fresh))
        return END_NEW;
    if (app_is(w->old))
        return END_OLD;
    if (app_is(w->prev))
        return END_PREV;
    return END_BAD;
}

static bool recovery_allowed(void)
{
    ok_image_header_t app = {0}, slot;
    bool app_ok = ok_image_check(ok_flash_read_app, 0, &app);

    if (!ok_layout_present())
        return !app_ok;
    if (ok_image_check_spi(OK_PREVIOUS_OFF, &slot))
        return false;
    /* the new slot does not count if it is the app that just failed its trial */
    return !ok_image_check_spi(OK_NEW_OFF, &slot) || (app_ok && slot.crc32 == app.crc32);
}

/* One start of the unit and what the app then does. Returns -1 to restart again. */
static int start_once(const world_t *w)
{
    ok_boot_in_t in = {false};
    ok_boot_action_t a = ok_boot_run(&in);

    if (a == OK_BOOT_RECOVERY) {
        CHECK(recovery_allowed(), "recovery drive although a valid slot or app exists");
        return END_RECOVERY;
    }
    end_t e = which(w);
    CHECK(e != END_BAD, "started an app that is damaged or unknown");
    if (e == END_BAD)
        return END_BAD;
    const img_t *run = e == END_NEW ? w->fresh : e == END_OLD ? w->old : w->prev;
    if (a == OK_BOOT_APP_TRIAL) {
        if (e == END_NEW)
            new_trial_starts++;
        if (run->good)
            ok_state_write(OK_STATE_GOOD, 0);
        return -1; /* restart: by the user, or by the watchdog for a bad app */
    }
    return (int)e;
}

static end_t settle(const world_t *w)
{
    for (int i = 0; i < 12; i++) {
        int r = start_once(w);
        if (r >= 0) {
            int again = start_once(w);
            CHECK(again == r, "not stable: %s then %d", end_name[r], again);
            return (end_t)r;
        }
    }
    CHECK(0, "still restarting after 12 starts");
    return END_BAD;
}

/* ---- power loss during update, trial and rollback ---- */

/* Cut power at every write and erase from the present state; every run must end in `want`. */
static long cut_everywhere(const char *name, const world_t *w, end_t want, long stride2)
{
    long total, runs = 0;

    fake_snapshot();
    fake_arm(-1, 0);
    new_trial_starts = 0;
    end_t e = settle(w);
    CHECK(e == want, "%s without a cut: %s, wanted %s", name, end_name[e], end_name[want]);
    total = ops;

    for (long cut = 0; cut < total; cut++) {
        for (int torn = 0; torn < 2; torn++) {
            fake_restore();
            new_trial_starts = 0;
            fake_arm(cut, torn);
            if (setjmp(power_lost) == 0) {
                settle(w);
                CHECK(0, "%s: cut %ld never happened", name, cut);
            }
            fake_arm(-1, 0);
            e = settle(w);
            runs++;
            CHECK(e == want, "%s cut %ld torn %d: %s, wanted %s", name, cut, torn, end_name[e], end_name[want]);
            if (w->fresh && !w->fresh->good)
                CHECK(new_trial_starts <= (int)OK_TRIAL_ATTEMPTS, "%s cut %ld: bad app started %d times",
                      name, cut, new_trial_starts);
            check_boot_sectors();
        }
    }
    /* a second cut during the recovery from the first */
    for (long cut = 0; stride2 && cut < total; cut += stride2) {
        for (long second = 0; second < total; second += stride2 + 1) {
            fake_restore();
            fake_arm(cut, 1);
            if (setjmp(power_lost) == 0)
                settle(w);
            fake_arm(second, (int)(second & 1));
            if (setjmp(power_lost) == 0)
                settle(w);
            fake_arm(-1, 0);
            e = settle(w);
            runs++;
            CHECK(e == want, "%s cuts %ld,%ld: %s", name, cut, second, end_name[e]);
            check_boot_sectors();
        }
    }
    printf("  %-44s %5ld writes/erases, %6ld cut runs\n", name, total, runs);
    fake_restore();
    return runs;
}

static void waiting(const img_t *app, const img_t *prev, const img_t *fresh)
{
    blank(true);
    if (app)
        put_app(app);
    if (prev)
        put_slot(OK_PREVIOUS_OFF, prev);
    put_slot(OK_NEW_OFF, fresh);
    ok_state_write(OK_STATE_WAITING, 0);
}

static void test_update_power_loss(img_t *old, img_t *fresh, img_t *older, const char *size, long stride2)
{
    char name[80];
    world_t w = {old, fresh, older};

    for (int good = 1; good >= 0; good--) {
        fresh->good = good;
        waiting(old, older, fresh);
        snprintf(name, sizeof name, "%s update, new app %s", size, good ? "runs" : "fails");
        cut_everywhere(name, &w, good ? END_NEW : END_OLD, stride2);
    }
    fresh->good = true;
}

static void test_other_power_loss(void)
{
    world_t w = {&old_s, &new_s, &older_s};

    waiting(NULL, NULL, &new_s);
    cut_everywhere("install with no old app", &w, END_NEW, 0);

    new_s.good = false;
    waiting(NULL, NULL, &new_s);
    cut_everywhere("failing app, no old app", &w, END_RECOVERY, 0);
    new_s.good = true;

    blank(true);
    put_app(&old_s);
    APP[0x300] ^= 1;
    put_slot(OK_PREVIOUS_OFF, &older_s);
    ok_state_write(OK_STATE_GOOD, 0);
    cut_everywhere("damaged app, previous valid", &w, END_PREV, 0);

    blank(true);
    put_slot(OK_NEW_OFF, &new_s);
    ok_state_write(OK_STATE_GOOD, 0);
    cut_everywhere("no app, only the new slot valid", &w, END_NEW, 0);

    waiting(&old_s, &older_s, &new_s);
    spi[OK_NEW_OFF + 0x400] ^= 1;
    cut_everywhere("damaged new image is refused", &w, END_OLD, 0);
    CHECK(settle(&w) == END_OLD && ok_state_read().state == OK_STATE_RETURNED, "state after refusing");

    waiting(&old_s, NULL, &other_board);
    cut_everywhere("new image for another board is refused", &w, END_OLD, 0);
}

/* ---- the recovery drive ---- */

static ok_drive_t drive;

/* Feed UF2 blocks in the given order (NULL: as they are). Returns the last result but IGNORED. */
static ok_drive_result_t feed(const uint8_t *uf2, const uint32_t *order, uint32_t n)
{
    ok_drive_result_t last = OK_DRIVE_IGNORED;
    for (uint32_t i = 0; i < n; i++) {
        ok_drive_result_t r = ok_drive_write(&drive, uf2 + 512u * (order ? order[i] : i));
        if (r != OK_DRIVE_IGNORED)
            last = r;
        if (r != OK_DRIVE_DONE && !drive.done)
            CHECK(!ok_image_check(ok_flash_read_app, 0, 0) || r == OK_DRIVE_IGNORED,
                  "app valid before the file is complete (block %u)", i);
    }
    return last;
}

static ok_drive_result_t copy(const img_t *i)
{
    return feed(i->uf2, NULL, i->uf2_len / 512);
}

static void recovery_cuts(const char *name, const world_t *w, bool has_prev, const img_t *file)
{
    long total, runs = 0;
    int ends[5] = {0};

    fake_snapshot();
    ok_drive_init(&drive);
    fake_arm(-1, 0);
    CHECK(copy(file) == OK_DRIVE_DONE, "%s: transfer", name);
    total = ops;
    CHECK(settle(w) == END_NEW, "%s: new app after a whole transfer", name);

    for (long cut = 0; cut < total; cut++) {
        for (int torn = 0; torn < 2; torn++) {
            fake_restore();
            ok_drive_init(&drive);
            fake_arm(cut, torn);
            if (setjmp(power_lost) == 0)
                copy(file);
            fake_arm(-1, 0);
            end_t e = settle(w);
            runs++;
            ends[e]++;
            CHECK(e == END_OLD || e == END_NEW || (has_prev ? e == END_PREV : e == END_RECOVERY),
                  "%s cut %ld torn %d: %s", name, cut, torn, end_name[e]);
            /* the user tries again */
            ok_drive_init(&drive);
            CHECK(copy(file) == OK_DRIVE_DONE || app_is(w->fresh), "%s cut %ld: second transfer", name, cut);
            CHECK(settle(w) == END_NEW, "%s cut %ld: new app after trying again", name, cut);
            check_boot_sectors();
        }
    }
    printf("  %-44s %5ld writes/erases, %6ld cut runs (old %d, new %d, previous %d, recovery %d)\n",
           name, total, runs, ends[END_OLD], ends[END_NEW], ends[END_PREV], ends[END_RECOVERY]);
    fake_restore();
}

static void test_recovery_power_loss(void)
{
    world_t w = {&old_s, &new_s, &older_s};

    blank(true);
    put_app(&old_s);
    put_slot(OK_PREVIOUS_OFF, &older_s);
    ok_state_write(OK_STATE_TRIAL, OK_TRIAL_ATTEMPTS); /* must not undo the file that arrives */
    recovery_cuts("recovery transfer, previous slot", &w, true, &new_s);

    blank(true);
    put_app(&old_s);
    ok_state_write(OK_STATE_GOOD, 0);
    recovery_cuts("recovery transfer, no previous", &w, false, &new_s);

    blank(false);
    put_app(&old_s);
    long before = spi_writes;
    recovery_cuts("recovery transfer, no layout", &w, false, &new_s);
    CHECK(spi_writes == before, "SPI written without a layout");

    world_t big = {&old_m, &new_m, &older_m};
    blank(true);
    put_app(&old_m);
    put_slot(OK_PREVIOUS_OFF, &older_m);
    ok_state_write(OK_STATE_GOOD, 0);
    fake_snapshot();
    ok_drive_init(&drive);
    memset(iflash_erases, 0, sizeof iflash_erases);
    CHECK(copy(&new_m) == OK_DRIVE_DONE, "two-sector transfer");
    CHECK(iflash_erases[2] == 1 && iflash_erases[3] == 1 && !iflash_erases[4], "each sector once");
    CHECK(settle(&big) == END_NEW, "two-sector new app");
}

static void test_uf2(void)
{
    const uint32_t n = new_m.uf2_len / 512;
    uint32_t *order = malloc(2 * n * sizeof *order);
    uint8_t *f = malloc(new_m.uf2_len);
    world_t w = {&old_m, &new_m, &older_m};

#define FRESH()                                   \
    do {                                          \
        blank(true);                              \
        put_app(&old_m);                          \
        memcpy(f, new_m.uf2, new_m.uf2_len);      \
        ok_drive_init(&drive);                    \
        memset(iflash_erases, 0, sizeof iflash_erases); \
    } while (0)
#define UNTOUCHED(what) CHECK(app_is(&old_m) && !iflash_erases[2], "%s changed the app", what)

    /* every block with one field wrong */
    static const struct { const char *what; uint32_t off, value; } wrong[] = {
        {"foreign family", 28, 0x12345678},
        {"no family flag", 8, 0},
        {"not-to-flash flag", 8, 0x2001},
        {"address in the bootloader", 12, OK_FLASH_BASE},
        {"address past the end", 12, OK_APP_END},
        {"address just below the app", 12, OK_APP_BASE - 256},
        {"address not matching the block number", 12, OK_APP_BASE + 0x8000},
        {"payload size", 16, 476},
        {"block count zero", 24, 0},
        {"block count too big", 24, 0x10000},
        {"bad first magic", 0, 0},
        {"bad end magic", 508, 0},
    };
    for (size_t k = 0; k < sizeof wrong / sizeof wrong[0]; k++) {
        FRESH();
        for (uint32_t i = 0; i < n; i++)
            memcpy(f + 512 * i + wrong[k].off, &wrong[k].value, 4);
        long w0 = spi_writes;
        CHECK(feed(f, NULL, n) == OK_DRIVE_IGNORED, "%s accepted", wrong[k].what);
        UNTOUCHED(wrong[k].what);
        CHECK(spi_writes == w0, "%s wrote SPI", wrong[k].what);
    }

    FRESH();
    static const uint8_t noise[512] = {1, 2, 3};
    CHECK(ok_drive_write(&drive, noise) == OK_DRIVE_IGNORED, "FAT sector taken as UF2");
    UNTOUCHED("a non-UF2 sector");

    /* short: first, middle or last block missing */
    const uint32_t gone[3] = {0, n / 2, n - 1};
    for (int k = 0; k < 3; k++) {
        FRESH();
        uint32_t m = 0;
        for (uint32_t i = 0; i < n; i++) {
            if (i != gone[k])
                order[m++] = i;
        }
        CHECK(feed(f, order, m) == OK_DRIVE_STORED && !drive.done, "short file finished");
        CHECK(!ok_image_check(ok_flash_read_app, 0, 0), "short file left a valid app");
        CHECK(settle(&w) == END_RECOVERY, "short file, nothing else: recovery");
        /* the missing block arrives later */
        CHECK(feed(f, &gone[k], 1) == OK_DRIVE_DONE && app_is(&new_m), "completing block %u", gone[k]);
    }

    /* reversed, shuffled, and each block twice */
    for (int k = 0; k < 3; k++) {
        FRESH();
        uint32_t m = n;
        for (uint32_t i = 0; i < n; i++)
            order[i] = k == 0 ? n - 1 - i : k == 1 ? (i * 37 + 11) % n : i;
        if (k == 2) {
            for (uint32_t i = 0; i < 2 * n; i++)
                order[i] = i / 2;
            m = 2 * n - 1;
        }
        CHECK(feed(f, order, m) == OK_DRIVE_DONE && app_is(&new_m), "order %d", k);
        CHECK(iflash_erases[2] == 1 && iflash_erases[3] == 1, "order %d: each sector once", k);
        CHECK(ok_drive_write(&drive, f) == OK_DRIVE_IGNORED, "writes after completion");
    }

    /* damaged data: refused, then a good copy works */
    FRESH();
    f[512 * 7 + 40] ^= 4;
    CHECK(feed(f, NULL, n) == OK_DRIVE_BAD && !drive.done, "damaged file accepted");
    CHECK(!ok_image_check(ok_flash_read_app, 0, 0), "damaged file left a valid app");
    CHECK(copy(&new_m) == OK_DRIVE_DONE && app_is(&new_m), "good copy after damaged one");

    FRESH();
    CHECK(copy(&other_board) == OK_DRIVE_BAD, "image for another board accepted");
    CHECK(!ok_image_check(ok_flash_read_app, 0, 0), "other board left a valid app");

    /* half of one file, then another one with the same block count */
    FRESH();
    CHECK(older_m.uf2_len == new_m.uf2_len, "test needs equal sizes");
    feed(older_m.uf2, NULL, n / 2);
    CHECK(feed(new_m.uf2, NULL, n) == OK_DRIVE_DONE && app_is(&new_m), "second file after half a first");

    /* half of a file, then a shorter one */
    FRESH();
    feed(new_m.uf2, NULL, n / 2);
    CHECK(copy(&new_s) == OK_DRIVE_DONE && app_is(&new_s), "shorter file after half a longer one");
    free(order);
    free(f);
}

/* a .uf2 with the asset pack: the recovery drive takes the app as from the app alone */
static void test_two_segments(void)
{
    static uint8_t want[IFLASH_SIZE];
    img_t alone = image("pk_m_app"), files[2] = {image("pk_m"), image("pk_m_late")};
    uint32_t n = files[0].uf2_len / 512, *order = malloc(n * sizeof *order);

    blank(true);
    put_app(&old_m);
    ok_drive_init(&drive);
    CHECK(copy(&alone) == OK_DRIVE_DONE && app_is(&alone), "the app alone");
    memcpy(want, iflash, sizeof want);
    for (int i = 0; i < 2; i++) {
        blank(true);
        put_app(&old_m);
        ok_drive_init(&drive);
        CHECK(copy(&files[i]) == OK_DRIVE_DONE && !memcmp(iflash, want, sizeof want),
              "pack %s: the same app, nothing else", i ? "last" : "first");
        CHECK(all(spi + OK_ASSETS_OFF, OK_ASSETS_SIZE, 0xFF), "asset area written");
    }
    for (int round = 0; round < 10; round++) {
        for (uint32_t i = 0; i < n; i++)
            order[i] = i;
        for (uint32_t i = n; i > 1; i--) {
            uint32_t j = (uint32_t)rand() % i, t = order[i - 1];
            order[i - 1] = order[j];
            order[j] = t;
        }
        blank(true);
        put_app(&old_m);
        ok_drive_init(&drive);
        CHECK(feed(files[0].uf2, order, n) == OK_DRIVE_DONE && !memcmp(iflash, want, sizeof want),
              "both mixed, round %d", round);
    }
    free(order);
}

/* ---- the drive read as a FAT16 volume ---- */

static uint32_t le(const uint8_t *p, int n)
{
    uint32_t v = 0;
    while (n--)
        v = v << 8 | p[n];
    return v;
}

static uint32_t read_file(const uint8_t *bpb, const char *name, uint8_t *out, uint32_t max)
{
    uint32_t reserved = le(bpb + 14, 2), fat_len = le(bpb + 22, 2), roots = le(bpb + 17, 2);
    uint32_t root = reserved + bpb[16] * fat_len, data = root + roots * 32 / 512;
    uint8_t s[512], fat[512];

    for (uint32_t i = 0; i < roots; i++) {
        if (i % 16 == 0)
            ok_drive_read(&drive, root + i / 16, s);
        const uint8_t *e = s + 32 * (i % 16);
        if (memcmp(e, name, 11) != 0)
            continue;
        uint32_t c = le(e + 26, 2), size = le(e + 28, 4), done = 0;
        CHECK(size <= max, "%s too big", name);
        while (done < size && size <= max) {
            uint8_t sec[512];
            CHECK(c >= 2 && c < 0xFFF0, "%s: chain ends early", name);
            if (c < 2 || c >= 0xFFF0)
                return 0;
            ok_drive_read(&drive, data + (c - 2) * bpb[13], sec);
            memcpy(out + done, sec, size - done < 512 ? size - done : 512);
            done += size - done < 512 ? size - done : 512;
            ok_drive_read(&drive, reserved + c / 256, fat);
            c = le(fat + 2 * (c % 256), 2);
        }
        CHECK(c >= 0xFFF8, "%s: chain too long", name);
        return size;
    }
    return 0;
}

static void test_fat(void)
{
    uint8_t bpb[512], a[512], b[512];
    static uint8_t file[1u << 20];

    blank(true);
    put_app(&new_m);
    ok_drive_init(&drive);
    ok_drive_read(&drive, 0, bpb);
    uint32_t total = le(bpb + 19, 2) ? le(bpb + 19, 2) : le(bpb + 32, 4);
    uint32_t fat_len = le(bpb + 22, 2), reserved = le(bpb + 14, 2);
    uint32_t data = reserved + 2 * fat_len + le(bpb + 17, 2) * 32 / 512;
    uint32_t clusters = (total - data) / bpb[13];

    CHECK(le(bpb + 510, 2) == 0xAA55 && le(bpb + 11, 2) == 512, "boot sector");
    CHECK(total == OK_DRIVE_SECTORS, "size");
    CHECK(clusters >= 4085 && clusters < 65525, "cluster count %u is not FAT16", clusters);
    CHECK(fat_len * 256 >= clusters + 2, "FAT too small");
    CHECK(memcmp(bpb + 43, "OPENKEY    ", 11) == 0, "label");
    for (uint32_t i = 0; i < fat_len; i++) {
        ok_drive_read(&drive, reserved + i, a);
        ok_drive_read(&drive, reserved + fat_len + i, b);
        CHECK(memcmp(a, b, 512) == 0, "FAT copies differ at %u", i);
    }
    ok_drive_read(&drive, reserved + 2 * fat_len, a);
    CHECK(memcmp(a, "OPENKEY    ", 11) == 0 && a[11] == 0x08, "root label");

    uint32_t n = read_file(bpb, "INFO_UF2TXT", file, sizeof file);
    file[n] = 0;
    CHECK(n && strstr((char *)file, "Board-ID: " OK_BOARD_NAME) && strstr((char *)file, "App: 1.1.0"),
          "INFO_UF2.TXT");

    n = read_file(bpb, "CURRENT UF2", file, sizeof file);
    CHECK(n == new_m.uf2_len && memcmp(file, new_m.uf2, n) == 0, "CURRENT.UF2 is not the app's .uf2");
    /* it goes back in */
    blank(true);
    put_app(&new_m);
    ok_drive_init(&drive);
    CHECK(feed(file, NULL, n / 512) == OK_DRIVE_DONE && app_is(&new_m), "CURRENT.UF2 copied back");

    blank(true);
    ok_drive_init(&drive);
    ok_drive_read(&drive, 0, bpb);
    CHECK(read_file(bpb, "CURRENT UF2", file, sizeof file) == 0, "CURRENT.UF2 without an app");
    n = read_file(bpb, "INFO_UF2TXT", file, sizeof file);
    file[n] = 0;
    CHECK(strstr((char *)file, "App: none") != NULL, "info without an app");
}

/* ---- the panel texts ---- */

static void check_line(const char *s, uint32_t scale)
{
    CHECK(s != NULL, "message without a line");
    if (!s)
        return;
    CHECK(strlen(s) * PANEL_GLYPH_W * scale <= PANEL_WIDTH, "\"%s\" too wide at scale %u", s, scale);
    for (const char *c = s; *c; c++)
        CHECK(panel_glyph(*c), "no glyph for '%c' in \"%s\"", *c, s);
}

static void test_panel_text(void)
{
    check_line(PANEL_TITLE, PANEL_TITLE_SCALE);
    for (int m = 0; m < BOARD_MSG_COUNT; m++) {
        for (int i = 0; i < 3; i++)
            check_line(panel_lines[m][i], panel_scale[i]);
    }
    for (char c = '0'; c <= '9'; c++)
        CHECK(panel_glyph(c), "no glyph for digit %c", c);
}

/* ---- the rest ---- */

static void test_crc(void)
{
    CHECK(ok_crc32(0, "123456789", 9) == 0xCBF43926u, "CRC-32 check value");
    CHECK(ok_crc32(ok_crc32(0, "1234", 4), "56789", 5) == 0xCBF43926u, "CRC-32 in parts");
}

static void test_guard(void)
{
    static const uint8_t zero[16];

    blank(false);
    fake_arm(-1, 0);
    CHECK(!ok_flash_erase(0) && !ok_flash_erase(1) && !ok_flash_erase(8) && !ok_flash_erase(~0u), "erase");
    CHECK(!ok_flash_write(OK_FLASH_BASE, zero, 4), "write at 0x08000000");
    CHECK(!ok_flash_write(OK_APP_BASE - 4, zero, 8), "write across into the app");
    CHECK(!ok_flash_write(OK_APP_END - 4, zero, 8), "write past the end");
    CHECK(!ok_flash_write(OK_APP_BASE, zero, 0xFFFFFFF0u), "huge length");
    CHECK(!ok_flash_write(OK_APP_BASE + 2, zero, 4), "unaligned");
    CHECK(ops == 0, "a refused call reached the flash");
    CHECK(ok_flash_erase(2) && ok_flash_erase(7) && ok_flash_write(OK_APP_END - 4, zero, 4), "app area");
    check_boot_sectors();
}

/* a flash that will not take the state: the next "state_fail" writes of it, -1 all */
static int state_fail;

static void break_state(uint32_t off, bool erase)
{
    if (erase && off >= OK_STATE_OFF && off < OK_STATE_OFF + 2 * OK_SPI_SECTOR && state_fail) {
        fail_erase = 0;
        if (state_fail > 0)
            state_fail--;
    }
}

static long app_erases(void)
{
    long n = 0;

    for (uint32_t i = OK_FLASH_APP_SECTOR; i < 8; i++)
        n += iflash_erases[i];
    return n;
}

static void test_state_write_errors(void)
{
    ok_boot_in_t in = {false};

    fake_on_write = break_state;

    /* one error: tried again */
    waiting(&old_s, NULL, &new_s);
    state_fail = 1;
    CHECK(ok_boot_run(&in) == OK_BOOT_APP_TRIAL && app_is(&new_s), "one error: update");
    CHECK(ok_state_read().state == OK_STATE_TRIAL && ok_state_read().attempts == 1, "one error: state");

    /* "installing" cannot be written: the old app stays and the update waits */
    waiting(&old_s, NULL, &new_s);
    state_fail = -1;
    long before = app_erases();
    CHECK(ok_boot_run(&in) == OK_BOOT_APP && app_is(&old_s) && app_erases() == before, "stuck waiting");
    CHECK(ok_boot_run(&in) == OK_BOOT_APP && app_is(&old_s), "stuck waiting, again");
    state_fail = 0;
    CHECK(ok_boot_run(&in) == OK_BOOT_APP_TRIAL && app_is(&new_s), "then the update");

    /* "trial" cannot be written: installed once, not at every start */
    waiting(&old_s, NULL, &new_s);
    ok_state_write(OK_STATE_INSTALLING, 0);
    state_fail = -1;
    before = app_erases();
    CHECK(ok_boot_run(&in) == OK_BOOT_APP_TRIAL && app_is(&new_s), "trial not written");
    long once = app_erases();
    CHECK(once > before, "installed");
    CHECK(ok_boot_run(&in) == OK_BOOT_APP_TRIAL && app_erases() == once, "not installed again");

    /* "returned" cannot be written: put back once */
    state_fail = 0;
    waiting(&old_s, &older_s, &new_s);
    put_app(&new_s);
    ok_state_write(OK_STATE_TRIAL, OK_TRIAL_ATTEMPTS);
    state_fail = -1;
    CHECK(ok_boot_run(&in) == OK_BOOT_APP && app_is(&older_s), "put back");
    once = app_erases();
    CHECK(ok_boot_run(&in) == OK_BOOT_APP && app_is(&older_s) && app_erases() == once, "not put back again");

    state_fail = 0;
    fake_on_write = NULL;
    fail_erase = -1;
    printf("  %-44s done\n", "state write errors");
}

static void test_state_records(void)
{
    static uint8_t saved[2 * OK_SPI_SECTOR];

    blank(true);
    CHECK(ok_state_read().state == OK_STATE_NONE, "empty");
    ok_state_write(OK_STATE_WAITING, 0);
    ok_state_write(OK_STATE_TRIAL, 2); /* the two copies now differ */
    memcpy(saved, spi + OK_STATE_OFF, sizeof saved);

    for (uint32_t copy_no = 0; copy_no < 2; copy_no++) {
        uint32_t at = OK_STATE_OFF + copy_no * OK_SPI_SECTOR;
        ok_state_t rec;
        memcpy(&rec, spi + at, sizeof rec);
        uint8_t other = rec.state == OK_STATE_TRIAL ? OK_STATE_WAITING : OK_STATE_TRIAL;

        for (uint32_t k = 0; k < sizeof rec; k++) {
            spi[at + k] ^= 0x10;
            CHECK(ok_state_read().state == other, "copy %u, byte %u flipped", copy_no, k);
            memcpy(spi + OK_STATE_OFF, saved, sizeof saved);

            memset(spi + at + k, 0xFF, sizeof rec - k); /* cut short */
            ok_state_t s = ok_state_read();
            CHECK(s.state == other || s.state == rec.state, "copy %u cut at %u", copy_no, k);
            CHECK(ok_state_write(OK_STATE_GOOD, 0) && ok_state_read().state == OK_STATE_GOOD, "write after");
            memcpy(spi + OK_STATE_OFF, saved, sizeof saved);
        }
    }
    spi[OK_STATE_OFF] ^= 1;
    spi[OK_STATE_OFF + OK_SPI_SECTOR] ^= 1;
    CHECK(ok_state_read().state == OK_STATE_NONE, "both copies torn");
    CHECK(ok_state_write(OK_STATE_GOOD, 0) && ok_state_read().state == OK_STATE_GOOD, "write after both");
}

static void test_no_layout(void)
{
    ok_boot_in_t in = {false};
    static uint8_t before[SPI_SIZE];

    /* blank, foreign content, and a damaged header in both copies */
    for (int k = 0; k < 3; k++) {
        blank(k == 2);
        if (k == 1)
            memset(spi, 0x5C, 0x20000);
        put_slot(OK_NEW_OFF, &new_s);
        put_slot(OK_PREVIOUS_OFF, &older_s);
        if (k == 2) {
            ok_state_write(OK_STATE_WAITING, 0);
            spi[OK_LAYOUT_OFF] ^= 1;
            spi[OK_LAYOUT_OFF + OK_SPI_SECTOR + 8] ^= 1;
        }
        put_app(&old_s);
        memcpy(before, spi, sizeof spi);
        long w0 = spi_writes;
        CHECK(!ok_layout_present(), "layout %d", k);
        CHECK(ok_boot_run(&in) == OK_BOOT_APP && app_is(&old_s), "no layout %d: the app", k);
        APP[0x300] ^= 1;
        CHECK(ok_boot_run(&in) == OK_BOOT_RECOVERY, "no layout %d: recovery, slots not trusted", k);
        ok_drive_init(&drive);
        CHECK(copy(&new_s) == OK_DRIVE_DONE, "no layout %d: transfer", k);
        CHECK(ok_boot_run(&in) == OK_BOOT_APP && app_is(&new_s), "no layout %d: after", k);
        CHECK(!ok_state_write(OK_STATE_GOOD, 0), "state written without layout");
        CHECK(spi_writes == w0 && memcmp(before, spi, sizeof spi) == 0, "no layout %d: SPI changed", k);
    }
    for (uint32_t c = 0; c < 2; c++) {
        blank(true);
        spi[OK_LAYOUT_OFF + c * OK_SPI_SECTOR] ^= 1;
        CHECK(ok_layout_present(), "one good layout copy is enough");
    }
}

static void test_start_order(void)
{
    ok_boot_in_t in = {false}, asked = {true};
    world_t w = {&old_s, &new_s, &older_s};

    waiting(&old_s, NULL, &new_s);
    long before = spi_writes;
    CHECK(ok_boot_run(&asked) == OK_BOOT_RECOVERY && spi_writes == before && app_is(&old_s),
          "recovery comes before a waiting update");
    CHECK(ok_boot_run(&in) == OK_BOOT_APP_TRIAL && app_is(&new_s), "update then trial");
    CHECK(ok_image_check_spi(OK_PREVIOUS_OFF, 0) && memcmp(spi + OK_PREVIOUS_OFF, old_s.bin, old_s.len) == 0,
          "old app saved");
    CHECK(ok_state_read().state == OK_STATE_TRIAL && ok_state_read().attempts == 1, "counted before start");
    CHECK(ok_boot_run(&in) == OK_BOOT_APP_TRIAL && ok_state_read().attempts == 2, "second");
    CHECK(ok_boot_run(&in) == OK_BOOT_APP_TRIAL && ok_state_read().attempts == 3, "third");
    CHECK(ok_boot_run(&in) == OK_BOOT_APP && app_is(&old_s), "rolled back after three");
    CHECK(ok_state_read().state == OK_STATE_RETURNED, "returned");

    waiting(&old_s, NULL, &new_s);
    CHECK(ok_boot_run(&in) == OK_BOOT_APP_TRIAL, "trial");
    ok_state_write(OK_STATE_GOOD, 0);
    CHECK(ok_boot_run(&in) == OK_BOOT_APP && app_is(&new_s), "good stays");
    CHECK(settle(&w) == END_NEW, "good is stable");

    blank(true);
    CHECK(ok_boot_run(&in) == OK_BOOT_RECOVERY, "nothing valid");
}

int main(int argc, char **argv)
{
    dir = argc > 1 ? argv[1] : ".";
    old_s = image("old_s");
    new_s = image("new_s");
    older_s = image("older_s");
    old_m = image("old_m");
    new_m = image("new_m");
    older_m = image("older_m");
    other_board = image("other_board");

    test_crc();
    test_panel_text();
    test_guard();
    test_state_records();
    test_state_write_errors();
    test_no_layout();
    test_start_order();
    test_uf2();
    test_two_segments();
    test_fat();
    test_update_power_loss(&old_s, &new_s, &older_s, "3 KB", 41);
    test_update_power_loss(&old_m, &new_m, &older_m, "20 KB", 0);
    test_other_power_loss();
    test_recovery_power_loss();

    printf("%ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}
