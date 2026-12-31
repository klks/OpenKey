/* SPDX-License-Identifier: MIT */
/* The chip maker's login, docs/spec/attacks.md section 7: READ, the file, WRITE and "keys maker|any"
 * on models of Fudan chips and of cards that refuse 64. */
#include "read_test.h"

#include "cardfile.h"
#include "crypto1.h"
#include "keyfind.h"
#include "write.h"

typedef struct {
    const char *name, *chip;
    uint32_t sectors;
    int key; /* line of mfc_maker_keys it takes, -1: refuses 64 */
    uint8_t sak, mark[11]; /* bytes 5..15 of block 0 */
    bool static_enc;
} kind_t;

static const uint8_t open_access[3] = {0xFF, 0x07, 0x80};

static const kind_t kinds[] = {
    {"FM11RF08S", "FM11RF08S", 16, 0, 0x08, {0x08, 0x04, 0x00, 0x04, 1, 2, 3, 4, 5, 6, 0x90}, true},
    {"FM11RF08", "FM11RF08", 16, 1, 0x08, {0x08, 0x04, 0x00, 0x02, 1, 2, 3, 4, 5, 6, 0x1D}, false},
    {"FM11RF32N", "FM11RF32N", 40, 2, 0x18, {0x18, 0x02, 0x00, 'F', 'D', 'S', '7', '0', 'V', '0', '1'}, true},
    {"the unverified key", "", 16, 3, 0x08, {0x08, 0x04, 0x00, 0x07, 1, 2, 3, 4, 5, 6, 0x22}, false},
    {"NXP", "", 16, -1, 0x08, {0x08, 0x04, 0x00, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69}, false},
    {"a Fudan copy", "", 16, -1, 0x08, {0x08, 0x04, 0x00, 0x04, 1, 2, 3, 4, 5, 6, 0x90}, false},
};

#define SECRET_FROM 2u /* sectors 0 and 1 open with the factory key */

/* its keys are in no list; the two of a sector differ, and no two sectors share one */
static void make(const kind_t *k)
{
    fresh();
    fake_classic(k->sectors, 0, 4);
    fake_card.sak = k->sak;
    memcpy(fake_card.data, fake_card.uid, 4);
    memcpy(fake_card.data + 5, k->mark, 11);
    for (uint32_t s = SECRET_FROM; s < k->sectors; s++) {
        uint8_t a[6] = {0x9A, (uint8_t)s, 0x11, 0x22, 0x33, 0x44}, b[6] = {0x9B, (uint8_t)s, 0x55, 0x66, 0x77, 0x08};
        fake_sector(s, a, hidden_b, b);
    }
    fake_card.maker = k->key >= 0;
    if (k->key >= 0)
        memcpy(fake_card.maker_key, mfc_maker_keys[k->key], 6);
    fake_card.static_enc = k->static_enc;
    fake_card.nonces = FAKE_NT_WEAK;
}

/* returns the ms from the first 64 to the end, 0 if none was sent */
static uint32_t read_it(void)
{
    uint32_t from = 0;

    reading_read(fake_now, WHERE_ALL);
    for (uint32_t i = 0; i < 100000 && reading_active(); i++) {
        step();
        if (!from && fake_maker_logins)
            from = fake_now;
    }
    CHECK(!reading_active(), "the read does not end");
    return from ? fake_now - from : 0;
}

/* a key of a secret sector is never known after a read */
static void no_keys_made_up(const char *what)
{
    const card_t *c = memcard();

    for (uint32_t s = SECRET_FROM; s < mfc_types[c->type].sectors; s++) {
        uint32_t t = (mfc_first_block(s) + mfc_blocks(s) - 1) * 16;
        for (uint32_t i = 0; i < 16; i++)
            CHECK(card_byte_known(c, t + i) == (i >= 6 && i < 10) || !card_byte_known(c, t + i),
                  "%s: key byte %u of sector %u is known", what, i, s);
        CHECK(!c->found[s] && !c->readable_b[s], "%s: a key of sector %u", what, s);
    }
}

