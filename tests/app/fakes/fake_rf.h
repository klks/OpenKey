/* SPDX-License-Identifier: MIT */
/* The two reader chips at register level with a card behind them, and a tag at 125 kHz. */
#ifndef FAKE_RF_H
#define FAKE_RF_H

#include <stdbool.h>
#include <stdint.h>

#include "hts_tag.h"
#include "sim_lf.h"

typedef struct {
    bool present;
    uint32_t side; /* reader it lies on */
    uint8_t uid[10], uid_len, atqa[2], sak;
    uint32_t sectors; /* 0: not a Mifare Classic */
    uint8_t data[4096]; /* keys and access bits are in the trailers */
    bool gen1a;         /* 40, 43: then everything without login */
    uint8_t block0;     /* FAKE_NEVER, FAKE_ALWAYS, FAKE_ONCE */
    uint8_t nonces;     /* FAKE_NT_...: its numbers for a login */
    uint8_t jitter;     /* FAKE_NT_WEAK: up to this many steps more, at random; 255: anywhere */
    bool nack;          /* parity right, answer wrong: an encrypted 4-bit 5 (attacks.md section 4) */
    bool gen1b;         /* 40 alone */
    bool sak_at_power;  /* SAK and ATQA come from a written block 0, at the next power-up */
    bool mplus;         /* block 255 answers after any login */
    uint8_t block255[16];
    /* a USCUID kind: its 16 bytes say which wake-up (0, 2), 80 login (11) and shadow mode (10) */
    bool magic;
    uint8_t config[16];
    uint8_t hidden[16];  /* hidden block 0 of an M1-7B */
    bool pfuid;          /* E0 00 is the write of the configuration */
    bool no80write;      /* the 80 login opens, but A0 is refused */
    bool maker;         /* takes 64 and 65 with maker_key */
    uint8_t maker_key[6];
    bool static_enc;    /* a login inside gives the same number every time */
    bool nohalt;        /* ignores HALT, as an FM1208-09 */
    bool seal_nak;      /* the write of the settings is refused */
    bool seal_deaf;     /* the 16 bytes are answered A but not taken */
} fake_card_t;

/* an ISO 14443-B card; it answers only frames of that framing */
typedef struct {
    bool present;
    uint32_t side;
    uint8_t atqb[12], number[8];
    uint32_t atqb_len, number_len; /* of the answers, 0: 12 and 10 */
    bool no_attrib, no_number;     /* silent to these */
} fake_b_t;

extern fake_b_t fake_b;
extern uint32_t fake_b_requests, fake_b_numbers; /* REQB and serial reads sent, to a card or not */
extern uint8_t fake_b_regs[64];                  /* of the chip at the last REQB */
void fake_card_b(uint32_t side);                 /* a Chinese ID card with PUPI 11 22 33 44 */

enum { FAKE_NEVER, FAKE_ALWAYS, FAKE_ONCE };
enum { FAKE_NT_FIXED, FAKE_NT_STATIC, FAKE_NT_WEAK, FAKE_NT_HARD };

extern uint32_t fake_maker_logins; /* 64 and 65 in clear, taken or not */

/* frames with the parity bits as data, the logins of Crypto1 on the unit's side */
extern uint32_t fake_raw_frames;

/* a card beside it that can only be told apart and halted */
typedef struct {
    bool present;
    uint32_t side;
    uint8_t uid[10], uid_len, atqa[2], sak;
} fake_other_t;

#define FAKE_OTHERS 9u

