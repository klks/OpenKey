/* SPDX-License-Identifier: MIT */
/* Saved cards: the file format, the operations on the drive, the list, power cuts and the PC. */
#include "cards_test.h"

long checks, failures;

uint32_t rnd(void)
{
    static uint32_t s = 0x2468ACE1;

    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

/* ---- cards ---- */

static uint32_t blocks_of(uint32_t type)
{
    return mfc_first_block(mfc_types[type].sectors - 1) + mfc_blocks(mfc_types[type].sectors - 1);
}

/* as reading leaves it: unknown blocks and keys, key B as a key and as data */
void make_classic(card_t *c, uint32_t type, uint32_t uid_len)
{
    static const uint8_t data_b[4] = {0xFF, 0x07, 0x80, 0x69}, key_b[4] = {0x78, 0x77, 0x88, 0x69};

    memset(c, 0, sizeof *c);
    c->kind = CARD_CLASSIC;
    c->type = (uint8_t)type;
    c->id.uid_len = (uint8_t)uid_len;
    for (uint32_t i = 0; i < uid_len; i++)
        c->id.uid[i] = (uint8_t)rnd();
    c->id.atqa[0] = 0x44;
    c->id.atqa[1] = 0x03;
    c->id.sak = 0x18;
    for (uint32_t b = 0; b < blocks_of(type); b++) {
        uint8_t d[16];
        for (uint32_t i = 0; i < 16; i++)
            d[i] = (uint8_t)rnd();
        if (rnd() % 5)
            card_put(c, b * 16, d, 16);
    }
    for (uint32_t i = 0; i < uid_len && card_byte_known(c, i); i++)
        c->data[i] = c->id.uid[i];
    if (uid_len == 4 && card_byte_known(c, 4))
        c->data[4] = (uint8_t)(c->id.uid[0] ^ c->id.uid[1] ^ c->id.uid[2] ^ c->id.uid[3]);
    for (uint32_t s = 0; s < mfc_types[type].sectors; s++) {
        uint32_t t = (mfc_first_block(s) + mfc_blocks(s) - 1) * 16, how = rnd() % 4;
        const uint8_t *access = how & 1 ? data_b : key_b;
        for (uint32_t i = 0; i < 16; i++)
            c->known[(t + i) / 8] &= (uint8_t)~(1u << ((t + i) % 8));
        memset(c->data + t, 0, 16);
        if (rnd() % 4)
            card_put(c, t + 6, access, 4);
        for (uint32_t slot = 0; slot < 2; slot++) {
            uint8_t k[6];
            for (uint32_t i = 0; i < 6; i++)
                k[i] = (uint8_t)rnd();
            if (!(rnd() % 3))
                continue;
            card_put(c, t + (slot ? 10 : 0), k, 6);
            if (slot && (how & 1) && card_byte_known(c, t + 6)) {
                c->readable_b[s] = 1;
            } else {
                memcpy(c->key[s][slot], k, 6);
                c->found[s] |= (uint8_t)(1u << slot);
            }
        }
    }
}

void make_other(card_t *c, uint32_t uid_len)
{
    memset(c, 0, sizeof *c);
    c->kind = CARD_OTHER;
    c->id.uid_len = (uint8_t)uid_len;
    for (uint32_t i = 0; i < uid_len; i++)
        c->id.uid[i] = (uint8_t)rnd();
    c->id.atqa[0] = 0x44;
    c->id.sak = 0x20;
}

void make_em(card_t *c, uint32_t periods)
{
    memset(c, 0, sizeof *c);
    c->kind = CARD_EM4100;
    for (uint32_t i = 0; i < EM4100_ID; i++)
        c->em_id[i] = (uint8_t)rnd();
    c->periods = (uint16_t)periods;
}

/* what a file keeps */
bool equal(const card_t *a, const card_t *b)
{
    if (a->kind != b->kind)
        return false;
    if (a->kind == CARD_EM4100)
        return !memcmp(a->em_id, b->em_id, EM4100_ID) && a->periods == b->periods;
    if (a->id.uid_len != b->id.uid_len || memcmp(a->id.uid, b->id.uid, a->id.uid_len) ||
        memcmp(a->id.atqa, b->id.atqa, 2) || a->id.sak != b->id.sak)
        return false;
    if (a->kind != CARD_CLASSIC)
        return true;
    if (a->type != b->type || memcmp(a->known, b->known, sizeof a->known))
        return false;
    for (uint32_t i = 0; i < CARD_BYTES; i++) {
        if (card_byte_known(a, i) && a->data[i] != b->data[i])
            return false;
    }
    for (uint32_t s = 0; s < mfc_types[a->type].sectors; s++) {
        if (a->found[s] != b->found[s] || a->readable_b[s] != b->readable_b[s])
            return false;
        for (uint32_t slot = 0; slot < 2; slot++) {
            if ((a->found[s] >> slot & 1) && memcmp(a->key[s][slot], b->key[s][slot], 6))
                return false;
        }
    }
    return true;
}

char text[1 << 17];

uint32_t write_text(const card_t *c)
{
    char line[CARDFILE_LINE];
    uint32_t n = 0, len;

    for (uint32_t i = 0; (len = cardfile_line(c, i, line)) != 0; i++) {
        memcpy(text + n, line, len);
        n += len;
    }
    text[n] = 0;
    return n;
}

card_t parsed;

const char *parse(const char *s, size_t n, cardfile_format_t format, uint32_t piece)
{
    static cardfile_t p;

    cardfile_begin(&p, &parsed, format);
    for (size_t at = 0; at < n; at += piece) {
        if (!cardfile_feed(&p, (const uint8_t *)s + at, (uint32_t)(n - at < piece ? n - at : piece)))
            break;
    }
    const char *why = cardfile_end(&p);
    if (why) {
        static const card_t none;
        CHECK(!memcmp(&parsed, &none, sizeof none), "a refused file leaves something: %s", why);
    }
    return why;
}

const char *parses(const char *s)
{
    return parse(s, strlen(s), false, 512);
}

/* ---- the unit ---- */

bool pc_writing; /* the write is the PC's */
static long bad_writes;

static uint32_t erases;

/* what the unit writes for a saved card, the PC must not see the drive */
static void on_write(uint32_t off, bool erase)
{
    if (off >= OK_DRIVE_OFF && !pc_writing && cards_busy() && app_medium_present())
        bad_writes++;
    erases += erase;
}

void tick(uint32_t ms)
{
    fake_now += ms;
    app_step(fake_now, true);
}

void app_ms(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 10)
        tick(10);
}