static void test_read(void)
{
    for (uint32_t i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        const kind_t *k = &kinds[i];
        make(k);
        uint32_t added = read_it(), secret = k->sectors - SECRET_FROM;
        const card_t *c = memcard();

        ended_well(k->name);
        nothing_invented(k->name);
        no_keys_made_up(k->name);
        CHECK(c->kind == CARD_CLASSIC && mfc_types[c->type].sectors == k->sectors, "%s: the card", k->name);
        CHECK(mfc_keys_found(c) == SECRET_FROM && mfc_keys_readable(c) == SECRET_FROM, "%s: %u keys", k->name,
              (unsigned)mfc_keys_found(c));
        CHECK(!strcmp(mfc_chip_names[c->chip], k->chip), "%s: named \"%s\"", k->name, mfc_chip_names[c->chip]);
        if (k->key < 0) {
            CHECK(mfc_sectors_read(c) == SECRET_FROM && !mfc_maker_sectors(c), "%s: %u sectors", k->name,
                  (unsigned)mfc_sectors_read(c));
            CHECK(fake_maker_logins == MFC_MAKER_KEYS, "%s: %u logins with 64", k->name, (unsigned)fake_maker_logins);
            printf("  read: %u ms more for a card that refuses 64\n", (unsigned)added);
            CHECK(added < 200, "%s: %u ms more", k->name, (unsigned)added);
        } else {
            CHECK(mfc_sectors_read(c) == k->sectors && mfc_maker_sectors(c) == secret && mfc_maker_unkeyed(c) == secret,
                  "%s: %u sectors, %u with the key", k->name, (unsigned)mfc_sectors_read(c),
                  (unsigned)mfc_maker_sectors(c));
            /* the keys in turn, then one login a sector */
            CHECK(fake_maker_logins == (uint32_t)k->key + 1 + secret, "%s: %u logins with 64", k->name,
                  (unsigned)fake_maker_logins);
            printf("  read: %s, %u sectors with the maker's key in %u ms\n", k->name, (unsigned)secret, (unsigned)added);
        }
    }

    make(&kinds[0]); /* all keys known: no 64 at all */
    for (uint32_t s = SECRET_FROM; s < 16; s++)
        fake_sector(s, mad, open_access, common_b);
    read_it();
    CHECK(mfc_sectors_read(memcard()) == 16 && !fake_maker_logins && !memcard()->chip, "an open card");

    make(&kinds[0]); /* a block that no key of the sector may read */
    uint8_t never_read[3];
    access_bytes(7, 0, 0, 1, never_read);
    fake_sector(0, NULL, never_read, NULL);
    read_it();
    CHECK(mfc_sectors_read(memcard()) == 16 && mfc_maker_sectors(memcard()) == 15 &&
              mfc_maker_unkeyed(memcard()) == 14, "blocks closed by the access bits");
    nothing_invented("closed blocks");
}

static void test_away(void)
{
    make(&kinds[1]); /* the second key: a lost card must not skip it */
    read_it();
    uint32_t all = fake_exchanges;

    make(&kinds[1]);
    reading_read(fake_now, WHERE_ALL);
    for (uint32_t i = 0; i < 100000 && reading_active() && !fake_maker_logins; i++)
        step();
    uint32_t first = fake_exchanges - 2;
    for (uint32_t late = 0; late < 2; late++) {
        for (uint32_t at = first; at < all; at++) {
            make(&kinds[1]);
            fake_remove_after = (int)at;
            fake_remove_late = late;
            fake_return_ms = 100;
            read_it();
            ended_well("away and back");
            nothing_invented("away and back");
            no_keys_made_up("away and back");
            CHECK(mfc_sectors_read(memcard()) == 16 && memcard()->chip, "away at %u: %u sectors", (unsigned)at,
                  (unsigned)mfc_sectors_read(memcard()));

            make(&kinds[1]);
            fake_remove_after = (int)at;
            fake_remove_late = late;
            read_it();
            ended_well("away for good");
            nothing_invented("away for good");
        }
    }

    make(&kinds[2]); /* BACK while it reads with the key */
    reading_read(fake_now, WHERE_ALL);
    for (uint32_t i = 0; i < 100000 && reading_active() && fake_maker_logins < 8; i++)
        step();
    CHECK(reading_active() && reading_percent() == 99, "not reading with the key");
    reading_cancel();
    ended_well("BACK");
    nothing_invented("BACK");
    CHECK(reading_partial() && mfc_maker_sectors(memcard()), "stopped: what was read stays");
}

