/* SPDX-License-Identifier: MIT */
/* Saved cards (docs/SAVE.md): one file operation at a time, stepped from the main loop, and the
 * list of the files. Reasons are NULL on success. */
#ifndef OK_APP_CARDS_H
#define OK_APP_CARDS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cardfile.h"

#define CARDS_MOST     500u /* in the list */
#define CARDS_NAME_MAX 24u  /* of a name given here, without the extension */
#define CARDS_FILE_MAX 255u /* of a file name put there by a PC */

typedef enum { CARDS_IDLE, CARDS_SUGGEST, CARDS_SAVE, CARDS_RENAME, CARDS_DELETE, CARDS_LOAD, CARDS_REPLACE,
               CARDS_COPY, CARDS_LOOK } cards_op_t;

void cards_init(void);
void cards_step(uint32_t now);

/* start an operation. name NULL: the suggested one. file: a name in cards/ */
const char *cards_save(const char *name);
const char *cards_suggest(void); /* the name a save would take */
const char *cards_replace(void); /* save into the file the card came from */
const char *cards_rename(const char *file, const char *name);
const char *cards_delete(const char *file);
const char *cards_load(const char *file); /* waits for a copy that is being saved */

/* What SIMULATE saves by itself (docs/SAVE.md): the card in memory into the copy of its file, "<name> sim".
 * An operation of the user goes before one that still waits for the PC. */
const char *cards_copy(void);
bool cards_copying(void);
bool cards_copied(void);            /* the last copy is in its file */
const char *cards_copy_error(void); /* why not; NULL too: something of the user's went before. Only here, not in cards_error() */
/* is there such a copy? The answer, once not busy: its name without extension in cards_result(), or none */
const char *cards_look(void);
int cards_looked(void);  /* 1: there is one, 0: none, -1: could not look */
bool cards_file_is_copy(void); /* the card in memory comes from one */

cards_op_t cards_op(void); /* the last one started */
bool cards_busy(void);
bool cards_waiting(void); /* for the PC */
bool cards_writing(void); /* past the wait: not to be interrupted */
void cards_cancel(void);  /* an operation that has not begun to write */
const char *cards_error(void);  /* of the last one */
bool cards_stopped(void);       /* the last one ended by cards_cancel() */
const char *cards_result(void); /* file of a save or rename, name of a suggestion */
bool cards_failed(void);        /* the last change to the drive, with this card in memory */

bool cards_can_save(void);
bool cards_unsaved(void);       /* the card in memory would be lost: in no file, or changed */
const char *cards_file(void);   /* of the card in memory, NULL if it is in none */
bool cards_name_ok(const char *name);
/* any text as a name that cards_name_ok() takes; empty if nothing is left */
void cards_clean_name(const char *s, char out[CARDS_NAME_MAX + 1]);
bool cards_file_ok(const char *file);

/* the list, sorted by name */
void cards_unlist(void); /* the list gives way */
/* read it again; focus: a file to find, or NULL; it is kept, not copied */
void cards_scan(const char *focus);
bool cards_scanning(void);
uint32_t cards_stamp(void);         /* another with every list read */
bool cards_listed(void);            /* the list belongs to the drive as it is now */
const char *cards_list_error(void);
uint32_t cards_count(void);         /* 0 unless listed */
bool cards_more(void);              /* some were left out */
cardfile_kind_t cards_kind(uint32_t i);
bool cards_name(uint32_t i, char *out, size_t size); /* file name, cut to size */
int32_t cards_found(void);          /* row of the focus file, once; else -1 */

#endif
