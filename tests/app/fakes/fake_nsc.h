/* SPDX-License-Identifier: MIT */
/* An NSC card and an NSCK blank, from docs/spec/nsck.md. */
#ifndef FAKE_NSC_H
#define FAKE_NSC_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool blank;        /* fake_card is an NSCK: it answers RATS and the two writes */
    bool card;         /* an NSC card on the back */
    uint8_t id[5];     /* its ID */
    uint8_t ats[80], ats_len; /* 0: RATS is not answered */
    bool written;      /* the blank has taken both halves and the field was off since */
    uint8_t frame[8];  /* what it sends then */
    uint32_t mute;     /* so many writes are neither taken nor answered */
    uint32_t lose;     /* so many are taken, the answer is lost */
    uint8_t answer;    /* instead of A2, 0: A2 */
    bool stays;        /* it goes on answering as a blank */
    bool refuses;      /* a write is answered B2 and not stored */
    bool noise;        /* edges with nothing in them */
    bool jams;         /* REQA and anticollision on the back collide */
    uint32_t faint;    /* so many captures miss the card's frame */
    uint8_t no_halt;   /* HALT is ignored; 2: and it answers REQA while still selected, 3: garbled */
    uint32_t deaf;     /* so many wake-ups are not heard */
    uint32_t garbled;  /* so many anticollision answers come with a collision */
    uint32_t rats_lost; /* so many RATS are not answered */
    uint32_t deaf_after, garbled_after; /* added at each second write */
    bool chatter;      /* a written blank's signal looks like colliding cards */
    bool keeps;        /* written, it still answers as a card; it sends only until a REQA or WUPA */
    bool addressed;
    bool paired;       /* the field off with one half taken is a violation */
    uint32_t writes;   /* 54 frames */
    uint32_t captures;
    uint8_t got, data[8]; /* halves taken, and their bytes */
    bool rats;
    uint8_t mem[256][4];  /* its pages; 51 reads 4 from the one given, after RATS */
    uint32_t reads;       /* 51 frames */
    uint32_t reads_lost;  /* so many are not answered */
} fake_nsc_t;

extern fake_nsc_t fake_nsc;

void fake_nsc_reset(void);
/* a 7-byte blank with this UID on a reader */
void fake_nsck(uint32_t side, const uint8_t uid[7]);
void fake_nsc_card(const uint8_t id[5]);
/* the field of reader 1 or 2 has gone off */
void fake_nsc_field_off(void);
/* a frame to the selected card; returns the bytes of the answer, -1: not its command */
int fake_nsc_command(const uint8_t *f, uint32_t n, uint8_t *out);

#endif
