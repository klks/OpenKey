/* SPDX-License-Identifier: MIT */
/* Ultralight and NTAG: reading, files, edits and WRITE on the model of fake_nt.c. */
#include "ntag_test.h"
#include "fake_text.h"

int ntag_suite(void);

long checks, failures;

static const uint8_t pwd[4] = {0x31, 0x32, 0x33, 0x34}, pack[2] = {0xAB, 0xCD};

static char said[2000];

static void collect(void *ctx, const char *s, bool red)
{
    (void)ctx;
    snprintf(said + strlen(said), sizeof said - strlen(said), "%s%s\n", red ? "!" : "", s);
}

const char *lines(void)
{
    said[0] = 0;
    write_lines(collect, NULL);
    return said;
}

void fresh(void)
{
    write_abort();
    fake_rf_reset();
    fake_plat_reset();
    fake_now = 1000;
    reading_init();
}

static bool finish(uint32_t limit)
{
    for (uint32_t i = 0; i < limit && reading_active(); i++)
        reading_step(++fake_now);
    return !reading_active();
}

static bool read_it(void)
{
    reading_read(fake_now, WHERE_ALL);
    return finish(30000);
}

void quiet(const char *what)
{
    CHECK(fake_all_off(), "%s: something is left on", what);
    CHECK(!fake_violations, "%s: %u violations", what, (unsigned)fake_violations);
}

/* nothing is claimed that the tag does not hold */
static void nothing_invented(const char *what)
{
    const card_t *c = memcard();

    if (c->kind != CARD_ULTRALIGHT)
        return;
    for (uint32_t i = 0; i < CARD_BYTES; i++) {
        if (card_byte_known(c, i) && c->data[i] != fake_nt.mem[i]) {
            CHECK(0, "%s: page %u byte %u is %02X, the tag has %02X", what, i / 4, i % 4, c->data[i], fake_nt.mem[i]);
            return;
        }
    }
}

/* the card in memory as a fresh read of a tag of this type */
card_t memory_of(nt_type_t type)
{
    fresh();
    fake_ntag(type, 0);
    CHECK(read_it(), "read");
    card_t c = *memcard();
    fake_nt.on = false;
    fake_card.present = false;
    return c;
}

/* ---- reading ---- */

static const uint8_t all_types[] = {NT_UL, NT_UL11, NT_UL21, NT_NANO, NT_ULC, NT_203, NT_210, NT_212, NT_213, NT_215,
                                    NT_216, NT_I2C1K, NT_I2CP1K, NT_MIKRON, NT_FEIJU213, NT_FM11, NT_UNKNOWN};

static void test_types(void)
{
    for (uint32_t i = 0; i < sizeof all_types; i++) {
        nt_type_t type = (nt_type_t)all_types[i];
        const nt_info_t *t = &nt_types[type];
        const char *what = t->name;

        fresh();
        fake_ntag(type, i & 1);
        fake_nt.counter[2] = 0x010203;
        CHECK(read_it(), "%s: no end", what);
        const card_t *c = memcard();
        CHECK(reading_state() == READ_DONE && c->kind == CARD_ULTRALIGHT && c->nt.type == type, "%s: kind %d type %u",
              what, c->kind, c->nt.type);
        uint32_t pages = type == NT_I2C1K || type == NT_I2CP1K ? NT_PAGES_MOST : fake_nt.pages;
        CHECK(c->nt.pages == pages, "%s: %u pages of %u", what, c->nt.pages, (unsigned)pages);
        uint32_t hidden = (t->pwd ? 2 : 0) + (type == NT_ULC ? 4 : 0);
        CHECK(nt_pages_read(c) == pages - hidden, "%s: %u pages read of %u", what, (unsigned)nt_pages_read(c),
              (unsigned)pages);
        CHECK(!(c->nt.has & NT_HAS_VERSION) == !fake_nt.has_version, "%s: version", what);
        CHECK(!(c->nt.has & NT_HAS_SIGNATURE) == !(t->flags & NT_SIG), "%s: signature", what);
        if (t->flags & NT_SIG)
            CHECK(!memcmp(c->nt.signature, fake_nt.signature, 32), "%s: signature bytes", what);
        if (t->flags & NT_CNT3)
            CHECK(c->nt.counter[2] == 0x010203, "%s: counter", what);
        CHECK(!fake_nt.auths && !fake_writes, "%s: a password or a write", what);
        nothing_invented(what);
        quiet(what);

        fresh();
        fake_ntag(type, 0);
        reading_detect(fake_now, WHERE_ALL);
        CHECK(finish(30000), "%s: detect has no end", what);
        CHECK(reading_found_count() == 1, "%s: %u found", what, (unsigned)reading_found_count());
        if (reading_found_count() == 1) {
            char name[24], id[2 * ISO_UID_MAX + 1];
            reading_describe(reading_found(0), name, sizeof name, id);
            CHECK(!strcmp(name, t->brief) && !strcmp(id, "04112233445566"), "%s: listed as %s %s", what, name, id);
        }
        CHECK(!fake_nt.auths, "%s: detect sends no password", what);
        quiet(what);
    }
}

