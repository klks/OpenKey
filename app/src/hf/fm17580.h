/* SPDX-License-Identifier: MIT */
/* FM17580 card reader chip: registers and one exchange. Bus: plat_rf_*. docs/spec/reader_hf.md
 * fm_exchange() sends anything; only iso14443a.c and iso14443b.c may call it. */
#ifndef OK_APP_FM17580_H
#define OK_APP_FM17580_H

#include <stdbool.h>
#include <stdint.h>

#define FM_READERS 2u
#define FM_TX_MAX 34u /* the longest frame sent */
#define FM_RX_MAX 64u /* the FIFO; FSD of RATS E0 50, check bytes in it */

/* bring-up, docs/spec/reader_hf.md sections 3 and 4; a site that waits otherwise says so there */
#define FM_RESET_MS      6u  /* NPD low, at least 5 ms */
#define FM_BOOT_MS       2u  /* from NPD high to the first look */
#define FM_BOOT_LIMIT_MS 20u /* from NPD high: no version and FIFO by then, no chip */
#define FM_FIELD_MS      6u  /* at least 5 ms before the first command */
#define FM_OFF_MS        35u /* NPD low: the card really without power, before a new try */

/* error bits of an exchange */
#define FM_ERR_PROTOCOL 0x01u
#define FM_ERR_PARITY   0x02u
#define FM_ERR_CRC      0x04u
#define FM_ERR_COLL     0x08u
#define FM_ERR_OVERFLOW 0x10u

typedef enum {
    FM_DONE,    /* answered, or logged in */
    FM_TIMEOUT, /* the chip's timer ran out: no answer */
    FM_DEAD     /* the chip did not say anything in time */
} fm_end_t;

typedef struct {
    const uint8_t *tx;
    uint32_t tx_len;
    uint8_t tx_bits;  /* in the last byte, 0 = 8 */
    uint8_t rx_align; /* bit of the first byte where the answer starts */
    bool tx_crc, rx_crc;
    bool login;       /* the chip's own login command instead of sending */
    bool slow;        /* the answer may take 12 ms: a card that programs */
    bool wait;        /* or 20 ms: a card that says so in its ATS */
    bool raw_parity;  /* parity bits are data, sent and received as they are */
    bool type_b;      /* ISO 14443-B framing, CRC_B both ways; the two CRC flags do not count */
    uint8_t rx[FM_RX_MAX];
    uint32_t rx_len;
    uint8_t rx_bits;  /* in the last byte, 0 = 8 */
    uint8_t errors;
} fm_io_t;

void fm_power(uint32_t reader, bool on); /* off: held in reset, field gone */
uint8_t fm_version(uint32_t reader);     /* 00 or FF: nothing answers */
bool fm_fifo_test(uint32_t reader);
typedef enum { FM_BOOTING, FM_UP, FM_ABSENT } fm_boot_t;
/* a step after NPD high at on_ms: version, then FIFO test, from FM_BOOT_MS; version may be NULL */
fm_boot_t fm_boot_step(uint32_t reader, uint32_t now, uint32_t on_ms, uint8_t *version);
void fm_config(uint32_t reader);         /* ISO 14443-A, 106 kbit/s, field on */
fm_end_t fm_exchange(uint32_t reader, fm_io_t *io);
/* ISO 14443-B, 106 kbit/s, field on (docs/spec/reader_hf.md section 9.1) */
void fm_config_b(uint32_t reader);
/* receiving at 212 kbit/s, field on, the signal on the pin that reaches PA8 (docs/spec/nsck.md) */
void fm_config_212(uint32_t reader);
/* imitating NSC (nsck.md 6.1): its setting, the frame 8 times into the FIFO, Transmit */
void fm_config_nsc(uint32_t reader);
void fm_send_nsc(uint32_t reader, const uint8_t frame[8]);
/* only listening, both transmitters off: a byte in the FIFO means another reader sends */
void fm_listen(uint32_t reader);
void fm_listen_again(uint32_t reader);
bool fm_heard(uint32_t reader);
bool fm_listen_ended(uint32_t reader);
void fm_crypto_off(uint32_t reader);
bool fm_crypto_on(uint32_t reader);      /* a login succeeded */

#endif
