/* SPDX-License-Identifier: MIT */
/* The app's logic and the real bootloader against the fake flash.
 * Arguments: folder with the test images, suite. */
#include "test.h"
#include "fake_freq_hw.h"
#include "fake_rf.h"

long checks, failures;

/* ---- images ---- */

static const char *dir;
img_t old_s, new_s, old_m, new_m, older_m, sib_a, sib_b, other_board;

uint8_t *load(const char *name, const char *ext, uint32_t *len)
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

img_t image(const char *name)
{
    img_t i;
    uint32_t n;

    i.bin = load(name, "bin", &i.len);
    i.uf2 = load(name, "uf2", &n);
    i.blocks = n / 512;
    memcpy(&i.version, i.bin + OK_HDR_OFFSET + 16, 4);
    return i;
}

/* ---- set-up ---- */

#define APP (iflash + (OK_APP_BASE - OK_FLASH_BASE))

void blank(bool layout)
{
    fake_arm(-1, 0);
    memset(iflash, 0xFF, sizeof iflash);
    memset(iflash, 0xB0, OK_APP_BASE - OK_FLASH_BASE); /* the bootloader */
    memset(spi, 0xFF, sizeof spi);
    if (layout)
        ok_layout_create();
    fake_plat_reset();
}

bool all(const uint8_t *p, uint32_t n, uint8_t v)
{
    while (n--) {
        if (*p++ != v)
            return false;
    }
    return true;
}

void put_app(const img_t *i) { memcpy(APP, i->bin, i->len); }

bool app_is(const img_t *i)
{
    return ok_image_check(ok_flash_read_app, 0, 0) && memcmp(APP, i->bin, i->len) == 0;
}

bool slot_is(const img_t *i) { return memcmp(spi + OK_NEW_OFF, i->bin, i->len) == 0; }

/* ---- the PC writing ---- */

uint32_t next_lba = 200;

/* one 4 KB write of up to eight UF2 blocks; order NULL: as they come */
void write4k(const img_t *i, const uint32_t *order, uint32_t from, uint32_t n)
{
    uint8_t sector[DRIVE_SECTOR_SIZE];

    memset(sector, 0, sizeof sector);
    for (uint32_t k = 0; k < 8 && from + k < n; k++)
        memcpy(sector + 512 * k, i->uf2 + 512u * (order ? order[from + k] : from + k), 512);
    if (next_lba >= DRIVE_SECTORS)
        next_lba = 200;
    app_usb_write(next_lba++, sector);
}

void copy_part(const img_t *i, uint32_t blocks)
{
    for (uint32_t at = 0; at < blocks; at += 8)
        write4k(i, NULL, at, blocks);
}

void copy(const img_t *i) { copy_part(i, i->blocks); }

uint32_t rnd(void)
{
    static uint32_t s = 0x12345678;

    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

void shuffle(uint32_t *p, uint32_t n, uint32_t step)
{
    for (uint32_t i = n / step; i > 1; i--) {
        uint32_t j = rnd() % i;
        for (uint32_t k = 0; k < step; k++) {
            uint32_t t = p[(i - 1) * step + k];
            p[(i - 1) * step + k] = p[j * step + k];
            p[j * step + k] = t;
        }
    }
}

/* ---- the volume ---- */

void run_job(void)
{
    for (int i = 0; i < 100000 && job_running() != JOB_NONE; i++) {
        fake_now += 10;
        app_step(fake_now, true);
    }
}

bool volume_good(void)
{
    static FATFS f;
    static FIL file;
    FILINFO info;
    char text[64];
    UINT n = 0;
    bool ok = f_mount(&f, "", 1) == FR_OK;

    ok = ok && f_stat("update", &info) == FR_OK && (info.fattrib & AM_DIR);
    ok = ok && f_stat("cards", &info) == FR_OK && f_stat("keys", &info) == FR_OK && f_stat("logs", &info) == FR_OK;
    ok = ok && f_open(&file, "README.TXT", FA_READ) == FR_OK;
    ok = ok && f_read(&file, text, sizeof text, &n) == FR_OK && n == sizeof text && !memcmp(text, "OpenKey", 7);
    f_mount(0, "", 0);
    return ok;
}

/* what the old firmware left behind */
static const uint32_t junk[] = {0x000, 0x001, 0x002, 0x004, 0x005, 0x00F, 0x100, 0x1FF, 0x200, 0x201,
                                0x202, 0x203, 0x204, 0x2FF, 0x482, 0x4FF, 0x600, 0x7FE, 0x7FF};

void old_data(void)
{
    blank(false);
    for (uint32_t i = 0; i < sizeof junk / sizeof junk[0]; i++) {
        for (uint32_t k = 0; k < OK_SPI_SECTOR; k++)
            spi[junk[i] * OK_SPI_SECTOR + k] = (uint8_t)rnd();
    }
}

void check_erased_outside_drive(const char *what)
{
    /* everything before the drive but the two layout copies */
    CHECK(all(spi + OK_STATE_OFF, OK_DRIVE_OFF - OK_STATE_OFF, 0xFF), "%s: old data left in the first 2 MB", what);
    for (uint32_t i = 0; i < sizeof junk / sizeof junk[0]; i++) {
        uint32_t s = junk[i];
        /* sectors the new volume does not use */
        if (s * OK_SPI_SECTOR >= OK_DRIVE_OFF + 0x100000u)
            CHECK(all(spi + s * OK_SPI_SECTOR, OK_SPI_SECTOR, 0xFF), "%s: old data left in sector %X", what, s);
    }
}

void save_drive(const char *name)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    fwrite(spi + OK_DRIVE_OFF, 1, OK_DRIVE_SIZE, f);
    fclose(f);
}