/* ---- the file ---- */

static char text[24000];
static card_t loaded;

static const char *parse_text(const char *s)
{
    static cardfile_t p;

    cardfile_begin(&p, &loaded, FILE_NFC);
    cardfile_feed(&p, (const uint8_t *)s, (uint32_t)strlen(s));
    return cardfile_end(&p);
}

static void write_text(const card_t *c)
{
    uint32_t n = 0, len;
    char line[CARDFILE_LINE];

    for (uint32_t i = 0; (len = cardfile_line(c, i, line)) != 0; i++) {
        CHECK(len == strlen(line) && len < CARDFILE_LINE && n + len < sizeof text, "line %u", (unsigned)i);
        memcpy(text + n, line, len);
        n += len;
    }
    text[n] = 0;
}

static void test_file(void)
{
    for (uint32_t i = 0; i < 3; i++) {
        make(&kinds[i]);
        read_it();
        const card_t *c = memcard();
        write_text(c);
        char line[80], list[MFC_LIST];
        mfc_maker_list(c, list);
        snprintf(line, sizeof line, "\n# OpenKey maker key sectors: %s\n", list);
        CHECK(strstr(text, line) && strstr(text, "a sector key shown as ?? is not known"), "marks");
        snprintf(line, sizeof line, "\n# OpenKey chip: %s\n", kinds[i].chip);
        CHECK(strstr(text, line), "chip");
        CHECK(strstr(text, "\nBlock 11: ?? ?? ?? ?? ?? ?? 78 77 88 "), "keys as ??");
        const char *why = parse_text(text);
        CHECK(!why, "%s: %s", kinds[i].name, why);
        CHECK(!why && loaded.chip == c->chip && !memcmp(loaded.maker, c->maker, sizeof c->maker) &&
                  !memcmp(loaded.known, c->known, sizeof c->known) && !memcmp(loaded.found, c->found, sizeof c->found),
              "%s: loaded differs", kinds[i].name);
    }
    CHECK(!strcmp(mfc_chip_names[CHIP_32N], "FM11RF32N"), "names");
    /* a file from before the marks, and marks that are wrong */
    static char bad[24100];
    char *at = strstr(text, "# OpenKey chip");
    CHECK(at != NULL, "no mark");
    if (!at)
        return;
    *at = 0;
    static const char open[] = "# OpenKey needs its end line\n";
    char *early = strstr(text, open);
    CHECK(early != NULL, "no early mark");
    if (early)
        memmove(early, early + sizeof open - 1, strlen(early + sizeof open - 1) + 1);
    CHECK(!parse_text(text) && !loaded.chip && !mfc_maker_sectors(&loaded), "without the marks");
    static const char *const wrong[] = {"maker key sectors: 40", "maker key sectors: 3-2", "maker key sectors: x",
                                        "maker key sectors: 1,2", "maker key sectors: 1 ", "chip: FM99",
                                        "maker key sectors: 4294967297"};
    for (uint32_t i = 0; i < sizeof wrong / sizeof wrong[0]; i++) {
        snprintf(bad, sizeof bad, "%s# OpenKey %s\n", text, wrong[i]);
        const char *why = parse_text(bad);
        /* a space at the end of a line goes */
        CHECK((why != NULL) == (i != 4), "%s: %s", wrong[i], why ? why : "taken");
    }
}

/* ---- WRITE ---- */

static char said[2000];

static void collect(void *ctx, const char *s, bool red)
{
    (void)ctx;
    (void)red;
    snprintf(said + strlen(said), sizeof said - strlen(said), "%s\n", s);
}

static const char *shown(void)
{
    said[0] = 0;
    write_lines(collect, NULL);
    return said;
}

static void settle_write(void)
{
    for (uint32_t i = 0; i < 200000 && (write_state() == WRITE_LOOKING || write_state() == WRITE_WRITING); i++)
        write_step(++fake_now);
}

