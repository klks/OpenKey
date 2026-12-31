/* SPDX-License-Identifier: MIT */
/* What the cmd files share. */
#ifndef OK_APP_CMD_INT_H
#define OK_APP_CMD_INT_H

#include "cmd.h"

/* an answer that goes out over several rounds */
typedef enum { OUT_NONE, OUT_SHOT, OUT_KEYS, OUT_DATA, OUT_READERS, OUT_LF, OUT_EM, OUT_TAG, OUT_FILE, OUT_CARDS, OUT_BLOCK, OUT_HTS, OUT_EM4305, OUT_NSC, OUT_MF, OUT_NT, OUT_PC, OUT_WIFI, OUT_FELICA, OUT_SERVICES } out_t;

extern out_t cmd_sending;

extern uint32_t cmd_next; /* row, sector, block or bin to send */

void cmd_put(const char *s);
void cmd_print(const char *s);
void cmd_printfl(const char *fmt, ...)
#ifdef __GNUC__
    __attribute__((format(printf, 1, 2)))
#endif
    ;
void cmd_done(const char *why);
void cmd_info(void);
void cmd_update_status(void);
void cmd_mem(void);
bool cmd_card_status(void); /* false: cmd_card_services() says the rest */
/* an answer that comes later, its next lines; true: all said */
bool cmd_readers(void);
bool cmd_block_status(void);
bool cmd_em_status(void);
bool cmd_em4305_say(uint32_t *next, void (*print)(const char *));
bool cmd_tag_status(void);
bool cmd_nsc_status(void);
bool cmd_lf_table(void);
bool cmd_number(const char *s, uint32_t most, uint32_t *out);
uint32_t cmd_hex(const char *s, uint8_t *out, uint32_t n, uint32_t most);
uint32_t cmd_words(char *s, char *word[], uint32_t most);
void cmd_acted(void);
void cmd_settings_list(void);
const char *cmd_set(const char *name, const char *value);
void cmd_sound_command(const char *name);
void cmd_test_command(const char *a, const char *b);
void cmd_file_command(const char *c, char *rest);
bool cmd_file_step(void);   /* as cmd_readers() */
void cmd_list_cards(void);
bool cmd_cards_step_out(void);
bool cmd_card_lines(void);
bool cmd_card_services(void);
/* cmd_felica.c: false and why if it did not start */
bool cmd_felica(char *line, const char **why);
bool cmd_felica_say(void);

#endif