/* the counter of an NTAG only when it is on */
static void test_counter(void)
{
    fresh();
    fake_ntag(NT_213, 0);
    fake_nt_page(42)[0] = 0x10;
    fake_nt.counter[2] = 77;
    CHECK(read_it() && memcard()->nt.counter[2] == 77, "counter on: %u", (unsigned)memcard()->nt.counter[2]);
    quiet("counter");
}

static void protect(nt_type_t type, uint32_t first, uint32_t access)
{
    const nt_info_t *t = &nt_types[type];

    fake_ntag(type, 0);
    fake_nt_page(t->cfg)[3] = (uint8_t)first;
    fake_nt_page(t->cfg + 1u)[0] = (uint8_t)access;
    memcpy(fake_nt_page(t->pwd), pwd, 4);
    memcpy(fake_nt_page(t->pwd + 1u), pack, 2);
}

/* a card in memory, as from a file, that knows the password */
static void with_password(nt_type_t type, const uint8_t p[4], int authlim)
{
    static card_t c;
    const nt_info_t *t = &nt_types[type];
    static const uint8_t uid[7] = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66};

    memset(&c, 0, sizeof c);
    c.kind = CARD_ULTRALIGHT;
    c.nt.type = (uint8_t)type;
    c.nt.pages = t->pages;
    memcpy(c.id.uid, uid, 7);
    c.id.uid_len = 7;
    card_put(&c, t->pwd * 4u, p, 4);
    if (authlim >= 0) {
        uint8_t access[4] = {(uint8_t)authlim, 0, 0, 0};
        card_put(&c, (t->cfg + 1u) * 4, access, 4);
    }
    memcard_set(&c);
}

static void test_password(void)
{
    static const uint8_t wrong[4] = {9, 9, 9, 9};

    for (uint32_t i = 0; i < 3; i++) {
        static const uint8_t types[] = {NT_UL11, NT_213, NT_216};
        nt_type_t type = (nt_type_t)types[i];
        const nt_info_t *t = &nt_types[type];

        /* protected for reading, no password at hand: nothing rolled over into the image */
        for (uint32_t first = 4; first < 12; first++) {
            fresh();
            protect(type, first, 0x80);
            CHECK(read_it(), "no end");
            const card_t *c = memcard();
            CHECK(c->kind == CARD_ULTRALIGHT && nt_pages_read(c) == first, "%s from %u: %u read", t->brief,
                  (unsigned)first, (unsigned)nt_pages_read(c));
            CHECK(!strcmp(TX(nt_password(c)), "protected"), "%s: %s", t->brief, nt_password(c));
            CHECK(!fake_nt.auths, "a password out of nowhere");
            nothing_invented("protected");
            quiet("protected");
        }

        /* with it: everything, password and PACK too */
        fresh();
        protect(type, 4, 0x80);
        with_password(type, pwd, -1);
        CHECK(read_it(), "no end");
        const card_t *c = memcard();
        CHECK(fake_nt.auths >= 1 && !fake_nt.wrong, "%s: %u tries, %u wrong", t->brief, (unsigned)fake_nt.auths,
              (unsigned)fake_nt.wrong);
        CHECK(nt_pages_read(c) == t->pages && !memcmp(c->data + 4 * t->pwd, pwd, 4) &&
                  !memcmp(c->data + 4 * t->pwd + 4, pack, 2),
              "%s: %u read", t->brief, (unsigned)nt_pages_read(c));
        CHECK(!strcmp(TX(nt_password(c)), "read and write"), "%s: %s", t->brief, nt_password(c));
        nothing_invented("password");
        quiet("password");

        /* a wrong one goes out once, however often it is read */
        fresh();
        protect(type, 4, 0x80);
        with_password(type, wrong, -1);
        CHECK(read_it(), "no end");
        with_password(type, wrong, -1);
        CHECK(read_it(), "no end");
        CHECK(fake_nt.wrong == 1 && fake_nt.auths == 1, "%s: %u wrong tries", t->brief, (unsigned)fake_nt.wrong);
        nothing_invented("wrong password");
        quiet("wrong password");

        /* a limit of wrong tries: never, whether the tag or the file says so */
        fresh();
        protect(type, 4, 0x03); /* writing only: the configuration can be read */
        with_password(type, pwd, 0);
        CHECK(read_it() && !fake_nt.auths, "%s: tried with a limit on the tag", t->brief);
        quiet("limit on the tag");

        fresh();
        protect(type, 4, 0x83);
        with_password(type, pwd, 3);
        CHECK(read_it() && !fake_nt.auths, "%s: tried with a limit in the file", t->brief);
        quiet("limit in the file");

        /* protected for writing only: read anyway, the password checked and kept */
        fresh();
        protect(type, 4, 0);
        with_password(type, pwd, 0);
        CHECK(read_it(), "no end");
        CHECK(fake_nt.auths == 1 && !memcmp(memcard()->data + 4 * t->pwd, pwd, 4), "%s: not kept", t->brief);
        CHECK(!strcmp(TX(nt_password(memcard())), "for writing"), "%s", nt_password(memcard()));
        nothing_invented("write protected");
        quiet("write protected");

        /* another UID: the password is for one tag */
        fresh();
        protect(type, 4, 0x80);
        with_password(type, pwd, 0);
        fake_card.uid[6] = 0x67;
        CHECK(read_it() && !fake_nt.auths, "%s: tried on another tag", t->brief);
        quiet("other tag");
    }
}