static uint32_t longest_step; /* sector erases in one step */

void run_op(void)
{
    for (int i = 0; i < 100000 && cards_busy(); i++) {
        uint32_t before = erases;
        tick(10);
        if (erases - before > longest_step)
            longest_step = erases - before;
    }
    CHECK(!cards_busy(), "an operation without an end");
}

void run_scan(void)
{
    for (int i = 0; i < 100000 && cards_scanning(); i++)
        tick(1);
    CHECK(!cards_scanning(), "a list without an end");
}

/* a new drive on battery */
void unit(void)
{
    static uint8_t made[0x240000];
    static bool have;

    fake_arm(-1, 0);
    memset(spi, 0xFF, sizeof spi);
    fake_plat_reset();
    fake_usb = false;
    fake_now = 1000;
    if (have) {
        memcpy(spi, made, sizeof made);
        app_init();
    } else {
        app_init();
        app_setup();
        for (int i = 0; i < 100000 && job_running() != JOB_NONE; i++)
            tick(10);
        memcpy(made, spi, sizeof made);
        have = true;
    }
    cmd_init();
}

/* ---- the drive, past the app ---- */

bool put_file(const char *path, const void *data, uint32_t n)
{
    static FIL f;
    UINT done = 0;

    if (!volume_mount() || f_open(&f, path, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK)
        return false;
    bool ok = f_write(&f, data, n, &done) == FR_OK && done == n;
    ok &= f_close(&f) == FR_OK;
    volume_unmount();
    return ok;
}

int32_t get_file(const char *path, void *data, uint32_t most)
{
    static FIL f;
    UINT done = 0;

    if (!volume_mount() || f_open(&f, path, FA_READ) != FR_OK)
        return -1;
    f_read(&f, data, most, &done);
    f_close(&f);
    volume_unmount();
    return (int32_t)done;
}

/* every file of the drive with its content, as one number; also the free space */
uint64_t drive_picture(char *names, size_t size)
{
    static const char *const folders[] = {"", "cards", "update", "keys", "logs"};
    static uint8_t data[1 << 16];
    static DIR d;
    static FIL f;
    FILINFO info;
    uint64_t sum = 0;

    if (names)
        names[0] = 0;
    if (!volume_mount())
        return 0;
    for (uint32_t i = 0; i < 5; i++) {
        if (f_opendir(&d, folders[i]) != FR_OK)
            return 0;
        while (f_readdir(&d, &info) == FR_OK && info.fname[0]) {
            char path[300];
            uint64_t h = 1469598103934665603u;
            snprintf(path, sizeof path, "%s/%s", folders[i], info.fname);
            for (const char *p = path; *p; p++)
                h = (h ^ (uint8_t)*p) * 1099511628211u;
            if (!(info.fattrib & AM_DIR)) {
                UINT n = 0;
                if (f_open(&f, path, FA_READ) != FR_OK || f_read(&f, data, sizeof data, &n) != FR_OK ||
                    n != info.fsize)
                    return 0;
                f_close(&f);
                for (UINT k = 0; k < n; k++)
                    h = (h ^ data[k]) * 1099511628211u;
            }
            if (names && strlen(names) + strlen(path) + 2 < size)
                strcat(strcat(names, path), " ");
            sum += h; /* the order in the folder does not matter */
        }
    }
    DWORD free_clusters;
    FATFS *fs;
    if (f_getfree("", &free_clusters, &fs) != FR_OK)
        return 0;
    volume_unmount();
    return sum + free_clusters * 7919u;
}

void set_card(const card_t *c)
{
    memcard_set(c);
}

void save(const card_t *c, const char *name)
{
    set_card(c);
    const char *why = cards_save(name);
    CHECK(!why, "save: %s", why);
    run_op();
    CHECK(!cards_error(), "save %s: %s", name ? name : "-", cards_error());
}

/* ---- the PC ---- */

uint8_t pc_sector[DRIVE_SECTOR_SIZE];

void pc_write(void)
{
    pc_sector[0]++;
    pc_writing = true;
    app_usb_write(1500, pc_sector);
    pc_writing = false;
}

/* what usb.c does on "test unit ready" */
bool pc_poll(bool *changed)
{
    if (!app_medium_present()) {
        app_medium_refused();
        return false;
    }
    if (app_medium_changed() && changed)
        *changed = true;
    return true;
}

int cards_suite(const char *dir)
{
    fake_on_write = on_write;
    test_round_trip();
    test_examples();
    test_lf_files();
    test_variants();
    test_cut_files();
    test_fields();
    test_suggested_names();
    test_operations();
    test_copy();
    test_list();
    test_commands_saved();
    test_t55_files();
    test_access_bits();
    test_edit_commands();
    test_pc();
    test_session();
    test_wrecked();
    sib_a = image(dir, "sib_a");
    sib_b = image(dir, "sib_b");
    test_work_list();
    test_work_load();
    test_work_save();
    test_work_format();
    CHECK(!bad_writes, "%ld writes to the drive while the PC sees it", bad_writes);
    printf("  %-44s %5u\n", "most sector erases in one step", longest_step);
    test_journal_errors();
    test_fat_copies();
    test_power_cuts();
    printf("  cards: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}