typedef struct {
    bool present;
    uint8_t id[5];
    uint32_t periods;    /* per bit: 64, 32, 16 */
    bool at125, at175;   /* carriers it answers */
    bool at250, at300, at375, at500;
    bool at134;                    /* 134.2 */
    uint32_t weak_khz, weak_every; /* there every nth frame is damaged */
    uint32_t scatter;              /* every nth edge is noise, 0: none */
    uint32_t id2_khz;              /* at this carrier another tag answers, with id2 */
    uint8_t id2[5];
    uint32_t gone_at;              /* fake_now from which it is not there, 0: stays */
    uint32_t miss125;              /* this many of the next fields at 125 are not heard */
    bool inverted, bad_parity, noise_only;
    uint8_t other;          /* 0: EM4100 id; 1: blank, nearly all zeros; 2: other data;
                             * 3: HID of page0[1..3]; 4: FDX-B of page0[1..4] */
    uint32_t from_us, until_us; /* after the carrier: only then on the antenna; 0: always */
    /* a T5577 (at125): coded as block 0 says; its words, read commands answered; periods as given above */
    bool t55, t55_password, t55_deaf; /* with a password or deaf it goes on with what it sends */
    uint32_t page0[8], page1[3];
    uint32_t answer_us;               /* from the command to the first bit; 0: 137 periods */
    uint32_t gone_after, miss;        /* taken away at this command; this one is not heard */
    uint32_t late_us, jitter_us, start_half; /* of falling edges; of all; where in the frame */
    uint32_t password;                /* block 7 counts when block 0 has bit 4 (0x10) */
    uint32_t last_block;              /* the highest that may be written, 0: 4 */
    /* a tag for another carrier: it takes commands there only, so none reaches it; 0: at 125 */
    uint32_t writes_at;
    /* an ID8265 or ID8210 with this password; it sends id until block 0 or 1 is written */
    bool id82;
    uint32_t id82_password, id82_word[2], id82_config;
    bool em4305; /* fake_em is what lies there */
} fake_tag_t;

typedef struct {
    uint32_t word[16];  /* 2 is the password */
    uint16_t refuse;    /* writes to these words do nothing */
    bool logged, silent; /* silent: it sends nothing by itself */
    uint32_t away_from, away_to; /* not there from frame to frame, counted from 1 */
    uint32_t swap_at;   /* at this frame another serial number is there */
    uint32_t blind_us;  /* of each answer, not seen at PB5 */
    bool garble;        /* each answer with a wrong bit */
    uint32_t lead_least; /* a shorter start gap is not heard */
    uint32_t frames, writes;
    uint8_t order[32], order_n; /* the words written to */
} fake_em_t;

extern fake_em_t fake_em;

extern fake_card_t fake_card;
extern fake_tag_t fake_tag;
extern fake_other_t fake_others[FAKE_OTHERS];
extern bool fake_noise;            /* every anticollision answers garbage with a collision */
extern uint32_t fake_collisions;
extern bool fake_chip_missing[2], fake_chip_mute[2];
extern uint8_t fake_version;       /* of both chips */
extern bool fake_fifo_bad;
extern bool fake_hf_field;         /* a foreign 13.56 MHz reader before reader 1 */
extern bool fake_hf_idle;          /* a receiver stops by itself, with nothing */
extern int fake_remove_after;      /* exchanges until the card is taken away, -1 never */
extern bool fake_remove_late;      /* the card does what that exchange says, its answer is lost */
extern uint32_t fake_return_ms;    /* and until it is back, 0 never */
extern bool fake_return_other;     /* a different card comes back */
extern const fake_card_t *fake_twin; /* this one comes back instead */
extern uint32_t fake_swaps;        /* how often it did */
extern uint32_t fake_exchanges, fake_violations, fake_logins;
/* reader 1, one line an event with its ms, while fake_tracing */
extern bool fake_tracing;
extern char fake_trace[8192];
extern bool fake_pb3_low;         /* of the last carrier */
extern uint32_t fake_lf_commands; /* sent at 125 kHz */
extern uint32_t fake_id82_frames;
extern uint32_t fake_far_fields; /* times a carrier above 134.2 kHz came on */
extern uint32_t fake_lf_writes;   /* of those, writes */
/* the T5577 writes, as sent */
#define FAKE_T55_LOG 128u
typedef struct {
    bool password;
    uint32_t block, data;
} fake_t55_frame_t;
extern fake_t55_frame_t fake_t55_log[FAKE_T55_LOG];
extern uint32_t fake_t55_logged;
/* Writing: without this every write frame and wake-up counts as a violation. What a card may
 * get is then up to the test: a block outside fake_plan counts too. */
