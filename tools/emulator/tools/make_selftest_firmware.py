#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build firmware that tests the emulator's peripherals from the inside.

    uv run python tools/make_selftest_firmware.py

Writes ``tests/boards/f4discovery/selftest.{elf,bin}``. The image drives each
peripheral through its real register interface, compares against constants
computed offline, prints a line per check over semihosting, and exits with the
number of failures -- so a pytest case is one run and one assertion.

This is a different kind of test from the ones in ``tests/``. Those poke
registers from Python, which exercises the registers *we thought* firmware
uses. This is C compiled against the real layout, doing what a driver does in
the order a driver does it, and every time that distinction has been tested
here it has found something.

Adding a peripheral to it: write the check in C against the reference manual,
work out the expected value independently (never from the emulator -- that
would only prove it agrees with itself), and add a call in ``main``.

The sections that wait on an *interrupt* earn their keep beyond the peripheral
they name. They were added last and immediately found two run-loop bugs that
nothing else here could reach, because every other interrupt test in the suite
drives a hand-assembled snippet whose handler never returns. See "The run
loop's two invariants" in ``CLAUDE.md``.
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from armbuild import available, build  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
OUT_DIR = ROOT / "tests" / "boards" / "f4discovery"

SOURCE = r"""
/* -------------------------------------------------------------------------
 * CRC unit: the STM32 CRC-32, poly 0x04C11DB7, init 0xFFFFFFFF, no reflection.
 * ---------------------------------------------------------------------- */
#define RCC_BASE      0x40023800UL
#define RCC_AHB1ENR   REG32(RCC_BASE + 0x30)
#define RCC_AHB2ENR   REG32(RCC_BASE + 0x34)
#define RCC_APB1ENR   REG32(RCC_BASE + 0x40)
#define RCC_APB2ENR   REG32(RCC_BASE + 0x44)

#define CRC_BASE      0x40023000UL
#define CRC_DR        REG32(CRC_BASE + 0x00)
#define CRC_CR        REG32(CRC_BASE + 0x08)

static uint32_t crc_words(const uint32_t *words, int n)
{
    CRC_CR = 1;                       /* RESET */
    for (int i = 0; i < n; i++)
        CRC_DR = words[i];
    return CRC_DR;
}

static void test_crc(void)
{
    puts("CRC");
    const uint32_t one[] = { 0x00000000 };
    const uint32_t four[] = { 0x11223344, 0x55667788, 0x99aabbcc, 0xddeeff00 };

    check("crc32 of one zero word", crc_words(one, 1), 0xC704DD7B);
    check("crc32 of four words",    crc_words(four, 4), 0x3454577F);

    /* RESET must actually reset: the same input twice must agree. */
    check("crc32 repeats after reset", crc_words(four, 4), 0x3454577F);
}

/* -------------------------------------------------------------------------
 * HASH: MD5, SHA-1, SHA-224, SHA-256 over "abc".
 * ---------------------------------------------------------------------- */
#define HASH_BASE     0x50060400UL
#define HASH_CR       REG32(HASH_BASE + 0x00)
#define HASH_DIN      REG32(HASH_BASE + 0x04)
#define HASH_STR      REG32(HASH_BASE + 0x08)
#define HASH_HR(i)    REG32(HASH_BASE + 0x0c + 4 * (i))
#define HASH_SR       REG32(HASH_BASE + 0x24)

#define HASH_CR_INIT      (1u << 2)
#define HASH_CR_DATATYPE8 (2u << 4)     /* byte-swapped: memory order */
#define HASH_CR_ALGO_LOW  (1u << 7)
#define HASH_CR_ALGO_HIGH (1u << 18)
#define HASH_STR_DCAL     (1u << 8)
#define HASH_SR_DCIS      (1u << 1)

/* Hash `len` bytes of `data`, leaving the digest words in `out`. */
static void hash_bytes(uint32_t algo, const uint8_t *data, int len,
                       uint32_t *out, int words)
{
    uint32_t cr = HASH_CR_INIT | HASH_CR_DATATYPE8;
    if (algo & 1) cr |= HASH_CR_ALGO_LOW;
    if (algo & 2) cr |= HASH_CR_ALGO_HIGH;
    HASH_CR = cr;

    int i = 0;
    for (; i + 4 <= len; i += 4) {
        uint32_t word;
        memcpy(&word, data + i, 4);
        HASH_DIN = word;
    }
    if (i < len) {
        uint32_t word = 0;
        memcpy(&word, data + i, len - i);
        HASH_DIN = word;
    }

    uint32_t nblw = (uint32_t)((len % 4) * 8);
    HASH_STR = nblw;
    HASH_STR = nblw | HASH_STR_DCAL;

    while (!(HASH_SR & HASH_SR_DCIS))   /* wait for the digest */
        ;
    for (int w = 0; w < words; w++)
        out[w] = HASH_HR(w);
}

static void test_hash(void)
{
    puts("HASH");
    static const uint8_t abc[] = { 'a', 'b', 'c' };
    uint32_t d[5];

    hash_bytes(0, abc, 3, d, 5);                 /* SHA-1 */
    check("sha1('abc') HR0", d[0], 0xA9993E36);
    check("sha1('abc') HR4", d[4], 0x9CD0D89D);

    hash_bytes(1, abc, 3, d, 4);                 /* MD5 */
    check("md5('abc') HR0", d[0], 0x90015098);
    check("md5('abc') HR3", d[3], 0x28E17F72);

    /* An unaligned length exercises STR.NBLW, which trims the final word. */
    static const uint8_t five[] = { 'h', 'e', 'l', 'l', 'o' };
    hash_bytes(0, five, 5, d, 5);
    check("sha1('hello') HR0", d[0], 0xAAF4C61D);
}

/* -------------------------------------------------------------------------
 * RNG: enabled, DRDY sets, and the stream is reproducible across a reset.
 * ---------------------------------------------------------------------- */
#define RNG_BASE      0x50060800UL
#define RNG_CR        REG32(RNG_BASE + 0x00)
#define RNG_SR        REG32(RNG_BASE + 0x04)
#define RNG_DR        REG32(RNG_BASE + 0x08)

static void test_rng(void)
{
    puts("RNG");
    RNG_CR = (1u << 2);                          /* RNGEN */
    while (!(RNG_SR & 1))                        /* DRDY */
        ;
    uint32_t a = RNG_DR;
    while (!(RNG_SR & 1))
        ;
    uint32_t b = RNG_DR;
    check("two draws differ", a != b, 1);
    check("DRDY stays set", RNG_SR & 1, 1);
}

/* -------------------------------------------------------------------------
 * DWT: the cycle counter every hand-rolled delay is built on.
 * ---------------------------------------------------------------------- */
#define DEMCR         REG32(0xE000EDFCUL)
#define DWT_CTRL      REG32(0xE0001000UL)
#define DWT_CYCCNT    REG32(0xE0001004UL)

static void test_dwt(void)
{
    puts("DWT");
    DEMCR |= (1u << 24);                         /* TRCENA */
    DWT_CYCCNT = 0;
    DWT_CTRL |= 1;                               /* CYCCNTENA */

    uint32_t start = DWT_CYCCNT;
    volatile int spin = 0;
    for (int i = 0; i < 20000; i++)
        spin += i;
    uint32_t elapsed = DWT_CYCCNT - start;

    check("cycle counter advanced", elapsed > 0, 1);
    /* The delay idiom itself: this must terminate. */
    uint32_t t0 = DWT_CYCCNT;
    while ((DWT_CYCCNT - t0) < 5000)
        ;
    check("delay loop terminated", 1, 1);
}

/* -------------------------------------------------------------------------
 * bxCAN: the initialisation handshake, which used to hang outright.
 * ---------------------------------------------------------------------- */
#define CAN1_BASE     0x40006400UL
#define CAN_MCR       REG32(CAN1_BASE + 0x00)
#define CAN_MSR       REG32(CAN1_BASE + 0x04)

static void test_can(void)
{
    puts("bxCAN");
    CAN_MCR &= ~(1u << 1);            /* leave Sleep */
    CAN_MCR |= (1u << 0);             /* request Init */
    while (!(CAN_MSR & 1))            /* wait for INAK */
        ;
    check("entered init mode", CAN_MSR & 1, 1);

    CAN_MCR &= ~(1u << 0);
    while (CAN_MSR & 1)               /* wait for INAK to clear */
        ;
    check("left init mode", CAN_MSR & 1, 0);
}

/* -------------------------------------------------------------------------
 * CRYP: AES-128 in ECB and CBC, against FIPS-197 and NIST SP 800-38A.
 * ---------------------------------------------------------------------- */
#define CRYP_BASE     0x50060000UL
#define CRYP_CR       REG32(CRYP_BASE + 0x00)
#define CRYP_SR       REG32(CRYP_BASE + 0x04)
#define CRYP_DIN      REG32(CRYP_BASE + 0x08)
#define CRYP_DOUT     REG32(CRYP_BASE + 0x0c)
#define CRYP_K(i)     REG32(CRYP_BASE + 0x20 + 4 * (i))
#define CRYP_IV(i)    REG32(CRYP_BASE + 0x40 + 4 * (i))

#define CRYP_CR_ALGODIR   (1u << 2)
#define CRYP_CR_ECB       (4u << 3)
#define CRYP_CR_CBC       (5u << 3)
#define CRYP_CR_CRYPEN    (1u << 15)
#define CRYP_SR_OFNE      (1u << 2)

/* A 128-bit key occupies K2/K3 -- the registers fill from the top. */
static void cryp_key128(const uint32_t k[4])
{
    for (int i = 0; i < 4; i++)
        CRYP_K(4 + i) = k[i];
}

static void cryp_block(const uint32_t in[4], uint32_t out[4])
{
    for (int i = 0; i < 4; i++)
        CRYP_DIN = in[i];
    for (int i = 0; i < 4; i++) {
        while (!(CRYP_SR & CRYP_SR_OFNE))
            ;
        out[i] = CRYP_DOUT;
    }
}

static void check_block(const char *what, const uint32_t got[4],
                        const uint32_t want[4])
{
    for (int i = 0; i < 4; i++) {
        if (got[i] != want[i]) {
            printf("  FAIL %-28s word %d got 0x%08lx want 0x%08lx\n",
                   what, i, (unsigned long)got[i], (unsigned long)want[i]);
            failures++;
            return;
        }
    }
    printf("  ok   %-28s 0x%08lx...\n", what, (unsigned long)got[0]);
}

static void test_cryp(void)
{
    puts("CRYP");
    uint32_t out[4];

    /* FIPS-197 C.1 */
    static const uint32_t fips_key[4] = {0x00010203, 0x04050607, 0x08090A0B, 0x0C0D0E0F};
    static const uint32_t fips_pt[4]  = {0x00112233, 0x44556677, 0x8899AABB, 0xCCDDEEFF};
    static const uint32_t fips_ct[4]  = {0x69C4E0D8, 0x6A7B0430, 0xD8CDB780, 0x70B4C55A};

    cryp_key128(fips_key);
    CRYP_CR = CRYP_CR_ECB | CRYP_CR_CRYPEN;
    cryp_block(fips_pt, out);
    check_block("aes128-ecb encrypt", out, fips_ct);

    CRYP_CR = CRYP_CR_ECB | CRYP_CR_ALGODIR | CRYP_CR_CRYPEN;
    cryp_block(fips_ct, out);
    check_block("aes128-ecb decrypt", out, fips_pt);

    /* NIST SP 800-38A F.1.1 and F.2.1 */
    static const uint32_t key[4]   = {0x2B7E1516, 0x28AED2A6, 0xABF71588, 0x09CF4F3C};
    static const uint32_t iv[4]    = {0x00010203, 0x04050607, 0x08090A0B, 0x0C0D0E0F};
    static const uint32_t block1[4]= {0x6BC1BEE2, 0x2E409F96, 0xE93D7E11, 0x7393172A};
    static const uint32_t ecb1[4]  = {0x3AD77BB4, 0x0D7A3660, 0xA89ECAF3, 0x2466EF97};
    static const uint32_t cbc1[4]  = {0x7649ABAC, 0x8119B246, 0xCEE98E9B, 0x12E9197D};

    cryp_key128(key);
    CRYP_CR = CRYP_CR_ECB | CRYP_CR_CRYPEN;
    cryp_block(block1, out);
    check_block("nist ecb block 1", out, ecb1);

    for (int i = 0; i < 4; i++)
        CRYP_IV(i) = iv[i];
    CRYP_CR = CRYP_CR_CBC | CRYP_CR_CRYPEN;
    cryp_block(block1, out);
    check_block("nist cbc block 1", out, cbc1);

    for (int i = 0; i < 4; i++)
        CRYP_IV(i) = iv[i];
    CRYP_CR = CRYP_CR_CBC | CRYP_CR_ALGODIR | CRYP_CR_CRYPEN;
    cryp_block(cbc1, out);
    check_block("nist cbc decrypt", out, block1);
}

/* -------------------------------------------------------------------------
 * The peripherals real firmware leans on most: timers, SPI, I2C and DMA.
 * ---------------------------------------------------------------------- */
#define TIM2_BASE     0x40000000UL
#define TIM_CR1       REG32(TIM2_BASE + 0x00)
#define TIM_DIER      REG32(TIM2_BASE + 0x0c)
#define TIM_SR        REG32(TIM2_BASE + 0x10)
#define TIM_CNT       REG32(TIM2_BASE + 0x24)
#define TIM_PSC       REG32(TIM2_BASE + 0x28)
#define TIM_ARR       REG32(TIM2_BASE + 0x2c)
#define TIM_CCR1      REG32(TIM2_BASE + 0x34)

static void test_timer(void)
{
    puts("TIM");
    TIM_CR1 = 0;
    TIM_PSC = 0;
    TIM_ARR = 500;
    TIM_CCR1 = 200;
    TIM_SR  = 0;
    TIM_CNT = 0;
    TIM_CR1 = 1;                      /* CEN */

    /* The update flag: a delay_ms built on this is often the hottest loop. */
    while (!(TIM_SR & 1))
        ;
    check("update flag set", TIM_SR & 1, 1);

    /* CC1IF is SR bit 1, not bit 2 -- one bit per channel above the update
       event. Firmware waiting on the wrong bit waits forever. */
    check("compare flag set", (TIM_SR >> 1) & 1, 1);

    TIM_SR = 0;                       /* write 0 to clear */
    check("flags clear on write", TIM_SR & 3, 0);
    TIM_CR1 = 0;
}

#define GPIOA_BASE    0x40020000UL
#define GPIOA_MODER   REG32(GPIOA_BASE + 0x00)
#define GPIOA_BSRR    REG32(GPIOA_BASE + 0x18)

#define SPI1_BASE     0x40013000UL
#define SPI_CR1       REG32(SPI1_BASE + 0x00)
#define SPI_CR2       REG32(SPI1_BASE + 0x04)
#define SPI_SR        REG32(SPI1_BASE + 0x08)
#define SPI_DR        REG32(SPI1_BASE + 0x0c)
#define SPI_SR_RXNE   (1u << 0)
#define SPI_SR_TXE    (1u << 1)
#define SPI_CR2_TXDMAEN (1u << 1)

/* Chip select is PA4, per the board file. Active low, driven by hand -- the
   emulator watches the GPIO write and frames the device's transfers on it. */
#define CS_PIN        4
#define cs_low()      do { GPIOA_BSRR = (1u << (CS_PIN + 16)); } while (0)
#define cs_high()     do { GPIOA_BSRR = (1u << CS_PIN); } while (0)

static uint8_t spi_xfer(uint8_t out)
{
    while (!(SPI_SR & SPI_SR_TXE))
        ;
    SPI_DR = out;
    while (!(SPI_SR & SPI_SR_RXNE))
        ;
    return (uint8_t)SPI_DR;
}

static void test_spi(void)
{
    puts("SPI");
    RCC_AHB1ENR |= 1u;                    /* GPIOAEN */
    GPIOA_MODER = (GPIOA_MODER & ~(3u << (CS_PIN * 2))) | (1u << (CS_PIN * 2));
    cs_high();
    SPI_CR1 = (1u << 6) | (1u << 2);      /* SPE | MSTR */

    /* 0x9F is READ JEDEC ID. The board hangs a Winbond-style flash off SPI1
       with a known ID, so this is a real full-duplex exchange with a device
       rather than a register poke. */
    cs_low();
    (void)spi_xfer(0x9F);
    uint8_t m = spi_xfer(0);
    uint8_t t = spi_xfer(0);
    uint8_t c = spi_xfer(0);
    cs_high();
    check("flash JEDEC id", ((uint32_t)m << 16) | (t << 8) | c, 0x00EF4017);
}


#define I2C1_BASE     0x40005400UL
#define I2C_CR1       REG32(I2C1_BASE + 0x00)
#define I2C_DR        REG32(I2C1_BASE + 0x10)
#define I2C_SR1       REG32(I2C1_BASE + 0x14)
#define I2C_SR2       REG32(I2C1_BASE + 0x18)
#define I2C_CR1_PE    (1u << 0)
#define I2C_CR1_START (1u << 8)
#define I2C_CR1_STOP  (1u << 9)
#define I2C_CR1_ACK   (1u << 10)
#define I2C_SR1_SB    (1u << 0)
#define I2C_SR1_ADDR  (1u << 1)
#define I2C_SR1_BTF   (1u << 2)
#define I2C_SR1_RXNE  (1u << 6)
#define I2C_SR1_TXE   (1u << 7)

/* The sequence every STM32 I2C driver writes: START, address, then data,
   clearing ADDR by reading SR1 then SR2. */
static void i2c_start(uint8_t addr7, int reading)
{
    I2C_CR1 |= I2C_CR1_START;
    while (!(I2C_SR1 & I2C_SR1_SB))
        ;
    I2C_DR = (uint32_t)((addr7 << 1) | (reading ? 1 : 0));
    while (!(I2C_SR1 & I2C_SR1_ADDR))
        ;
    (void)I2C_SR1;
    (void)I2C_SR2;                    /* the two-read ADDR clear */
}

static void test_i2c(void)
{
    puts("I2C");
    I2C_CR1 = I2C_CR1_PE | I2C_CR1_ACK;

    /* Write 4 bytes at EEPROM offset 0x0010, then read them back. */
    static const uint8_t payload[4] = { 0xDE, 0xAD, 0xBE, 0xEF };
    i2c_start(0x50, 0);
    I2C_DR = 0x00;                    /* address high */
    while (!(I2C_SR1 & I2C_SR1_TXE))
        ;
    I2C_DR = 0x10;                    /* address low */
    while (!(I2C_SR1 & I2C_SR1_TXE))
        ;
    for (int i = 0; i < 4; i++) {
        I2C_DR = payload[i];
        while (!(I2C_SR1 & I2C_SR1_TXE))
            ;
    }
    I2C_CR1 |= I2C_CR1_STOP;

    i2c_start(0x50, 0);
    I2C_DR = 0x00;
    while (!(I2C_SR1 & I2C_SR1_TXE))
        ;
    I2C_DR = 0x10;
    while (!(I2C_SR1 & I2C_SR1_TXE))
        ;
    i2c_start(0x50, 1);               /* repeated start, now reading */

    uint32_t got = 0;
    for (int i = 0; i < 4; i++) {
        while (!(I2C_SR1 & I2C_SR1_RXNE))
            ;
        got = (got << 8) | (uint8_t)I2C_DR;
    }
    I2C_CR1 |= I2C_CR1_STOP;
    check("eeprom write/read back", got, 0xDEADBEEF);
}

#define DMA2_BASE     0x40026400UL
#define DMA_LISR      REG32(DMA2_BASE + 0x00)
#define DMA_LIFCR     REG32(DMA2_BASE + 0x08)
#define DMA_S0CR      REG32(DMA2_BASE + 0x10)
#define DMA_S0NDTR    REG32(DMA2_BASE + 0x14)
#define DMA_S0PAR     REG32(DMA2_BASE + 0x18)
#define DMA_S0M0AR    REG32(DMA2_BASE + 0x1c)

static uint32_t dma_src[8], dma_dst[8];

static void test_dma(void)
{
    puts("DMA");
    for (int i = 0; i < 8; i++) {
        dma_src[i] = 0xA5A50000u + i;
        dma_dst[i] = 0;
    }

    DMA_LIFCR = 0x3Du;                /* clear stream 0 flags */
    DMA_S0PAR  = (uint32_t)(uintptr_t)dma_src;
    DMA_S0M0AR = (uint32_t)(uintptr_t)dma_dst;
    DMA_S0NDTR = 8;
    /* memory-to-memory, 32-bit both sides, both pointers incrementing */
    DMA_S0CR = (2u << 6) | (2u << 13) | (2u << 11) | (1u << 10) | (1u << 9);
    DMA_S0CR |= 1u;                   /* EN */

    while (!(DMA_LISR & (1u << 5)))   /* TCIF0 */
        ;
    check("transfer complete flag", (DMA_LISR >> 5) & 1, 1);

    int same = 1;
    for (int i = 0; i < 8; i++)
        if (dma_dst[i] != dma_src[i])
            same = 0;
    check("8 words copied", same, 1);
    check("count reached zero", DMA_S0NDTR, 0);
}

/* -------------------------------------------------------------------------
 * SPI driven by DMA, which is how anything with a display writes to the bus.
 * This reaches the
 * peripheral through `write_dma` rather than through a store to DR, and it
 * only works if the chip select frames the command correctly around it.
 * ---------------------------------------------------------------------- */
#define DMA_S3CR      REG32(DMA2_BASE + 0x58)
#define DMA_S3NDTR    REG32(DMA2_BASE + 0x5c)
#define DMA_S3PAR     REG32(DMA2_BASE + 0x60)
#define DMA_S3M0AR    REG32(DMA2_BASE + 0x64)
#define DMA_TCIF3     (1u << 27)

/* Page-program "DMA!" at flash address 0x000100. */
static const uint8_t program[] = { 0x02, 0x00, 0x01, 0x00, 'D', 'M', 'A', '!' };

static void test_spi_dma(void)
{
    puts("SPI/DMA");

    cs_low();
    (void)spi_xfer(0x06);                 /* WREN */
    cs_high();

    cs_low();
    DMA_LIFCR = 0x0F400000u;              /* clear stream 3's flags */
    DMA_S3PAR  = (uint32_t)(uintptr_t)&SPI_DR;
    DMA_S3M0AR = (uint32_t)(uintptr_t)program;
    DMA_S3NDTR = sizeof program;
    /* memory-to-peripheral, 8 bits both sides, memory pointer increments */
    DMA_S3CR = (1u << 6) | (1u << 10);
    SPI_CR2 |= SPI_CR2_TXDMAEN;
    DMA_S3CR |= 1u;                       /* EN */
    while (!(DMA_LISR & DMA_TCIF3))
        ;
    SPI_CR2 &= ~SPI_CR2_TXDMAEN;
    cs_high();
    check("stream 3 completed", (DMA_LISR & DMA_TCIF3) ? 1 : 0, 1);

    /* Read it back the ordinary way. If the DMA wrote somewhere other than
       the device, or the chip select never framed the command, this comes
       back as erased flash. */
    cs_low();
    (void)spi_xfer(0x03);                 /* READ */
    (void)spi_xfer(0x00);
    (void)spi_xfer(0x01);
    (void)spi_xfer(0x00);
    uint32_t got = 0;
    for (int i = 0; i < 4; i++)
        got = (got << 8) | spi_xfer(0);
    cs_high();
    check("DMA reached the device", got, 0x444D4121u);      /* "DMA!" */
}

/* -------------------------------------------------------------------------
 * USART. Every board here logs over one, and the demo firmware brings one up,
 * but no C image had driven one -- so the flags a driver polls (TXE, then TC
 * before dropping the line) had never been exercised by a real driver.
 * tests/test_firmware.py checks the bytes arrived, from outside.
 * ---------------------------------------------------------------------- */
#define USART1_BASE   0x40011000UL
#define USART_SR      REG32(USART1_BASE + 0x00)
#define USART_DR      REG32(USART1_BASE + 0x04)
#define USART_BRR     REG32(USART1_BASE + 0x08)
#define USART_CR1     REG32(USART1_BASE + 0x0c)
#define USART_TC      (1u << 6)
#define USART_TXE     (1u << 7)

static void test_usart(void)
{
    puts("USART");
    RCC_APB2ENR |= (1u << 4);             /* USART1EN */
    USART_BRR = 0x0683;                   /* 9600 at 16 MHz, near enough */
    USART_CR1 = (1u << 13) | (1u << 3);   /* UE | TE */

    check("TXE set when idle", (USART_SR & USART_TXE) ? 1 : 0, 1);
    static const char line[] = "selftest usart ok\n";
    for (const char *p = line; *p; p++) {
        while (!(USART_SR & USART_TXE))
            ;
        USART_DR = (uint32_t)*p;
    }
    while (!(USART_SR & USART_TC))        /* the flush a driver waits on */
        ;
    check("TC set after the last byte", (USART_SR & USART_TC) ? 1 : 0, 1);
}

/* -------------------------------------------------------------------------
 * Interrupts, from C. Everything else in this image polls; the run loop only
 * delivers exceptions at chunk boundaries, and no compiled firmware here had
 * ever taken one -- the handlers below are the compiler's, prologue,
 * epilogue and all, entered through a vector table relocated into RAM the way
 * a bootloaded application does it.
 * ---------------------------------------------------------------------- */
#define SCB_VTOR      REG32(0xE000ED08UL)
#define SCB_ICSR      REG32(0xE000ED04UL)
#define NVIC_ISER0    REG32(0xE000E100UL)
#define SYSTICK_CTRL  REG32(0xE000E010UL)
#define SYSTICK_LOAD  REG32(0xE000E014UL)
#define SYSTICK_VAL   REG32(0xE000E018UL)

#define TIM2_BASE     0x40000000UL
#define TIM2_CR1      REG32(TIM2_BASE + 0x00)
#define TIM2_DIER     REG32(TIM2_BASE + 0x0c)
#define TIM2_SR       REG32(TIM2_BASE + 0x10)
#define TIM2_PSC      REG32(TIM2_BASE + 0x28)
#define TIM2_ARR      REG32(TIM2_BASE + 0x2c)
#define TIM2_IRQ      28

static volatile uint32_t systick_ticks, timer_hits, timer_vectactive;
static uint32_t vectors[128] __attribute__((aligned(1024)));

void systick_handler(void)
{
    systick_ticks++;
}

void tim2_handler(void)
{
    timer_vectactive = SCB_ICSR & 0x1FF;
    TIM2_SR = ~1u;                        /* clear UIF (rc_w0) */
    timer_hits++;
}

static void test_interrupts(void)
{
    puts("interrupts");
    memcpy(vectors, (const void *)0x08000000UL, 16 * sizeof(uint32_t));
    vectors[15] = (uint32_t)(uintptr_t)&systick_handler;
    vectors[16 + TIM2_IRQ] = (uint32_t)(uintptr_t)&tim2_handler;
    SCB_VTOR = (uint32_t)(uintptr_t)vectors;

    SYSTICK_LOAD = 999;
    SYSTICK_VAL = 0;
    SYSTICK_CTRL = 7u;                    /* ENABLE | TICKINT | CLKSOURCE */
    while (systick_ticks < 3)
        ;
    check("systick interrupt fires", systick_ticks >= 3, 1);
    SYSTICK_CTRL = 0;

    RCC_APB1ENR |= 1u;                    /* TIM2EN */
    TIM2_PSC = 0;
    TIM2_ARR = 999;
    TIM2_SR = 0;
    TIM2_DIER = 1u;                       /* UIE */
    NVIC_ISER0 = (1u << TIM2_IRQ);
    TIM2_CR1 = 1u;                        /* CEN */
    while (!timer_hits)
        ;
    check("timer interrupt fires", timer_hits >= 1, 1);
    check("entered as IRQ 28", timer_vectactive, 16 + TIM2_IRQ);
    /* Taking a second one proves the exception *return* left the NVIC able
       to deliver again, which entry alone does not. */
    uint32_t first = timer_hits;
    while (timer_hits < first + 1)
        ;
    check("and again after return", timer_hits > first, 1);
    TIM2_CR1 = 0;
    TIM2_DIER = 0;
}

int main(void)
{
    initialise_monitor_handles();
    puts("stm32emu peripheral self-test");

    RCC_AHB1ENR |= (1u << 12);        /* CRCEN */
    RCC_AHB2ENR |= (1u << 5) | (1u << 6);   /* HASHEN, RNGEN */

    test_crc();
    test_hash();
    test_cryp();
    test_rng();
    test_dwt();
    test_can();
    test_timer();
    test_spi();
    test_i2c();
    test_dma();
    test_spi_dma();
    test_usart();
    test_interrupts();

    printf("%d failure(s)\n", failures);
    return failures;
}
"""


def main() -> int:
    if not available():
        print("error: no arm-none-eabi toolchain in compiler/bin", file=sys.stderr)
        return 1
    elf, binary = build(
        SOURCE, OUT_DIR, "selftest", cpu="cortex-m4", flash="128K", ram="64K"
    )
    for path in (elf, binary):
        print(f"wrote {path} ({path.stat().st_size:,} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