static void test_write(void)
{
    static card_t copy;
    static uint8_t before[1024];

    make(&kinds[0]);
    read_it();
    copy = *memcard();

    fresh();
    fake_classic(16, 0, 4);
    fake_card.uid[3] ^= 0x10;
    memcpy(fake_card.data, fake_card.uid, 4);
    fake_card.data[4] = (uint8_t)(fake_card.uid[0] ^ fake_card.uid[1] ^ fake_card.uid[2] ^ fake_card.uid[3]);
    fake_card.block0 = FAKE_ALWAYS;
    memcpy(before, fake_card.data, sizeof before);
    /* block 0 of the original needs its check byte */
    copy.data[4] = (uint8_t)(copy.data[0] ^ copy.data[1] ^ copy.data[2] ^ copy.data[3]);
    memcard_set(&copy);
    fake_may_write = true;
    for (uint32_t b = 0; b < 64; b++) {
        if (b % 4 != 3 || b < 4 * SECRET_FROM)
            fake_plan[b / 8] |= (uint8_t)(1u << (b % 8));
    }
    write_look(fake_now);
    settle_write();
    CHECK(write_state() == WRITE_READY && write_allowed(), "look:\n%s", shown());
    CHECK(strstr(shown(), "Sectors 2 to 15: keys unknown.\nThe blank keeps its keys and access there.") &&
              !strstr(said, "unknown and stay"), "shown:\n%s", said);
    write_go(fake_now, NULL);
    settle_write();
    if (write_state() == WRITE_ASKING) {
        write_answer(fake_now, "04A1B2C3");
        settle_write();
    }
    CHECK(write_state() == WRITE_DONE && write_result() == WRITE_COMPLETE, "written:\n%s", shown());
    CHECK(strstr(shown(), "Data copied, not the keys.") && !strstr(said, "Copy complete") &&
              strstr(said, "its reader may refuse"), "result:\n%s", said);
    CHECK(!fake_violations, "%u violations", fake_violations);
    for (uint32_t b = 1; b < 64; b++) {
        if (b % 4 == 3 && b >= 4 * SECRET_FROM)
            CHECK(!memcmp(fake_card.data + 16 * b, before + 16 * b, 16), "trailer %u was written", (unsigned)b);
        else if (b % 4 != 3)
            CHECK(!memcmp(fake_card.data + 16 * b, copy.data + 16 * b, 16), "block %u", (unsigned)b);
    }
}

/* ---- "keys maker" and "keys any" ---- */

static void read_in_app(const kind_t *k)
{
    make(k);
    fake_card_t made = fake_card;
    unit();
    app_ms(3000); /* the start is over */
    fake_card = made;
    say("read");
    for (uint32_t i = 0; i < 100000 && reading_active(); i++)
        app_ms(1);
    CHECK(memcard()->kind == CARD_CLASSIC, "%s: not read", k->name);
}

static const keys_result_t *job(const char *line)
{
    say(line);
    for (uint32_t i = 0; i < 2 * KEYS_LIMIT_MS && keys_busy(); i++)
        app_ms(1);
    CHECK(!keys_busy() && fake_all_off(), "%s: still running or a field on", line);
    CHECK(!fake_violations && !fake_writes, "%s: %u violations", line, fake_violations);
    say("keys");
    return keys_result();
}

/* a sample against the sector's true key: the number it encrypts, and the parity it was sent with */
static bool sample_fits(const keys_result_t *r, uint32_t i)
{
    crypto1_t c;
    uint32_t uid = (uint32_t)r->uid[0] << 24 | (uint32_t)r->uid[1] << 16 | (uint32_t)r->uid[2] << 8 | r->uid[3];
    uint32_t nt = 0;
    uint8_t err = 0;

    crypto1_init(&c, fake_trailer(i / 2) + (i % 2 ? 10 : 0));
    for (uint32_t b = 0; b < 4; b++) {
        uint8_t enc = (uint8_t)(r->inside[i] >> (24 - 8 * b));
        uint8_t p = (uint8_t)(enc ^ crypto1_byte(&c, (uint8_t)((uid >> (24 - 8 * b)) ^ enc), true));
        uint32_t sent = odd_parity8(p) ^ crypto1_peek(&c);
        err |= (uint8_t)((sent ^ odd_parity8(enc)) << b);
        nt = nt << 8 | p;
    }
    return nt == r->clear[i] && err == r->err[i];
}

