/* SPDX-License-Identifier: MIT */
/* Internal flash. All erasing and writing goes through here. */
#ifndef OK_FLASH_H
#define OK_FLASH_H

#include <stdbool.h>
#include <stdint.h>

#define OK_FLASH_SECTORS      8u
#define OK_FLASH_APP_SECTOR   2u

uint32_t ok_flash_sector_addr(uint32_t sector);
uint32_t ok_flash_sector_of(uint32_t addr);

/* Both refuse anything outside the app area. */
bool ok_flash_erase(uint32_t sector);
bool ok_flash_write(uint32_t addr, const void *data, uint32_t len); /* word aligned, verified */

void ok_flash_read(uint32_t addr, void *buf, uint32_t len);

/* ok_image_check reader for the installed app */
bool ok_flash_read_app(void *ctx, uint32_t off, void *buf, uint32_t len);

/* low level: flash_stm32.c or the test fake. Only flash.c calls these. */
bool flash_ll_erase(uint32_t sector);
bool flash_ll_program_word(uint32_t addr, uint32_t word);
void flash_ll_read(uint32_t addr, void *buf, uint32_t len);

#endif
