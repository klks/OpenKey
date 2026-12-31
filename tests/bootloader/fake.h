/* SPDX-License-Identifier: MIT */
/* Fake internal flash and SPI NOR, with power loss at a chosen write or erase. */
#ifndef FAKE_H
#define FAKE_H

#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>

#define IFLASH_SIZE 0x80000u
#ifndef SPI_SIZE
#define SPI_SIZE    0x200000u /* the firmware's part; the drive is not needed */
#endif

extern uint8_t iflash[IFLASH_SIZE];
extern uint8_t spi[SPI_SIZE];

extern jmp_buf power_lost;
extern long ops;        /* writes and erases since fake_arm() */
extern long spi_writes; /* SPI writes and erases, ever */
extern long iflash_erases[8];

extern void (*fake_on_write)(uint32_t off, bool erase); /* every SPI write and erase */
extern void (*fake_on_read)(uint32_t off, uint32_t len);

/* a flash that answers with an error: the call number (0 based) of each kind that fails, -1 never.
 * A failed write or erase changes nothing. fail_more: all after it fail too. */
extern long fail_read, fail_erase, fail_program;
extern bool fail_more;
/* the chip reports a program or erase running for this many µs of waiting; all waits added up */
extern uint32_t fake_spi_busy_us, fake_spi_waited_us;
void fake_snapshot(void);
void fake_restore(void);
/* Lose power at write/erase number cut (0 based, -1 never); torn: it is half done. */
void fake_arm(long cut, int torn);

#endif