int read_suite(void);  /* read/read_test.c */
int cards_suite(const char *dir); /* cards/cards_test.c */
int sim_suite(void);
int lf_suite(void);   /* lf/lf_test.c */
int hts_suite(void);  /* lf/hts_test.c */
int keys_suite(void); /* hf/keys_test.c */
int capture_suite(void); /* hf/capture_test.c */
int lfid_suite(void); /* lf/lfid_test.c */
int lfx_suite(void);  /* write/lfx_test.c */
int erase_suite(void); /* write/erase_test.c */
int stop_suite(void);  /* write/stop_test.c */
int keylist_suite(void); /* cards/keylist_test.c */
int nsc_suite(void);   /* hf/nsc_test.c */
int pcraw_suite(void); /* hf/pcraw_test.c */
int cardmode_suite(void); /* hf/cardmode_test.c */
int card_nt_suite(void);  /* hf/card_nt_test.c */
int card_fel_suite(void); /* hf/card_fel_test.c */
int card_mfc_suite(void); /* hf/card_mfc_test.c */
int felica_suite(void);   /* hf/felica_test.c */
int wifi_suite(void);  /* net/wifi_test.c */
int write_suite(void); /* write/write_test.c */
int ntag_suite(void);  /* cards/ntag_test.c */
int sound_suite(void); /* core/sound_test.c */
int hwtest_suite(void); /* hwtest/hwtest_test.c */
int freq_suite(const char *images); /* hwtest/freq_test.c */

static int run(int argc, char **argv)
{
    if (argc < 3)
        return 2;
    dir = argv[1];
    old_s = image("old_s");
    new_s = image("new_s");
    old_m = image("old_m");
    new_m = image("new_m");
    older_m = image("older_m");
    sib_a = image("sib_a");
    sib_b = image("sib_b");
    other_board = image("other_board");

    const char *suite = argv[2];
    if (!strcmp(suite, "stop"))
        return stop_suite();
    if (!strcmp(suite, "erase"))
        return erase_suite();
    if (!strcmp(suite, "keylist"))
        return keylist_suite();
    if (!strcmp(suite, "nsc"))
        return nsc_suite();
    if (!strcmp(suite, "wifi"))
        return wifi_suite();
    if (!strcmp(suite, "pc"))
        return pcraw_suite();
    if (!strcmp(suite, "cardmode"))
        return cardmode_suite();
    if (!strcmp(suite, "cardnt"))
        return card_nt_suite();
    if (!strcmp(suite, "cardfel"))
        return card_fel_suite();
    if (!strcmp(suite, "cardmfc"))
        return card_mfc_suite();
    if (!strcmp(suite, "felica"))
        return felica_suite();
    if (!strcmp(suite, "capture"))
        return capture_suite();
    if (!strcmp(suite, "setup")) {
        test_nothing_before_ok();
        test_setup();
    } else if (!strcmp(suite, "format")) {
        test_format();
    } else if (!strcmp(suite, "update")) {
        test_update();
        test_install();
    } else if (!strcmp(suite, "assets")) {
        test_assets();
    } else if (!strcmp(suite, "texts")) {
        test_texts();
    } else if (!strcmp(suite, "misuse")) {
        return misuse_suite(argc > 3 ? argv[3] : "");
    } else if (!strcmp(suite, "power")) {
        test_install_power_loss();
    } else if (!strcmp(suite, "misc")) {
        test_drive();
        test_cmd();
        test_serial();
        test_keys();
    } else if (!strcmp(suite, "settings")) {
        test_settings_power();
        test_settings_records();
        test_settings_when();
    } else if (!strcmp(suite, "cards")) {
        return cards_suite(dir);
    } else if (!strcmp(suite, "simulate")) {
        return sim_suite();
    } else if (!strcmp(suite, "lf")) {
        return lf_suite();
    } else if (!strcmp(suite, "keys")) {
        return keys_suite();
    } else if (!strcmp(suite, "hts")) {
        return hts_suite();
    } else if (!strcmp(suite, "ntag")) {
        return ntag_suite();
    } else if (!strcmp(suite, "lfid")) {
        return lfid_suite();
    } else if (!strcmp(suite, "lfx")) {
        return lfx_suite();
    } else if (!strcmp(suite, "write")) {
        return write_suite();
    } else if (!strcmp(suite, "hwtest")) {
        return hwtest_suite();
    } else if (!strcmp(suite, "freq")) {
        return freq_suite(dir);
    } else if (!strcmp(suite, "sound")) {
        return sound_suite();
    } else if (!strcmp(suite, "read")) {
        return read_suite();
    } else if (!strcmp(suite, "golden")) {
        test_golden(dir);
    } else if (!strcmp(suite, "hostile")) {
        test_hostile();
    } else {
        return 2;
    }
    printf("  %s: %ld checks, %ld failures\n", suite, checks, failures);
    return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
    int r = run(argc, argv);
    uint32_t rf = fake_rf_total(), freq = fake_freq_total();

    if (rf || freq) { /* whatever the checks said */
        printf("FAIL %s: %u reader and %u frequency violations\n", argv[2], (unsigned)rf, (unsigned)freq);
        return 1;
    }
    return r;
}