extern bool fake_may_write;
extern uint8_t fake_plan[32];     /* bit per block, block 0 included */
extern uint32_t fake_writes, fake_block0_writes, fake_wakes; /* A0 frames; of those for block 0; 40 */
extern uint32_t fake_wakes43;
extern void (*fake_block_hook)(uint32_t block, const uint8_t *d); /* each write of 16 bytes, before the card has it */
extern uint32_t fake_forgets; /* this block's writes are answered but not kept */

/* the sealing block and its command count as violations unless the test sets this */
extern bool fake_may_seal;
extern uint32_t fake_seals; /* sealing blocks that left the chip */

/* a K8678, for the session of plat_lf_hts() */
extern hts_tag_t fake_hts;
extern uint32_t fake_hts_sessions;
extern bool fake_hts_stuck; /* the session never ends */
extern bool fake_pb4_high;  /* in the last session */
/* the K8678 model is also what the carrier hears, as an EM4100 tag of its pages 4 and 5 */
extern bool fake_hts_card, fake_hts_quiet; /* quiet: it sends nothing by itself */
/* so many answers to a UID request of hts_write_t come distorted */
extern uint32_t fake_hts_garble;
/* the carrier it is made for, 0: 125; a second one it answers at. fixed: elsewhere than at 125 its
 * programming time stays in us. noack: its "01" after data is not heard */
extern uint32_t fake_hts_khz, fake_hts_also;
extern bool fake_hts_fixed, fake_hts_noack;
/* as PB5 hides them: the "01" to a write command; so many reads after the data of a page */
extern bool fake_hts_nocmd;
extern uint32_t fake_hts_noread;
/* elsewhere than at 125: so many reads after a password lose their front, PB5 still high */
extern uint32_t fake_hts_blind;
/* the carrier where it is half heard, 1: everywhere. mangle: its UID does not decode there, else
 * nothing after the UID comes */
extern uint32_t fake_hts_poor;
extern bool fake_hts_mangle;
extern bool fake_hts_nopass; /* the "01" to the password is not heard */
extern bool fake_hts_nologin; /* nor the one to the login */
extern uint32_t fake_hts_sends; /* its number is heard there too, frames are not answered */
/* before each frame of a session of hts_write_t, counted from 0 over the test */
extern void (*fake_hts_hook)(uint32_t frame);
extern uint32_t fake_hts_frames, fake_hts_lose; /* lose: this frame's answer is not heard */
/* the field was cut with a page in the programming */
extern uint32_t fake_hts_cut;

void fake_rf_reset(void);
uint32_t fake_rf_total(void); /* violations since the start, resets included */
/* a factory card with keys FF.. and access FF 07 80 */
void fake_classic(uint32_t sectors, uint32_t side, uint32_t uid_len);
void fake_sector(uint32_t sector, const uint8_t key_a[6], const uint8_t access[3], const uint8_t key_b[6]);
uint8_t *fake_trailer(uint32_t sector);
/* n-th card beside, with this UID; a Mifare 1K */
void fake_add(uint32_t n, uint32_t side, const uint8_t *uid, uint32_t uid_len);
bool fake_tx_on(void);   /* a reader's transmitter is on */
bool fake_all_off(void); /* both readers in reset and no carrier */
uint32_t fake_lf_khz(void); /* of the carrier, 0 while it is off */

/* acting as a tag: what plat_sim_* was asked for */
typedef struct {
    bool on, high;
    uint32_t khz, starts;
    uint32_t late;       /* what the counter is to say */
    sim_wave_t wave;
    const uint8_t *nsc; /* plat_nsc_sim_start(): the distances, else NULL */
    uint32_t nsc_n;
    void (*again)(void);
    uint64_t since_us;
} fake_sim_t;

extern fake_sim_t fake_sim;

#endif
