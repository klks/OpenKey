/* SPDX-License-Identifier: MIT */
/* The card in memory; READ is one of its writers. */
#include "memcard.h"

#include <string.h>

#include "reading.h"

static card_t card;
static const card_t *lent;
static uint32_t generation, edits, saved_edits;
static bool from_reader;

void memcard_clear(void)
{
    memset(&card, 0, sizeof card);
    generation = edits = saved_edits = 0;
    from_reader = false;
}

const card_t *memcard(void)
{
    return lent ? lent : &card;
}

void memcard_lend(const card_t *c)
{
    lent = c;
}

card_t *memcard_writable(void)
{
    return &card;
}

void memcard_set(const card_t *c)
{
    reading_forget();
    card = *c;
    generation++;
    saved_edits = edits;
    from_reader = false;
}

void memcard_new(void)
{
    reading_forget();
    generation++;
    edits++;
    from_reader = false;
}

void memcard_begin(card_kind_t kind)
{
    memset(&card, 0, sizeof card);
    card.kind = kind;
    generation++;
    saved_edits = edits;
    from_reader = true;
}

void memcard_edited(void)
{
    edits++;
}

bool memcard_changed(void)
{
    return card.kind != CARD_NONE && edits != saved_edits;
}

uint32_t memcard_edits(void)
{
    return edits;
}

void memcard_saved(uint32_t of_generation, uint32_t at_edits)
{
    if (of_generation == generation)
        saved_edits = at_edits;
}

uint32_t memcard_generation(void)
{
    return generation;
}

bool memcard_from_reader(void)
{
    return from_reader;
}
