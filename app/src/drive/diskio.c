/* SPDX-License-Identifier: MIT */
/* FatFs on the drive. */
#include "ff.h"
#include "diskio.h"

#include "journal.h"
#include "plat.h"
#include "sectors.h"

DSTATUS disk_initialize(BYTE pdrv)
{
    return pdrv ? STA_NOINIT : 0;
}

DSTATUS disk_status(BYTE pdrv)
{
    return pdrv ? STA_NOINIT : 0;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv || sector >= DRIVE_SECTORS || count > DRIVE_SECTORS - sector)
        return RES_PARERR;
    for (; count; count--, sector++, buff += DRIVE_SECTOR_SIZE) {
        bool ok;
        if (!journal_read((uint32_t)sector, buff, &ok))
            ok = drive_read((uint32_t)sector, buff);
        if (!ok)
            return RES_ERROR;
    }
    return RES_OK;
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv || sector >= DRIVE_SECTORS || count > DRIVE_SECTORS - sector)
        return RES_PARERR;
    for (; count; count--, sector++, buff += DRIVE_SECTOR_SIZE) {
        if (!(journal_active() ? journal_write((uint32_t)sector, buff) : drive_write((uint32_t)sector, buff)))
            return RES_ERROR;
        plat_breathe(); /* one call may write several sectors */
    }
    return RES_OK;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    if (pdrv)
        return RES_PARERR;
    switch (cmd) {
    case CTRL_SYNC:
        return RES_OK;
    case GET_SECTOR_COUNT:
        *(LBA_t *)buff = DRIVE_SECTORS;
        return RES_OK;
    case GET_SECTOR_SIZE:
        *(WORD *)buff = DRIVE_SECTOR_SIZE;
        return RES_OK;
    case GET_BLOCK_SIZE:
        *(DWORD *)buff = 1;
        return RES_OK;
    default:
        return RES_PARERR;
    }
}
