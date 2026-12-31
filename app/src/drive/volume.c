/* SPDX-License-Identifier: MIT */
#include "volume.h"

#include <string.h>

#include "app.h"
#include "assets.h"
#include "journal.h"
#include "sectors.h"
#include "ff.h"
#include "ok_layout.h"
#include "ok_spi.h"
#include "state.h"
#include "work.h"

#define SPI_SECTORS    0x800u /* 8 MB */
#define BLANK_PER_STEP 16u    /* sectors looked at in one step if none needs erasing */
#define ERASE_PERCENT  90u
#define PC_QUIET_MS    2000u

_Static_assert(DRIVE_SECTOR_SIZE <= WORK_SIZE, "work area too small");

static const char readme[] =
    "OpenKey\r\n"
    "\r\n"
    "Update: copy openkey.uf2 into the folder \"update\" (the top folder works too).\r\n"
    "The unit then shows the new version and asks for OK. No eject needed.\r\n"
    "\r\n"
    "cards  saved cards\r\n"
    "keys   Mifare key lists (.txt, .dic): one key a line, 12 hex digits\r\n"
    "logs   reports from the unit\r\n";

static const char *const folders[] = {"update", "cards", "keys", "logs"};
#define FOLDERS (sizeof folders / sizeof folders[0])

typedef enum { STEP_ERASE, STEP_MKFS, STEP_LABEL, STEP_FOLDERS, STEP_README, STEP_LAYOUT } step_t;

static FATFS fs;
static job_t job;
static step_t step;
static uint32_t at; /* sector or folder */
static const char *error;
static uint32_t mounts;

void volume_unmount(void)
{
    f_mount(0, "", 0);
    mounts++;
}

uint32_t volume_generation(void)
{
    return mounts;
}

const void *volume_fs(void)
{
    return &fs;
}

#define FAT_PIECE 96u /* bytes: whole pairs of entries */

/* FAT12 copy at "lba" as it can be: not torn, and every entry in range */
static bool fat_sane(uint32_t lba, uint32_t media)
{
    uint8_t p[FAT_PIECE];
    uint32_t entries = fs.n_fatent, bytes = (entries * 3 + 1) / 2;

    /* a cut write leaves the end of the sector blank, which a formatted one has not */
    if (!drive_peek(lba, DRIVE_SECTOR_SIZE - sizeof p, p, sizeof p))
        return false;
    uint32_t k = 0;
    while (k < sizeof p && p[k] == 0xFF)
        k++;
    if (k == sizeof p)
        return false;
    for (uint32_t i = 0; i < entries; i++) {
        uint32_t at = i / 2 * 3;
        if (!(at % sizeof p) && !(i & 1) &&
            !drive_peek(lba, at, p, bytes - at < sizeof p ? bytes - at : sizeof p))
            return false;
        const uint8_t *e = p + at % sizeof p;
        uint32_t v = i & 1 ? (uint32_t)(e[1] >> 4 | e[2] << 4) : (uint32_t)(e[0] | (e[1] & 15) << 8);
        if (i == 0 ? v != (0xF00u | media) : i == 1 ? v < 0xFF8 : v == 1 || (v >= entries && v < 0xFF7))
            return false;
    }
    return true;
}

/* A PC writes the table in place and may be cut off; FatFs reads the first copy only. Two sound
 * copies that differ are left: the PC may be between them. */
static void fat_repair(void)
{
    uint8_t media;
    uint32_t first = (uint32_t)fs.fatbase, second = first + fs.fsize;

    if (fs.fs_type != FS_FAT12 || fs.n_fats != 2 || fs.fsize != 1 || !app_pc_quiet(PC_QUIET_MS) ||
        journal_active() || journal_pending() || !drive_peek((uint32_t)fs.volbase, 21, &media, 1))
        return;
    if (!fat_sane(first, media) && fat_sane(second, media))
        sector_copy(OK_DRIVE_OFF + second * DRIVE_SECTOR_SIZE, OK_DRIVE_OFF + first * DRIVE_SECTOR_SIZE);
}

/* a PC may have written any boot sector: no walk over a table larger than the drive needs */
bool volume_mount(void)
{
    volume_unmount();
    if (f_mount(&fs, "", 1) == FR_OK && fs.n_fatent <= DRIVE_SECTORS + 2 && fs.csize &&
        fs.csize <= DRIVE_SECTORS) {
        fat_repair();
        return true;
    }
    volume_unmount();
    return false;
}

