/* SPDX-License-Identifier: MIT */
/* ISO 14443-B: the three frames that tell a card. docs/spec/reader_hf.md section 9. */
#ifndef OK_APP_ISO14443B_H
#define OK_APP_ISO14443B_H

#include <stdbool.h>
#include <stdint.h>

#define ISO_B_ATQB   12u
#define ISO_B_PUPI   4u /* from byte 1 of the ATQB */
#define ISO_B_NUMBER 8u

typedef struct {
    uint8_t atqb[ISO_B_ATQB];
    uint8_t number[ISO_B_NUMBER]; /* of a Chinese ID card */
    bool has_number;
} iso_b_t;

/* REQB after fm_config_b(); true: 12 bytes came */
bool iso_b_request(uint32_t reader, uint8_t atqb[ISO_B_ATQB]);
/* true: the card answered, whatever it said */
bool iso_b_attrib(uint32_t reader, const uint8_t atqb[ISO_B_ATQB]);
/* after ATTRIB; true: 10 bytes came, the first 8 are the number */
bool iso_b_number(uint32_t reader, uint8_t out[ISO_B_NUMBER]);

#endif
