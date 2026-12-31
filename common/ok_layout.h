/* SPDX-License-Identifier: MIT */
/* Flash map, on-flash records and IDs. tools/openkey/image.py reads the plain #defines. */
#ifndef OK_LAYOUT_H
#define OK_LAYOUT_H

#include <stdint.h>

/* internal flash */
#define OK_FLASH_BASE        0x08000000u
#define OK_APP_BASE          0x08008000u
#define OK_APP_END           0x08080000u
#define OK_APP_MAX           (OK_APP_END - OK_APP_BASE)
#define OK_RAM_BASE          0x20000000u
#define OK_RAM_END           0x20018000u

/* IDs */
#define OK_BOARD_ID          0x0001u
#define OK_UF2_FAMILY_ID     0xDC83D176u
#define OK_UF2_ASSET_FAMILY_ID 0x6E1F3A95u /* the asset pack's blocks in the same .uf2 */
#define OK_UF2_ASSET_BASE    0x90000000u   /* their addresses: this plus the offset in the pack */
#define OK_BOARD_NAME        "OpenKey-F401-v1"

/* SPI flash */
#define OK_SPI_SECTOR        0x1000u
#define OK_SPI_PAGE          0x100u

/* area table: id, offset, size */
#define OK_AREA_TABLE(X) \
    X(LAYOUT,   0x000000u, 0x002000u) \
    X(STATE,    0x002000u, 0x002000u) \
    X(SETTINGS, 0x004000u, 0x004000u) \
    X(LOG,      0x008000u, 0x008000u) \
    X(NEW,      0x010000u, 0x080000u) \
    X(PREVIOUS, 0x090000u, 0x080000u) \
    X(ASSETS,   0x110000u, 0x070000u) \
    X(RESERVED, 0x180000u, 0x080000u) \
    X(DRIVE,    0x200000u, 0x600000u)

enum ok_area_id {
#define OK_AREA_ID(name, off, size) OK_AREA_##name,
    OK_AREA_TABLE(OK_AREA_ID)
#undef OK_AREA_ID
    OK_AREA_COUNT
};

#define OK_AREA_CONSTS(name, off, size) \
    static const uint32_t OK_##name##_OFF = (off); \
    static const uint32_t OK_##name##_SIZE = (size);
OK_AREA_TABLE(OK_AREA_CONSTS)
#undef OK_AREA_CONSTS

/* layout header, one copy per sector of LAYOUT */
#define OK_LAYOUT_MAGIC      0x594C4B4Fu /* "OKLY" */
#define OK_LAYOUT_VERSION    1u

typedef struct {
    uint32_t offset;
    uint32_t size;
} ok_area_t;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t count;
    ok_area_t area[OK_AREA_COUNT];
    uint32_t crc; /* of all fields above */
} ok_layout_t;

/* update state, one copy per sector of STATE; highest valid seq wins */
#define OK_STATE_MAGIC       0x54534B4Fu /* "OKST" */
#define OK_TRIAL_ATTEMPTS    3u

enum ok_state_id {
    OK_STATE_NONE = 0,
    OK_STATE_WAITING,    /* app: a new image is in NEW */
    OK_STATE_INSTALLING,
    OK_STATE_TRIAL,
    OK_STATE_GOOD,       /* app: it runs */
    OK_STATE_RETURNED    /* update undone or refused */
};

typedef struct {
    uint32_t magic;
    uint32_t seq;
    uint8_t  state;
    uint8_t  attempts;
    uint16_t reserved;
    uint32_t crc; /* of all fields above */
} ok_state_t;

/* app image header, at this offset in the image */
#define OK_HDR_OFFSET        0x200u
#define OK_HDR_MAGIC         0x494B4B4Fu /* "OKKI" */
#define OK_HDR_VERSION       1u

typedef struct {
    uint32_t magic;
    uint16_t header_version;
    uint16_t board_id;
    uint32_t length;     /* whole image, multiple of 4 */
    uint32_t crc32;      /* whole image with this field as 0 */
    uint32_t version;    /* major<<24 | minor<<16 | patch */
    uint32_t build_time; /* Unix seconds */
    uint32_t assets;     /* id of the asset pack it needs, 0: none */
    uint32_t reserved;
} ok_image_header_t;

/* asset pack, in one of two slots of ASSETS; its header is written last */
#define OK_ASSET_MAGIC       0x53414B4Fu /* "OKAS" */
#define OK_ASSET_VERSION     1u
#define OK_ASSET_SLOT_SIZE   0x38000u
#define OK_ASSET_HDR_SIZE    0x100u      /* the first page, block 0 of the UF2 segment */
#define OK_ASSET_MAX         0x37000u    /* the slot's last sector holds the header until the pack is whole */
#define OK_ASSET_SECTIONS    8u

enum ok_asset_section_id {
    OK_SECTION_FONTS = 1,  /* glyph bitmaps */
    OK_SECTION_STRINGS = 2,
    OK_SECTION_IMAGES = 3  /* pixels of the icons and the logo */
};

typedef struct {
    uint32_t id;
    uint32_t offset; /* from the start of the pack */
    uint32_t length;
} ok_asset_section_t;

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t count;  /* sections */
    uint32_t id;     /* CRC-32 of the length and the contents; the app names the one it needs */
    uint32_t length; /* whole pack, header included */
    uint32_t crc;    /* CRC-32 of the pack after the header */
    ok_asset_section_t section[OK_ASSET_SECTIONS];
    uint32_t hcrc;   /* of all fields above */
} ok_asset_header_t;

/* app -> bootloader, in RTC backup register 0 */
#define OK_RECOVERY_REQUEST  0x52434B4Fu
/* RTC backup register 1: RCC_CSR reset flags of the last start */

_Static_assert(sizeof(ok_image_header_t) == 32, "image header");
_Static_assert(sizeof(ok_state_t) == 16, "state record");
_Static_assert(sizeof(ok_asset_header_t) == 120, "asset header");
_Static_assert(2 * OK_ASSET_SLOT_SIZE <= 0x070000u, "asset slots");

#endif