void job_reset(void)
{
    volume_unmount();
    job = JOB_NONE;
    error = NULL;
}

void job_start(job_t kind)
{
    job = kind;
    step = kind == JOB_SETUP ? STEP_ERASE : STEP_MKFS;
    at = 0;
    error = NULL;
    journal_forget(); /* nothing old goes onto the new volume */
    volume_unmount();
}

void job_hold(job_t kind)
{
    job = kind;
    error = NULL;
    volume_unmount();
}

void job_release(void)
{
    job = JOB_NONE;
}

job_t job_running(void)
{
    return job;
}

const char *job_error(void)
{
    return error;
}

uint32_t job_percent(void)
{
    if (step == STEP_ERASE)
        return at * ERASE_PERCENT / SPI_SECTORS;
    uint32_t done = ERASE_PERCENT + (uint32_t)(step - STEP_MKFS) * 2;
    if (step >= STEP_FOLDERS)
        done += step == STEP_FOLDERS ? at : FOLDERS;
    return done > 99 ? 99 : done;
}

static void end(const char *why)
{
    volume_unmount();
    error = why;
    job = JOB_NONE;
}

static bool sector_blank(uint32_t off)
{
    uint8_t buf[OK_SPI_PAGE];

    for (uint32_t i = 0; i < OK_SPI_SECTOR; i += sizeof buf) {
        if (!ok_spi_read(off + i, buf, sizeof buf))
            return false;
        for (uint32_t k = 0; k < sizeof buf; k++) {
            if (buf[k] != 0xFF)
                return false;
        }
    }
    return true;
}

/* at most one erase per step */
static void erase_step(void)
{
    for (uint32_t n = 0; n < BLANK_PER_STEP && at < SPI_SECTORS; n++, at++) {
        if (!assets_keeps(at * OK_SPI_SECTOR) && !sector_blank(at * OK_SPI_SECTOR)) {
            if (!ok_spi_erase(at * OK_SPI_SECTOR)) {
                end("flash erase failed");
                return;
            }
            at++;
            break;
        }
    }
    if (at >= SPI_SECTORS)
        step = STEP_MKFS;
}

static bool write_readme(void)
{
    static FIL f;
    UINT n = 0;

    if (f_open(&f, "README.TXT", FA_CREATE_ALWAYS | FA_WRITE) != FR_OK)
        return false;
    bool ok = f_write(&f, readme, sizeof readme - 1, &n) == FR_OK && n == sizeof readme - 1;
    return f_close(&f) == FR_OK && ok;
}

void job_step(void)
{
    static const MKFS_PARM parm = {.fmt = FM_FAT | FM_SFD, .n_fat = 2, .align = 1, .n_root = 256,
                                   .au_size = DRIVE_SECTOR_SIZE};

    if (job == JOB_NONE)
        return;
    switch (step) {
    case STEP_ERASE:
        erase_step();
        break;
    case STEP_MKFS:
        f_mount(0, "", 0);
        if (f_mkfs("", &parm, work_take(WORK_FORMAT), DRIVE_SECTOR_SIZE) != FR_OK)
            end("format failed");
        else
            step = STEP_LABEL;
        break;
    case STEP_LABEL:
        if (f_mount(&fs, "", 1) != FR_OK || f_setlabel("OPENKEY") != FR_OK) {
            end("format failed");
        } else {
            step = STEP_FOLDERS;
            at = 0;
        }
        break;
    case STEP_FOLDERS:
        if (f_mkdir(folders[at]) != FR_OK)
            end("folder not written");
        else if (++at >= FOLDERS)
            step = STEP_README;
        break;
    case STEP_README:
        if (!write_readme())
            end("README not written");
        else if (job == JOB_SETUP)
            step = STEP_LAYOUT;
        else
            end(NULL);
        break;
    case STEP_LAYOUT: /* last: without it, setup runs again */
        end(ok_layout_create() ? NULL : "layout not written");
        break;
    }
}

bool volume_free(uint32_t *free_kb)
{
    DWORD clusters;
    FATFS *p;
    bool ok = false;

    if (job != JOB_NONE)
        return false;
    if (volume_mount() && f_getfree("", &clusters, &p) == FR_OK && clusters <= DRIVE_SECTORS) {
        uint32_t sectors = clusters * p->csize;
        if (sectors <= DRIVE_SECTORS) {
            *free_kb = sectors * (DRIVE_SECTOR_SIZE / 1024u);
            ok = true;
        }
    }
    volume_unmount();
    return ok;
}
