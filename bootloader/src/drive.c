/* SPDX-License-Identifier: MIT
 * FAT generator adapted from TinyUF2 src/ghostfat.c:
 * Copyright (c) Microsoft Corporation
 * Copyright (c) Ha Thach for Adafruit Industries
 * Copyright (c) Henry Gabryjelski
 */
#include "drive.h"
#include "boot.h"

#include <string.h>

#include "flash.h"
#include "image.h"
#include "state.h"

#define FAT_SECTORS   ((OK_DRIVE_SECTORS + 255u) / 256u)
#define FAT0_START    1u
#define ROOT_START    (FAT0_START + 2u * FAT_SECTORS)
#define ROOT_ENTRIES  64u
#define DATA_START    (ROOT_START + ROOT_ENTRIES * 32u / 512u)
#define INFO_CLUSTER  2u
#define UF2_CLUSTER   3u /* one cluster = one sector */
#define DOS_DATE      (((2026u - 1980u) << 9) | (12u << 5) | 23u)

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v);
    put16(p + 2, v >> 16);
}

static uint32_t uf2_blocks(const ok_drive_t *d)
{
    return (d->app_len + OK_UF2_PAYLOAD - 1) / OK_UF2_PAYLOAD;
}

static char *add(char *p, const char *s)
{
    while (*s)
        *p++ = *s++;
    return p;
}

static char *add_num(char *p, uint32_t v)
{
    char tmp[10];
    int n = 0;

    do {
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (n)
        *p++ = tmp[--n];
    return p;
}

/* INFO_UF2.TXT, at most one sector; returns its length */
static uint32_t info_text(const ok_drive_t *d, char *out)
{
    char *p = add(out, "UF2 Bootloader OpenKey\r\nModel: OpenKey\r\nBoard-ID: " OK_BOARD_NAME "\r\nApp: ");

    if (d->app_len) {
        p = add_num(p, d->app_version >> 24);
        p = add(p, ".");
        p = add_num(p, (d->app_version >> 16) & 0xFF);
        p = add(p, ".");
        p = add_num(p, d->app_version & 0xFFFF);
    } else {
        p = add(p, "none");
    }
    p = add(p, "\r\nCopy an OpenKey .uf2 file here.\r\n");
    return (uint32_t)(p - out);
}

void ok_drive_init(ok_drive_t *d)
{
    ok_image_header_t h;

    memset(d, 0, sizeof *d);
    if (ok_image_check(ok_flash_read_app, 0, &h)) {
        d->app_len = h.length;
        d->app_version = h.version;
    }
}

static void boot_sector(uint8_t *s)
{
    static const uint8_t head[11] = {0xEB, 0x3C, 0x90, 'O', 'P', 'E', 'N', 'K', 'E', 'Y', ' '};

    memcpy(s, head, sizeof head);
    put16(s + 11, 512);
    s[13] = 1; /* sectors per cluster */
    put16(s + 14, FAT0_START);
    s[16] = 2;
    put16(s + 17, ROOT_ENTRIES);
    s[21] = 0xF8;
    put16(s + 22, FAT_SECTORS);
    put16(s + 24, 1);
    put16(s + 26, 1);
    put32(s + 32, OK_DRIVE_SECTORS);
    s[36] = 0x80;
    s[38] = 0x29;
    put32(s + 39, 0x4F4B0001);
    memcpy(s + 43, "OPENKEY    FAT16   ", 19);
    s[510] = 0x55;
    s[511] = 0xAA;
}

static void fat_sector(const ok_drive_t *d, uint32_t index, uint8_t *s)
{
    uint32_t last = UF2_CLUSTER + uf2_blocks(d) - 1; /* last cluster of CURRENT.UF2 */

    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = index * 256 + i, v = 0;
        if (c == 0)
            v = 0xFFF8;
        else if (c == 1 || c == INFO_CLUSTER)
            v = 0xFFFF;
        else if (d->app_len && c >= UF2_CLUSTER && c <= last)
            v = c == last ? 0xFFFF : c + 1;
        put16(s + 2 * i, v);
    }
}

static void dir_entry(uint8_t *e, const char *name, uint8_t attr, uint32_t cluster, uint32_t size)
{
    memcpy(e, name, 11);
    e[11] = attr;
    put16(e + 16, DOS_DATE);
    put16(e + 18, DOS_DATE);
    put16(e + 24, DOS_DATE);
    put16(e + 26, cluster);
    put32(e + 28, size);
}

