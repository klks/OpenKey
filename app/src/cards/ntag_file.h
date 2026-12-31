/* SPDX-License-Identifier: MIT */
/* The Ultralight and NTAG part of a .nfc file (docs/SAVE.md), behind the lines all types share. */
#ifndef OK_APP_NTAG_FILE_H
#define OK_APP_NTAG_FILE_H

#include <stdint.h>

#include "cardfile.h"

/* line i from "Data format version" on; returns its length, 0 past the last one */
uint32_t ntag_file_line(const card_t *c, uint32_t i, char out[CARDFILE_LINE]);
/* each NULL, or why the file is refused */
const char *ntag_file_take(cardfile_t *p, const char *s);
const char *ntag_file_comment(cardfile_t *p, const char *s);
const char *ntag_file_done(cardfile_t *p);

#endif