static void test_collect(void)
{
    for (uint32_t i = 0; i < 3; i += 2) {
        read_in_app(&kinds[i]);
        uint32_t start = fake_now, n = 2 * kinds[i].sectors;
        const keys_result_t *r = job("keys maker");
        printf("  keys maker: %u samples in %u ms\n", r->samples, (unsigned)(fake_now - start));
        CHECK(r->state == KEYS_DONE && r->samples == n && r->maker == (uint8_t)kinds[i].key, "%s: %u samples\n%s",
              kinds[i].name, r->samples, out);
        uint32_t good = 0;
        for (uint32_t s = 0; s < n; s++)
            good += sample_fits(r, s);
        CHECK(good == n, "%s: %u of %u samples fit", kinds[i].name, (unsigned)good, (unsigned)n);
        CHECK(strstr(out, "maker 0 a nt ") && strstr(out, "chip FM11RF"), "printed:\n%s", out);
    }

    read_in_app(&kinds[1]); /* not static encrypted */
    const keys_result_t *r = job("keys maker");
    CHECK(r->state == KEYS_FAILED && strstr(out, "why the encrypted number is not static"), "weak:\n%s", out);
    read_in_app(&kinds[4]);
    r = job("keys maker");
    CHECK(r->state == KEYS_FAILED && fake_maker_logins == 2 * MFC_MAKER_KEYS, "refusing card: %u", fake_maker_logins);

    read_in_app(&kinds[0]); /* the time limit, stop, the card taken away */
    say("keys maker");
    app_ms(50);
    CHECK(keys_busy(), "not running");
    fake_now += KEYS_LIMIT_MS;
    app_ms(5);
    CHECK(!keys_busy() && keys_result()->state == KEYS_FAILED && fake_all_off(), "no time limit");
    say("keys maker");
    app_ms(50);
    say("keys stop"); /* BACK does the same: ui.c, on any page */
    app_ms(50);
    CHECK(!keys_busy() && keys_result()->state == KEYS_STOPPED && fake_all_off(), "stop");
    for (uint32_t at = 0; at < 120; at += 3) {
        read_in_app(&kinds[0]);
        fake_remove_after = (int)at;
        r = job("keys maker");
        CHECK(r->state == KEYS_FAILED, "torn at %u: state %u", (unsigned)at, r->state);
    }
}

static void test_any(void)
{
    char line[320];
    uint32_t n;

    read_in_app(&kinds[0]);
    n = (uint32_t)snprintf(line, sizeof line, "keys any 11 a ");
    for (uint32_t i = 0; i < KEYS_LIST; i++) {
        if (i == 5)
            n += (uint32_t)snprintf(line + n, sizeof line - n, "9A0211223344");
        else
            n += (uint32_t)snprintf(line + n, sizeof line - n, "0102030405%02X", i);
    }
    const keys_result_t *r = job(line);
    CHECK(r->state == KEYS_DONE && r->good && r->tried == 5, "the sixth key: %u\n%s", r->tried, out);
    CHECK(strstr(out, "any good 9A0211223344") && strstr(out, "tried 6"), "said:\n%s", out);
    memcpy(strstr(line, "9A0211223344"), "0102030405FF", 12);
    uint32_t start = fake_now;
    r = job(line);
    CHECK(r->state == KEYS_DONE && !r->good && r->tried == KEYS_LIST, "none: %u\n%s", r->tried, out);
    printf("  keys any: %u keys in %u ms\n", KEYS_LIST, (unsigned)(fake_now - start));
    say("keys any 11 a 0102");
    CHECK(strstr(out, "error keys ["), "short key: %s", out);
    for (uint32_t at = 0; at < 60; at++) {
        read_in_app(&kinds[0]);
        fake_remove_after = (int)at;
        fake_return_ms = 30;
        r = job(line);
        CHECK(r->state == KEYS_FAILED || (r->state == KEYS_DONE && r->tried == KEYS_LIST), "torn at %u", (unsigned)at);
    }
}

void test_maker(void)
{
    test_read();
    test_away();
    test_file();
    test_write();
    test_collect();
    test_any();
}
