/* SPDX-License-Identifier: MIT */
#include "uf2.h"

#include <string.h>

void ok_uf2_reset(ok_uf2_rx_t *rx)
{
    memset(rx, 0, sizeof *rx);
}

ok_uf2_result_t ok_uf2_feed(ok_uf2_rx_t *rx, const ok_uf2_block_t *b, uint32_t *off)
{
    if (b->magic0 != UF2_MAGIC_START0 || b->magic1 != UF2_MAGIC_START1 || b->magic_end != UF2_MAGIC_END)
        return OK_UF2_REJECT;
    if (!(b->flags & UF2_FLAG_FAMILYID) || (b->flags & (UF2_FLAG_NOFLASH | UF2_FLAG_CONTAINER)) ||
        b->family != OK_UF2_FAMILY_ID)
        return OK_UF2_REJECT;
    /* one contiguous file from the app base, so "all blocks" means "no holes" */
    if (b->size != OK_UF2_PAYLOAD || b->blocks == 0 || b->blocks > OK_UF2_MAX_BLOCKS ||
        b->block >= b->blocks || b->addr != OK_APP_BASE + b->block * OK_UF2_PAYLOAD)
        return OK_UF2_REJECT;

    ok_uf2_result_t res = OK_UF2_NEW;
    if (rx->blocks != b->blocks) {
        ok_uf2_reset(rx);
        rx->blocks = b->blocks;
        res = OK_UF2_FIRST;
    }

    *off = b->block * OK_UF2_PAYLOAD;
    uint8_t mask = (uint8_t)(1u << (b->block & 7));
    if (rx->seen[b->block / 8] & mask)
        return OK_UF2_DUPLICATE;
    rx->seen[b->block / 8] |= mask;
    rx->count++;
    return res;
}

bool ok_uf2_complete(const ok_uf2_rx_t *rx)
{
    return rx->blocks != 0 && rx->count == rx->blocks;
}