void ok_drive_read(const ok_drive_t *d, uint32_t lba, uint8_t *out)
{
    char text[256];

    memset(out, 0, 512);
    if (lba == 0) {
        boot_sector(out);
    } else if (lba < ROOT_START) {
        fat_sector(d, (lba - FAT0_START) % FAT_SECTORS, out);
    } else if (lba == ROOT_START) {
        dir_entry(out, "OPENKEY    ", 0x08, 0, 0);
        dir_entry(out + 32, "INFO_UF2TXT", 0x01, INFO_CLUSTER, info_text(d, text));
        if (d->app_len)
            dir_entry(out + 64, "CURRENT UF2", 0x01, UF2_CLUSTER, uf2_blocks(d) * 512);
    } else if (lba == DATA_START + INFO_CLUSTER - 2) {
        memcpy(out, text, info_text(d, text));
    } else if (lba >= DATA_START + UF2_CLUSTER - 2) {
        uint32_t n = lba - (DATA_START + UF2_CLUSTER - 2);
        if (n < uf2_blocks(d)) {
            put32(out, UF2_MAGIC_START0);
            put32(out + 4, UF2_MAGIC_START1);
            put32(out + 8, UF2_FLAG_FAMILYID);
            put32(out + 12, OK_APP_BASE + n * OK_UF2_PAYLOAD);
            put32(out + 16, OK_UF2_PAYLOAD);
            put32(out + 20, n);
            put32(out + 24, uf2_blocks(d));
            put32(out + 28, OK_UF2_FAMILY_ID);
            ok_flash_read(OK_APP_BASE + n * OK_UF2_PAYLOAD, out + 32, OK_UF2_PAYLOAD);
            put32(out + 508, UF2_MAGIC_END);
        }
    }
}

static bool erase_once(ok_drive_t *d, uint32_t sector)
{
    if (d->erased & (1u << sector))
        return true;
    if (!ok_flash_erase(sector))
        return false;
    d->erased |= (uint8_t)(1u << sector);
    return true;
}

static bool same_as_stored(const ok_drive_t *d, uint32_t off, const uint8_t *data)
{
    uint8_t have[OK_UF2_PAYLOAD];

    ok_flash_read(OK_APP_BASE + off, have, sizeof have);
    if (off == 0)
        memcpy(have, &d->first_word, 4);
    return memcmp(have, data, sizeof have) == 0;
}

static bool store(ok_drive_t *d, uint32_t off, const uint8_t *data)
{
    uint8_t buf[OK_UF2_PAYLOAD];

    memcpy(buf, data, sizeof buf);
    if (off == 0) {
        memcpy(&d->first_word, buf, 4);
        memset(buf, 0xFF, 4);
    }
    return erase_once(d, ok_flash_sector_of(OK_APP_BASE + off)) &&
           ok_flash_write(OK_APP_BASE + off, buf, sizeof buf);
}

static ok_drive_result_t fail(ok_drive_t *d)
{
    ok_uf2_reset(&d->rx);
    return OK_DRIVE_BAD;
}

ok_drive_result_t ok_drive_write(ok_drive_t *d, const uint8_t *sector)
{
    ok_uf2_block_t b;
    uint32_t off;

    if (d->done)
        return OK_DRIVE_IGNORED;
    memcpy(&b, sector, sizeof b);

    ok_uf2_result_t r = ok_uf2_feed(&d->rx, &b, &off);
    if (r == OK_UF2_DUPLICATE && !same_as_stored(d, off, b.data)) {
        ok_uf2_reset(&d->rx); /* another file with the same block count */
        r = ok_uf2_feed(&d->rx, &b, &off);
    }
    if (r == OK_UF2_REJECT || r == OK_UF2_DUPLICATE)
        return OK_DRIVE_IGNORED;

    if (r == OK_UF2_FIRST) {
        /* drop any pending update or trial: what arrives now is what the user wants */
        ok_boot_state(OK_STATE_NONE, 0); /* recovery goes on without it */
        d->erased = 0;
        if (!erase_once(d, OK_FLASH_APP_SECTOR)) /* old header and vectors go first */
            return fail(d);
    }
    if (!store(d, off, b.data))
        return fail(d);
    if (!ok_uf2_complete(&d->rx))
        return OK_DRIVE_STORED;

    if (!ok_flash_write(OK_APP_BASE, &d->first_word, 4) || !ok_image_check(ok_flash_read_app, 0, 0))
        return fail(d);
    d->done = true;
    return OK_DRIVE_DONE;
}