static void test_bad_cards(void)
{
    static const uint8_t other[4] = {0x11, 0x22, 0x33, 0x44};

    /* a second card beside */
    fresh();
    fake_ntag(NT_213, 0);
    fake_add(0, 0, other, 4);
    reading_detect(fake_now, WHERE_ALL);
    CHECK(finish(30000) && reading_found_count() == 2, "two: %u", (unsigned)reading_found_count());
    char name[24], id[2 * ISO_UID_MAX + 1];
    for (uint32_t i = 0; i < reading_found_count(); i++) {
        reading_describe(reading_found(i), name, sizeof name, id);
        if (strlen(id) == 14)
            CHECK(!strcmp(name, "NTAG213"), "two: %s", name);
    }
    quiet("two");

    /* wrong answers */
    for (uint32_t n = 1; n < 40; n++) {
        fresh();
        fake_ntag(NT_213, 0);
        fake_nt.garble = n;
        CHECK(read_it(), "garble %u: no end", (unsigned)n);
        nothing_invented("garbled");
        quiet("garbled");
    }

    /* taken away at every exchange, for good and for a moment */
    for (uint32_t back = 0; back < 2; back++) {
        for (int at = 0; at < 90; at++) {
            fresh();
            fake_ntag(NT_213, 0);
            fake_remove_after = at;
            fake_return_ms = back ? 300 : 0;
            CHECK(read_it(), "removed at %d: no end", at);
            nothing_invented("removed");
            quiet("removed");
            const card_t *c = memcard();
            if (back && at > 10 && c->kind == CARD_ULTRALIGHT)
                CHECK(nt_pages_read(c) == 43, "removed at %d and back: %u pages", at, (unsigned)nt_pages_read(c));
        }
    }

    /* cancelled */
    for (uint32_t at = 1; at < 400; at += 7) {
        fresh();
        fake_ntag(NT_216, 0);
        reading_read(fake_now, WHERE_ALL);
        finish(at);
        reading_cancel();
        CHECK(fake_all_off(), "cancel at %u", (unsigned)at);
        nothing_invented("cancelled");
    }

    /* a Classic copy with the SAK of an Ultralight */
    fresh();
    fake_classic(16, 0, 7);
    fake_card.sak = 0;
    CHECK(read_it() && memcard()->kind == CARD_CLASSIC, "classic: %d", memcard()->kind);
    quiet("classic");
}

/* ---- what a card says ---- */

static void test_ndef(void)
{
    static const uint8_t url[] = {0x01, 0x03, 0xA0, 0x0C, 0x34, 0x03, 0x0D, 0xD1, 0x01, 0x09, 'U', 0x04,
                                  'a',  '.',  'b',  '/',  'c',  'd',  'e',  'f',  0xFE};
    static const uint8_t text[] = {0x03, 0x0A, 0xD1, 0x01, 0x06, 'T', 0x02, 'e', 'n', 'H', 'i', '!', 0xFE};
    card_t c = memory_of(NT_213);
    char out[40];

    card_put(&c, 16, url, sizeof url);
    CHECK(nt_ndef(&c, out, sizeof out) && !strcmp(out, "Link: https://a.b/cdef"), "url: %s", out);
    card_put(&c, 16, text, sizeof text);
    CHECK(nt_ndef(&c, out, sizeof out) && !strcmp(out, "Text: Hi!"), "text: %s", out);
    CHECK(nt_ndef(&c, out, 8) && strlen(out) == 7, "cut: %s", out);
    memset(c.data + 16, 0, 144);
    CHECK(!nt_ndef(&c, out, sizeof out), "nothing");

    /* whatever is in the pages */
    uint32_t seed = 1;
    for (uint32_t i = 0; i < 20000; i++) {
        for (uint32_t k = 16; k < 60; k++) {
            seed = seed * 1103515245u + 12345u;
            c.data[k] = (uint8_t)(seed >> 16);
        }
        c.data[16] = 3;
        nt_ndef(&c, out, sizeof out);
    }
}

