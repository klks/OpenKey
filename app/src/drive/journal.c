/* SPDX-License-Identifier: MIT */
#include "journal.h"

#include <stddef.h>
#include <string.h>

#include "crc32.h"
#include "ok_layout.h"
#include "ok_spi.h"
#include "plat.h"
#include "sectors.h"

#define MAGIC 0x4E4A4B4Fu /* "OKJN" */

/* first sector of the reserved area; the slots follow */
typedef struct {
    uint32_t magic, count;
    uint16_t lba[JOURNAL_SLOTS];
    uint32_t crc[JOURNAL_SLOTS]; /* of each slot */
    uint32_t self;               /* of all fields above */
} record_t;

_Static_assert(sizeof(record_t) <= OK_SPI_PAGE, "record in one page");

static record_t rec;
static uint32_t applied;
static bool active, pending;

static uint32_t slot_off(uint32_t i)
{
    return OK_RESERVED_OFF + (i + 1) * OK_SPI_SECTOR;
}

static uint32_t find(uint32_t lba)
{
    uint32_t i = 0;

    while (i < rec.count && rec.lba[i] != lba)
        i++;
    return i;
}

static bool flash_crc(uint32_t off, uint32_t *crc)
{
    uint8_t page[OK_SPI_PAGE];

    *crc = 0;
    for (uint32_t i = 0; i < OK_SPI_SECTOR; i += sizeof page) {
        if (!ok_spi_read(off + i, page, sizeof page))
            return false;
        *crc = ok_crc32(*crc, page, sizeof page);
    }
    return true;
}

static bool void_record(void)
{
    static const uint32_t zero;

    /* zeros need no erase; the erase is for a flash that will not take them */
    return ok_spi_program(OK_RESERVED_OFF, &zero, sizeof zero) || ok_spi_erase(OK_RESERVED_OFF);
}

/* the record must not be found again; where that fails, it stays to be done as "pending" */
static void drop(void)
{
    rec.count = applied = 0;
    pending = !void_record();
}

bool journal_begin(void)
{
    uint32_t magic;

    while (pending) {
        if (!journal_apply_step())
            return false;
    }
    /* its slots are about to be used again */
    if (!ok_spi_read(OK_RESERVED_OFF, &magic, sizeof magic) || (magic == MAGIC && !void_record()))
        return false;
    rec.count = 0;
    active = true;
    return true;
}

bool journal_active(void)
{
    return active;
}

void journal_abort(void)
{
    if (active)
        rec.count = 0;
    active = false;
}

bool journal_write(uint32_t lba, const uint8_t *data)
{
    uint32_t i = find(lba), crc = ok_crc32(0, data, OK_SPI_SECTOR);

    if (lba >= DRIVE_SECTORS || i >= JOURNAL_SLOTS)
        return false;
    if (i < rec.count && rec.crc[i] == crc)
        return true;
    uint32_t have;
    if (!sector_store(slot_off(i), data) || !flash_crc(slot_off(i), &have) || have != crc)
        return false;
    rec.lba[i] = (uint16_t)lba;
    rec.crc[i] = crc;
    if (i == rec.count)
        rec.count++;
    return true;
}

bool journal_read(uint32_t lba, void *buf, bool *ok)
{
    if (!active && !pending)
        return false;
    uint32_t i = find(lba);
    if (i >= rec.count)
        return false;
    *ok = ok_spi_read(slot_off(i), buf, OK_SPI_SECTOR);
    return true;
}

bool journal_commit(void)
{
    record_t check;

    if (!active)
        return false;
    active = false;
    if (!rec.count)
        return true;
    for (uint32_t i = rec.count; i < JOURNAL_SLOTS; i++)
        rec.lba[i] = 0, rec.crc[i] = 0;
    rec.magic = MAGIC;
    rec.self = ok_crc32(0, &rec, offsetof(record_t, self));
    if (!ok_spi_erase(OK_RESERVED_OFF) || !ok_spi_program(OK_RESERVED_OFF, &rec, sizeof rec) ||
        !ok_spi_read(OK_RESERVED_OFF, &check, sizeof check) || memcmp(&check, &rec, sizeof rec) != 0) {
        drop(); /* it may be whole all the same */
        return false;
    }
    applied = 0;
    pending = true;
    return true;
}

bool journal_pending(void)
{
    return pending;
}

bool journal_apply_step(void)
{
    if (!pending)
        return true;
    if (applied < rec.count) {
        uint32_t crc;
        if (!flash_crc(slot_off(applied), &crc) || crc != rec.crc[applied] ||
            !sector_copy(slot_off(applied), OK_DRIVE_OFF + rec.lba[applied] * DRIVE_SECTOR_SIZE))
            return false;
        applied++;
    }
    if (applied >= rec.count) {
        if (!void_record())
            return false;
        pending = false;
        rec.count = 0;
    }
    return true;
}

void journal_recover(void)
{
    active = pending = false;
    if (!ok_spi_read(OK_RESERVED_OFF, &rec, sizeof rec) || rec.magic != MAGIC) {
        rec.count = 0;
        return;
    }
    if (!rec.count || rec.count > JOURNAL_SLOTS || rec.self != ok_crc32(0, &rec, offsetof(record_t, self))) {
        drop();
        return;
    }
    for (uint32_t i = 0; i < rec.count; i++) {
        uint32_t crc;
        /* a slot that cannot be read is tried again by the steps */
        if (rec.lba[i] >= DRIVE_SECTORS || (flash_crc(slot_off(i), &crc) && crc != rec.crc[i])) {
            drop();
            return;
        }
    }
    applied = 0;
    pending = true;
    while (pending && journal_apply_step())
        plat_breathe();
}

void journal_forget(void)
{
    uint32_t magic;

    active = pending = false;
    rec.count = applied = 0;
    if (!ok_spi_read(OK_RESERVED_OFF, &magic, sizeof magic) || magic == MAGIC)
        drop();
}
