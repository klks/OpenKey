/* SPDX-License-Identifier: MIT */
#include "fm17580.h"

#include <string.h>

#include "plat.h"

enum {
    R_COMMAND = 0x01, R_COM_IEN = 0x02, R_DIV_IEN = 0x03, R_COM_IRQ = 0x04, R_DIV_IRQ = 0x05,
    R_ERROR = 0x06, R_STATUS2 = 0x08, R_FIFO = 0x09, R_LEVEL = 0x0A, R_WATER = 0x0B, R_CONTROL = 0x0C,
    R_FRAMING = 0x0D, R_COLL = 0x0E, R_TX_MODE = 0x12, R_RX_MODE = 0x13, R_TX_CONTROL = 0x14,
    R_TX_ASK = 0x15, R_TX_SEL = 0x16, R_RX_THRESHOLD = 0x18, R_DEMOD = 0x19, R_MF_RX = 0x1D, R_RF_CFG = 0x26,
    R_GSN = 0x27, R_REG23 = 0x23, R_CWGSP = 0x28, R_MODGSP = 0x29, R_T_MODE = 0x2A, R_T_PRESCALER = 0x2B, R_T_RELOAD_H = 0x2C,
    R_T_RELOAD_L = 0x2D, R_VERSION = 0x37, R_ANALOG_TEST = 0x38
};

enum { CMD_IDLE = 0x00, CMD_TRANSMIT = 0x04, CMD_RECEIVE = 0x08, CMD_TRANSCEIVE = 0x0C, CMD_LOGIN = 0x0E, CMD_SOFT_RESET = 0x0F };

#define IRQ_TIMER      0x01u
#define IRQ_IDLE       0x10u
#define IRQ_RECEIVED   0x20u
#define CRYPTO_ON      0x08u
#define FLUSH          0x80u
#define START_SEND     0x80u
#define PARITY_OFF     0x10u  /* in 1D: parity neither made nor checked */
#define EXCHANGE_MS    12u    /* the chip's own timer is 7.64 ms */
#define SLOW_MS        18u    /* and 15 ms for a slow answer */
#define WAIT_MS        26u    /* 20.4 ms */
#define EXCHANGE_POLLS 20000u /* in case the time stands still */

static void put(uint32_t reader, uint8_t reg, uint8_t value)
{
    uint8_t tx[2] = {(uint8_t)(reg << 1), value}, rx[2];

    plat_rf_spi(reader, tx, rx, 2);
}

static uint8_t get(uint32_t reader, uint8_t reg)
{
    uint8_t tx[2] = {(uint8_t)((reg << 1) | 0x80), 0}, rx[2];

    plat_rf_spi(reader, tx, rx, 2);
    return rx[1];
}

static void fifo_put(uint32_t reader, const uint8_t *data, uint32_t n)
{
    uint8_t tx[1 + FM_TX_MAX], rx[1 + FM_TX_MAX];

    tx[0] = R_FIFO << 1;
    memcpy(tx + 1, data, n);
    plat_rf_spi(reader, tx, rx, n + 1);
}

/* one burst, the address again for every byte */
static void fifo_get(uint32_t reader, uint8_t *data, uint32_t n)
{
    uint8_t tx[1 + FM_RX_MAX], rx[1 + FM_RX_MAX];

    memset(tx, (R_FIFO << 1) | 0x80, n);
    tx[n] = 0;
    plat_rf_spi(reader, tx, rx, n + 1);
    memcpy(data, rx + 1, n);
}

void fm_power(uint32_t reader, bool on)
{
    plat_rf_npd(reader, on);
}

uint8_t fm_version(uint32_t reader)
{
    return get(reader, R_VERSION);
}

bool fm_fifo_test(uint32_t reader)
{
    static const uint8_t pattern[2] = {0x5A, 0xA5};
    uint8_t back[2];

    put(reader, R_LEVEL, FLUSH);
    fifo_put(reader, pattern, 2);
    if ((get(reader, R_LEVEL) & 0x7F) != 2)
        return false;
    fifo_get(reader, back, 2);
    return memcmp(back, pattern, 2) == 0;
}

fm_boot_t fm_boot_step(uint32_t reader, uint32_t now, uint32_t on_ms, uint8_t *version)
{
    if (now - on_ms < FM_BOOT_MS)
        return FM_BOOTING;
    uint8_t v = fm_version(reader);
    if (version)
        *version = v;
    if (v != 0x00 && v != 0xFF && fm_fifo_test(reader))
        return FM_UP;
    return now - on_ms >= FM_BOOT_LIMIT_MS ? FM_ABSENT : FM_BOOTING;
}

