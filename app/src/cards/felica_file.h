/* SPDX-License-Identifier: MIT */
/* A FeliCa card as an OpenKey .nfc file (docs/SAVE.md), behind its Filetype and Version lines. */
#ifndef OK_APP_FELICA_FILE_H
#define OK_APP_FELICA_FILE_H

#include <stdint.h>

#include "cardfile.h"

#define FELICA_TYPE "OpenKey FeliCa"

/* line i from the Filetype on; returns its length, 0 past the last one */
uint32_t felica_file_line(const card_t *c, uint32_t i, char out[CARDFILE_LINE]);
/* each NULL, or why the file is refused */
const char *felica_file_take(cardfile_t *p, const char *s);
const char *felica_file_done(cardfile_t *p);

#endif
