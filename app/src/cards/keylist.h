/* SPDX-License-Identifier: MIT */
/* The user's Mifare Classic keys: the .txt and .dic files in keys/ on the drive, kept as a copy outside it.
 * The remembered keys (keymem.h) are one of them and come first. docs/KEYS.md */
#ifndef OK_APP_KEYLIST_H
#define OK_APP_KEYLIST_H

#include <stdbool.h>
#include <stdint.h>

#define KEYLIST_MOST  4000u   /* keys of the user's lists */
#define KEYLIST_FILES 16u
#define KEYLIST_BYTES 196608u /* of all files together */
#define KEYMEM_MOST   1000u  /* remembered keys, beside those */

enum { KEYLIST_OVER_KEYS = 1u, KEYLIST_OVER_FILES = 2u, KEYLIST_OVER_SIZE = 4u };

typedef struct {
    uint16_t count, files;
    uint32_t bad, dup; /* lines that are no key; keys that were there already */
    uint32_t over;     /* limits that left something out */
    uint16_t memory;   /* of count: the remembered ones, the first */
} keylist_info_t;

void keylist_init(void); /* takes the stored copy; the drive is looked at later */
void keylist_dirty(void);
bool keylist_stale(void); /* the drive may have other lists */
/* a slice of reading the lists and rewriting the copy if they differ; only while nothing else uses the drive */
void keylist_step(void);

uint32_t keylist_count(void);
bool keylist_key(uint32_t i, uint8_t key[6]);
uint32_t keylist_generation(void);  /* changes when the copy does: indices are no longer valid */
const keylist_info_t *keylist_info(void);
const char *keylist_error(void);    /* of the last look, NULL if it was good */

#endif