void fm_config(uint32_t reader)
{
    static const uint8_t regs[][2] = {
        {R_TX_ASK, 0x40},      {R_CONTROL, 0x10},      {R_TX_MODE, 0x00},     {R_RX_MODE, 0x08},
        {R_DEMOD, 0x4D},       {R_CWGSP, 0x3F},        {R_GSN, 0xF4},         {R_RX_THRESHOLD, 0x84},
        {R_RF_CFG, 0x48},      {R_TX_SEL, 0x10},       {R_ANALOG_TEST, 0xCD}, {R_T_MODE, 0x00},
        {R_T_PRESCALER, 0x43}, {R_T_RELOAD_H, 0x02},   {R_T_RELOAD_L, 0xFF},  {R_COM_IEN, 0x80},
        {R_DIV_IEN, 0x80},     {R_COM_IRQ, 0x7F},      {R_DIV_IRQ, 0x7F},     {R_LEVEL, FLUSH},
        {R_COMMAND, CMD_IDLE}, {R_TX_CONTROL, 0x83}, /* field on, last */
    };

    put(reader, R_COMMAND, CMD_SOFT_RESET);
    for (uint32_t i = 0; i < sizeof regs / sizeof regs[0]; i++)
        put(reader, regs[i][0], regs[i][1]);
}

void fm_config_b(uint32_t reader)
{
    static const uint8_t regs[][2] = {
        {R_TX_ASK, 0x00},      {R_CONTROL, 0x10},      {R_TX_MODE, 0x83},     {R_RX_MODE, 0x83},
        {R_DEMOD, 0x4D},       {R_CWGSP, 0x3F},        {R_RX_THRESHOLD, 0x84}, {R_RF_CFG, 0x48},
        {R_T_MODE, 0x00},      {R_T_PRESCALER, 0x43},  {R_T_RELOAD_H, 0x02},  {R_T_RELOAD_L, 0xFF},
        {R_GSN, 0xF3},         {R_MODGSP, 0x10},       {R_REG23, 0xF4},        {R_ANALOG_TEST, 0xCD}, {R_TX_SEL, 0x17},
        {R_COM_IEN, 0x80},     {R_DIV_IEN, 0x80},      {R_COM_IRQ, 0x7F},     {R_DIV_IRQ, 0x7F},
        {R_LEVEL, FLUSH},      {R_COMMAND, CMD_IDLE},  {R_TX_CONTROL, 0x83}, /* field on, last */
    };

    put(reader, R_COMMAND, CMD_SOFT_RESET);
    for (uint32_t i = 0; i < sizeof regs / sizeof regs[0]; i++)
        put(reader, regs[i][0], regs[i][1]);
}

void fm_config_212(uint32_t reader)
{
    static const uint8_t regs[][2] = {
        {R_CONTROL, 0x10}, {R_TX_MODE, 0x00},      {R_RX_MODE, 0x16}, {R_TX_ASK, 0x40},
        {R_TX_SEL, 0x1A},  {R_RX_THRESHOLD, 0x84}, {R_DEMOD, 0x41},   {R_RF_CFG, 0x79},
        {R_GSN, 0xF4},     {R_CWGSP, 0x3F},        {R_ANALOG_TEST, 0xCD}, {R_TX_CONTROL, 0x83},
        {R_COMMAND, CMD_RECEIVE},
    };

    put(reader, R_COMMAND, CMD_SOFT_RESET);
    for (uint32_t i = 0; i < sizeof regs / sizeof regs[0]; i++)
        put(reader, regs[i][0], regs[i][1]);
}

void fm_config_nsc(uint32_t reader)
{
    static const uint8_t regs[][2] = {
        {R_TX_MODE, 0x12}, {R_RX_MODE, 0x00},      {R_WATER, 32},     {R_RX_THRESHOLD, 0x85},
        {R_DEMOD, 0x61},   {0x1C, 0x92},           {R_REG23, 0x2F},   {0x25, 0x87},
        {R_RF_CFG, 0x59},  {R_COM_IEN, 0xAA},      {R_DIV_IEN, 0x80},
    };

    put(reader, R_COMMAND, CMD_SOFT_RESET);
    for (uint32_t i = 0; i < sizeof regs / sizeof regs[0]; i++)
        put(reader, regs[i][0], regs[i][1]);
}