/* ---- files ---- */

static char file[20000];

static uint32_t save(const card_t *c)
{
    uint32_t n = 0, len;
    char line[CARDFILE_LINE];

    for (uint32_t i = 0; (len = cardfile_line(c, i, line)) != 0; i++) {
        CHECK(len == strlen(line) && len < CARDFILE_LINE && line[len - 1] == '\n', "line %u: %s", (unsigned)i, line);
        memcpy(file + n, line, len);
        n += len;
    }
    file[n] = 0;
    return n;
}

static card_t loaded;

static const char *load(const char *s, size_t n)
{
    cardfile_t p;

    cardfile_begin(&p, &loaded, FILE_NFC);
    cardfile_feed(&p, (const uint8_t *)s, (uint32_t)n);
    const char *why = cardfile_end(&p);
    if (why) {
        static const card_t none;
        CHECK(!memcmp(&loaded, &none, sizeof none), "a refused file leaves something: %s", why);
    }
    return why;
}

static bool equal(const card_t *a, const card_t *b)
{
    return a->kind == b->kind && a->nt.type == b->nt.type && a->nt.pages == b->nt.pages && a->nt.has == b->nt.has &&
           !memcmp(a->nt.version, b->nt.version, 8) && !memcmp(a->nt.signature, b->nt.signature, 32) &&
           !memcmp(a->nt.counter, b->nt.counter, sizeof a->nt.counter) && a->id.uid_len == b->id.uid_len &&
           !memcmp(a->id.uid, b->id.uid, a->id.uid_len) && !memcmp(a->id.atqa, b->id.atqa, 2) &&
           a->id.sak == b->id.sak && !memcmp(a->known, b->known, sizeof a->known) &&
           !memcmp(a->data, b->data, sizeof a->data);
}

static void test_files(void)
{
    for (uint32_t i = 0; i < sizeof all_types; i++) {
        nt_type_t type = (nt_type_t)all_types[i];
        card_t c = memory_of(type);
        uint32_t n = save(&c);
        const char *why = load(file, n);

        CHECK(!strcmp(TX(cardfile_ext(&c)), ".nfc"), "extension");
        CHECK(!why && equal(&c, &loaded), "%s: %s, type %u/%u", nt_types[type].name, why ? why : "differs",
              loaded.nt.type, c.nt.type);
        CHECK(cardfile_peek((const uint8_t *)file, n < 512 ? n : 512, FILE_NFC) == CARDFILE_NTAG, "peek");
    }

    /* unknown pages in the middle, every other one */
    card_t c = memory_of(NT_216);
    for (uint32_t p = 4; p < 220; p += 2) {
        for (uint32_t k = 4 * p; k < 4 * p + 4; k++) {
            c.known[k / 8] &= (uint8_t)~(1u << (k % 8));
            c.data[k] = 0;
        }
    }
    uint32_t n = save(&c);
    CHECK(!load(file, n) && equal(&c, &loaded), "holes");

    /* as a Flipper writes it: no comments, zeros where it could not read */
    static const char flipper[] = "Filetype: Flipper NFC device\nVersion: 4\nDevice type: NTAG/Ultralight\n"
                                  "UID: 04 11 22 33 44 55 66\nATQA: 00 44\nSAK: 00\nData format version: 2\n"
                                  "NTAG/Ultralight type: Mifare Ultralight 11\nPages total: 20\nPages read: 17\n";
    size_t len = (size_t)snprintf(file, sizeof file, "%s", flipper);
    len += (size_t)snprintf(file + len, sizeof file - len, "Page 0: 04 11 22 BF\nPage 1: 33 44 55 66\n");
    for (uint32_t p = 2; p < 20; p++)
        len += (size_t)snprintf(file + len, sizeof file - len, "Page %u: %02X 00 00 00\n", (unsigned)p, p < 17 ? p : 0);
    CHECK(!load(file, len) && loaded.nt.type == NT_UL11 && nt_pages_read(&loaded) == 17, "flipper: %u",
          (unsigned)nt_pages_read(&loaded));

    /* cut anywhere and damaged anywhere: the whole card or none */
    c = memory_of(NT_213);
    n = save(&c);
    uint32_t whole = 0;
    for (uint32_t cut = 0; cut < n; cut++)
        whole += !load(file, cut);
    CHECK(whole < 80, "%u cuts load", (unsigned)whole);
    static char hurt[20000];
    uint32_t seed = 7;
    for (uint32_t i = 0; i < 30000; i++) {
        static const char bytes[] = "0123456789AF:? -\n#zG\xff";
        memcpy(hurt, file, n);
        for (uint32_t k = 0; k <= i % 3; k++) {
            seed = seed * 1103515245u + 12345u;
            hurt[(seed >> 8) % n] = bytes[(seed >> 3) % (sizeof bytes - 1)];
        }
        if (!load(hurt, n)) {
            CHECK(loaded.kind == CARD_ULTRALIGHT && loaded.nt.type < NT_TYPES && loaded.nt.pages <= 255, "damaged");
            char text[300];
            nt_text(&loaded, false, text, sizeof text);
        }
    }

    static const char *const bad[] = {
        "Page 45: 00 00 00 00\n", "Page 4: 00 00 00 00\n", "Page 999999999999: 00 00 00 00\n", "Pages total: 45\n",
        "NTAG/Ultralight type: NTAG999\n", "# OpenKey unknown: 9-3\n", "# OpenKey unknown: 256\n",
        "# OpenKey unknown: 3 -\n", "# OpenKey type: nothing\n", "Counter 0: 99999999999\n", "Block 0: 00\n",
        "Signature: 00\n",
    };
    for (uint32_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        len = (size_t)snprintf(hurt, sizeof hurt, "%.*s%s", (int)n, file, bad[i]);
        CHECK(load(hurt, len) != NULL, "accepted: %s", bad[i]);
    }
}

