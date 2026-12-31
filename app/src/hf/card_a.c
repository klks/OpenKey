/* SPDX-License-Identifier: MIT */
#include "card_a.h"

#include <string.h>

#define REQA        0x26u
#define WUPA        0x52u
#define HLTA        0x50u
#define NVB_ALL     0x20u /* anticollision: no UID bits known */
#define NVB_SELECT  0x70u
#define CASCADE_TAG 0x88u
#define SAK_MORE    0x04u /* the UID goes on */

static const uint8_t sel[CARD_A_LEVELS] = {0x93, 0x95, 0x97};

bool card_a_begin(card_a_t *a, const iso_id_t *id)
{
    uint32_t levels = id->uid_len == 4 ? 1 : id->uid_len == 7 ? 2 : id->uid_len == 10 ? 3 : 0;
    const uint8_t *u = id->uid;

    memset(a, 0, sizeof *a);
    if (!levels)
        return false;
    a->levels = (uint8_t)levels;
    memcpy(a->atqa, id->atqa, 2);
    for (uint32_t l = 0; l < levels; l++) {
        uint8_t *p = a->part[l];
        bool more = l + 1 < levels;
        if (more) {
            p[0] = CASCADE_TAG;
            memcpy(p + 1, u, 3);
            u += 3;
        } else {
            memcpy(p, u, 4);
        }
        p[4] = (uint8_t)(p[0] ^ p[1] ^ p[2] ^ p[3]);
        a->sak[l][0] = more ? SAK_MORE : (uint8_t)(id->sak & ~SAK_MORE);
        uint16_t crc = iso_crc_a(a->sak[l], 1);
        a->sak[l][1] = (uint8_t)crc;
        a->sak[l][2] = (uint8_t)(crc >> 8);
    }
    return true;
}

void card_a_field_off(card_a_t *a)
{
    a->state = CARD_A_IDLE;
    a->level = 0;
    a->halted = a->crc = false;
}

uint32_t card_a_fall_back(card_a_t *a)
{
    a->state = a->halted ? CARD_A_HALT : CARD_A_IDLE;
    a->level = 0;
    a->crc = false;
    return 0;
}

uint32_t card_a_frame(card_a_t *a, const uint8_t *rx, uint32_t n, uint8_t tx[CARD_A_TX])
{
    /* from any state but HALT, as the experiment that a reader read: it may start again without field off */
    if (n == 1 && (rx[0] == WUPA || (rx[0] == REQA && a->state != CARD_A_HALT))) {
        a->halted = a->state == CARD_A_HALT;
        a->state = CARD_A_READY;
        a->level = 0;
        a->crc = false;
        memcpy(tx, a->atqa, 2);
        return 2;
    }
    if (a->state == CARD_A_IDLE || a->state == CARD_A_HALT)
        return 0;
    if (a->state == CARD_A_READY && n >= 2 && rx[0] == sel[a->level]) {
        if (rx[1] == NVB_ALL && n == 2) {
            memcpy(tx, a->part[a->level], 5);
            a->crc = true;
            return 5;
        }
        if (rx[1] == NVB_SELECT && n >= 7 && !memcmp(rx + 2, a->part[a->level], 5)) {
            memcpy(tx, a->sak[a->level], 3);
            if (++a->level < a->levels) {
                a->crc = false;
            } else {
                a->state = CARD_A_ACTIVE;
                a->crc = true;
                a->selects++;
            }
            return 3;
        }
        if (rx[1] > NVB_ALL && rx[1] < NVB_SELECT)
            return 0; /* a part of the UID known: not answered bit by bit, still ready */
    }
    if (a->state == CARD_A_ACTIVE && n >= 2 && rx[0] == HLTA && !rx[1]) {
        a->state = CARD_A_HALT;
        a->crc = false;
        return 0;
    }
    return card_a_fall_back(a);
}