void fm_send_nsc(uint32_t reader, const uint8_t frame[8])
{
    for (uint32_t i = 0; i < 8; i++)
        fifo_put(reader, frame, 8);
    put(reader, R_COMMAND, CMD_TRANSMIT);
}

void fm_listen_again(uint32_t reader)
{
    put(reader, R_COMMAND, CMD_IDLE);
    put(reader, R_LEVEL, FLUSH);
    put(reader, R_COMMAND, CMD_RECEIVE);
}

void fm_listen(uint32_t reader)
{
    static const uint8_t regs[][2] = {
        {R_TX_CONTROL, 0x80},  {R_CONTROL, 0x10},      {R_RX_MODE, 0x08},     {R_DEMOD, 0x4D},
        {R_RX_THRESHOLD, 0x84}, {R_RF_CFG, 0x48},      {R_ANALOG_TEST, 0xCD},
    };

    put(reader, R_COMMAND, CMD_SOFT_RESET);
    for (uint32_t i = 0; i < sizeof regs / sizeof regs[0]; i++)
        put(reader, regs[i][0], regs[i][1]);
    fm_listen_again(reader);
}

bool fm_heard(uint32_t reader)
{
    return get(reader, R_LEVEL) & 0x7F;
}

bool fm_listen_ended(uint32_t reader)
{
    return (get(reader, R_COMMAND) & 0x0F) == CMD_IDLE;
}

fm_end_t fm_exchange(uint32_t reader, fm_io_t *io)
{
    uint8_t framing = io->tx_bits & 7u;
    uint8_t irq = 0;
    fm_end_t end = FM_DEAD;

    io->rx_len = 0;
    io->rx_bits = 0;
    io->errors = 0;
    if (io->tx_len > FM_TX_MAX) { /* a cut frame must not go out */
        io->errors = FM_ERR_OVERFLOW;
        return FM_DEAD;
    }
    put(reader, R_COMMAND, CMD_IDLE);
    put(reader, R_COM_IRQ, 0x7F);
    put(reader, R_LEVEL, FLUSH);
    fifo_put(reader, io->tx, io->tx_len);
    put(reader, R_TX_MODE, io->type_b ? 0x83 : io->tx_crc ? 0x80 : 0x00);
    put(reader, R_RX_MODE, io->type_b ? 0x83 : io->rx_crc ? 0x88 : 0x08);
    put(reader, R_COLL, 0x00);
    put(reader, R_MF_RX, io->raw_parity ? PARITY_OFF : 0x00);
    put(reader, R_T_MODE, 0x80); /* the timer starts after sending */
    /* 2047, 1535 or 767 ticks of 9.95 us */
    put(reader, R_T_RELOAD_H, io->wait ? 0x07 : io->slow ? 0x05 : 0x02);
    framing |= (uint8_t)((io->rx_align & 7u) << 4);
    put(reader, R_FRAMING, framing);
    put(reader, R_COMMAND, io->login ? CMD_LOGIN : CMD_TRANSCEIVE);
    if (!io->login)
        put(reader, R_FRAMING, (uint8_t)(START_SEND | framing));

    uint32_t start = plat_millis();
    uint32_t limit = io->wait ? WAIT_MS : io->slow ? SLOW_MS : EXCHANGE_MS;
    for (uint32_t n = 0; n < EXCHANGE_POLLS && plat_millis() - start < limit; n++) {
        irq = get(reader, R_COM_IRQ);
        if (irq & (io->login ? IRQ_IDLE : IRQ_RECEIVED)) {
            end = FM_DONE;
            break;
        }
        if (irq & IRQ_TIMER) {
            end = FM_TIMEOUT;
            break;
        }
    }
    if (end == FM_DONE) {
        io->errors = get(reader, R_ERROR) & 0x1F;
        if (!io->login) {
            uint32_t n = get(reader, R_LEVEL) & 0x7F;
            io->rx_len = n < FM_RX_MAX ? n : FM_RX_MAX;
            if (n > FM_RX_MAX)
                io->errors |= FM_ERR_OVERFLOW; /* cut */
            if (io->rx_len)
                fifo_get(reader, io->rx, io->rx_len);
            io->rx_bits = get(reader, R_CONTROL) & 7;
        }
    }
    put(reader, R_FRAMING, 0);
    put(reader, R_COMMAND, CMD_IDLE);
    return end;
}

void fm_crypto_off(uint32_t reader)
{
    put(reader, R_STATUS2, 0);
}

bool fm_crypto_on(uint32_t reader)
{
    return get(reader, R_STATUS2) & CRYPTO_ON;
}
