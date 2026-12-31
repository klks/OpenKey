/* SPDX-License-Identifier: MIT */
/* Shared by the parts of this suite. */
#ifndef CARDS_TEST_H
#define CARDS_TEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "cardfile.h"
#include "cards.h"
#include "cmd.h"
#include "edit.h"
#include "fake.h"
#include "fake_plat.h"
#include "ff.h"
#include "memcard.h"
#include "mfc.h"
#include "ok_layout.h"
#include "reading.h"
#include "sectors.h"
#include "t5577.h"
#include "update.h"
#include "volume.h"
#include "work.h"

/* link names: other suites have these too, and all are in one program */
#define checks   cards_t_checks
#define failures cards_t_failures
#define rnd      cards_t_rnd
#define app_ms   cards_t_app_ms
#define unit     cards_t_unit
#define say      cards_t_say
#define sib_a    cards_t_sib_a
#define sib_b    cards_t_sib_b

#define CHECK(cond, ...)                                      \
    do {                                                      \
        checks++;                                             \
        if (!(cond)) {                                        \
            if (failures++ < 20) {                            \
                printf("FAIL %s:%d: ", __FILE__, __LINE__);   \
                printf(__VA_ARGS__);                          \
                printf("\n");                                 \
            }                                                 \
        }                                                     \
    } while (0)

#define SAYS(line, part) CHECK(strstr(say(line), part), "%s -> %s", line, out)

typedef struct {
    uint8_t *bin, *uf2;
    uint32_t len, blocks;
} img_t;

extern long checks, failures;
uint32_t rnd(void);
void make_classic(card_t *c, uint32_t type, uint32_t uid_len);
void make_other(card_t *c, uint32_t uid_len);
void make_em(card_t *c, uint32_t periods);
bool equal(const card_t *a, const card_t *b);
extern char text[1 << 17];
uint32_t write_text(const card_t *c);
extern card_t parsed;
const char *parse(const char *s, size_t n, cardfile_format_t format, uint32_t piece);
const char *parses(const char *s);
void test_round_trip(void);
extern const char example_rfid[];
void test_examples(void);
void test_lf_files(void);
void test_variants(void);
void test_cut_files(void);
void test_fields(void);
void test_suggested_names(void);
void test_journal_errors(void);
void test_fat_copies(void);
extern bool pc_writing;
void tick(uint32_t ms);
void app_ms(uint32_t ms);
void run_op(void);
void run_scan(void);
void unit(void);
bool put_file(const char *path, const void *data, uint32_t n);
int32_t get_file(const char *path, void *data, uint32_t most);
uint64_t drive_picture(char *names, size_t size);
void set_card(const card_t *c);
void save(const card_t *c, const char *name);
extern uint8_t pc_sector[DRIVE_SECTOR_SIZE];
void pc_write(void);
bool pc_poll(bool *changed);
void test_operations(void);
void test_copy(void);
void make_files(uint32_t n);
void test_list(void);
void test_power_cuts(void);
void test_pc(void);
void test_session(void);
const char *say(const char *line);
void test_commands_saved(void);
void test_t55_files(void);
void test_access_bits(void);
void test_edit_commands(void);
void test_wrecked(void);
extern img_t sib_a, sib_b;
img_t image(const char *dir, const char *name);
void test_work_list(void);
void test_work_load(void);
void test_work_save(void);
void test_work_format(void);

#endif