/* ---- edit ---- */

static void test_edit(void)
{
    static const uint8_t d[4] = {1, 2, 3, 4};
    card_t c = memory_of(NT_213), was = c;

    for (uint32_t p = 0; p < 46; p++) {
        const char *why = nt_edit_page(&c, p, d);
        CHECK(!why == (p >= 4 && p <= 39), "page %u: %s", (unsigned)p, why ? why : "edited");
        if (why)
            CHECK(!memcmp(c.data + 4 * (p % 45), was.data + 4 * (p % 45), 4), "page %u changed", (unsigned)p);
    }
    c = memory_of(NT_UL);
    CHECK(!nt_edit_page(&c, 15, d) && nt_edit_page(&c, 3, d), "Ultralight");
}

/* ms of the first line of the trace with what, -1: none */
static long traced_at(const char *what)
{
    const char *p = strstr(fake_trace, what);
    if (!p)
        return -1;
    while (p > fake_trace && p[-1] != '\n')
        p--;
    return strtol(p, NULL, 10);
}

/* the field cycle: FM_OFF_MS off, as the Mifare write and key finding */
static void test_field(void)
{
    nt_field_t f = {0};
    int r = 0;

    fresh();
    fake_ntag(NT_213, 0);
    fm_power(0, true);
    fake_trace[0] = 0;
    fake_tracing = true;
    for (uint32_t i = 0; i < 1000 && !r; i++)
        r = nt_field_step(&f, ++fake_now, 0, NULL);
    fake_tracing = false;
    long off = traced_at("chip power-down"), on = traced_at("chip on");
    CHECK(r == 1 && off >= 0 && on - off == FM_OFF_MS, "off %ld ms\n%s", on - off, fake_trace);
    fm_power(0, false);

    /* no chip: NPD low again */
    fresh();
    fake_chip_missing[0] = true;
    memset(&f, 0, sizeof f);
    r = 0;
    for (uint32_t i = 0; i < 1000 && !r; i++)
        r = nt_field_step(&f, ++fake_now, 0, NULL);
    CHECK(r == -1 && fake_all_off(), "no chip: %d, left on", r);
    fake_chip_missing[0] = false;
}

int ntag_suite(void)
{
    test_field();
    test_types();
    test_counter();
    test_password();
    test_bad_cards();
    test_ndef();
    test_files();
    test_edit();
    test_write();
    test_refusals();
    test_magic();
    test_unknown();
    test_swapped();
    test_once();
    test_uid_faults();
    test_write_faults();
    test_lock();
    test_commands();
    printf("  ntag: %ld checks, %ld failures\n", checks, failures);
    return failures != 0;
}
