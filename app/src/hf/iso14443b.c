/* SPDX-License-Identifier: MIT */
/* Nothing here can write: REQB, ATTRIB and one read, all fixed but the PUPI. */
#include "iso14443b.h"

#include <string.h>

#include "fm17580.h"

/* true: answered without an error; n: its bytes */
static bool exchange(uint32_t reader, fm_io_t *io, const uint8_t *tx, uint32_t len, uint32_t *n)
{
    memset(io, 0, sizeof *io);
    io->tx = tx;
    io->tx_len = len;
    io->type_b = true;
    if (fm_exchange(reader, io) != FM_DONE || io->errors || io->rx_bits)
        return false;
    *n = io->rx_len;
    return true;
}

bool iso_b_request(uint32_t reader, uint8_t atqb[ISO_B_ATQB])
{
    static const uint8_t reqb[3] = {0x05, 0x00, 0x01}; /* every AFI, one slot */
    fm_io_t io;
    uint32_t n;

    if (!exchange(reader, &io, reqb, sizeof reqb, &n) || n != ISO_B_ATQB)
        return false;
    memcpy(atqb, io.rx, ISO_B_ATQB);
    return true;
}

bool iso_b_attrib(uint32_t reader, const uint8_t atqb[ISO_B_ATQB])
{
    uint8_t tx[9] = {0x1D, 0, 0, 0, 0, 0x00, 0x08, 0x01, 0x08};
    fm_io_t io;
    uint32_t n;

    memcpy(tx + 1, atqb + 1, ISO_B_PUPI);
    return exchange(reader, &io, tx, sizeof tx, &n);
}

bool iso_b_number(uint32_t reader, uint8_t out[ISO_B_NUMBER])
{
    static const uint8_t ask[5] = {0x00, 0x36, 0x00, 0x00, 0x08}; /* bare: no PCB, no CID */
    fm_io_t io;
    uint32_t n;

    if (!exchange(reader, &io, ask, sizeof ask, &n) || n != ISO_B_NUMBER + 2u)
        return false;
    memcpy(out, io.rx, ISO_B_NUMBER);
    return true;
}
