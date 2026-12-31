/* SPDX-License-Identifier: MIT */
/* The kinds of blanks (spec/mifare_blanks.md, ql88_huid.md), part of write/write_test.c. */

/* block 255 of an M+; byte 1 worked out apart from blank.c */
static const uint8_t block255_4[16] = {0x00, 0x5C, 0x00, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0x20, 0x60, 0xA5, 0x69};
static const uint8_t block255_7[16] = {0x11, 0x88, 0x22, 0x33, 0, 0, 0, 0, 0, 0, 0, 0, 0x20, 0x40, 0xA5, 0x69};

static const uint8_t fuid_uid[4] = {0xAA, 0x55, 0xC3, 0x96};
static const uint8_t locked_access[4] = {0xEF, 0x0F, 0x01, 0x69}; /* ql88_huid.md 4.1 */
static const uint8_t factory_key[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static void set_uid(const uint8_t uid[4])
{
    memcpy(fake_card.uid, uid, 4);
    memcpy(fake_card.data, uid, 4);
    fake_card.data[4] = (uint8_t)(uid[0] ^ uid[1] ^ uid[2] ^ uid[3]);
}

static void public_17(void)
{
    static const uint8_t a17[6] = {0x26, 0x12, 0xC6, 0xDE, 0x84, 0xCA}, b17[6] = {0x70, 0x7B, 0x11, 0xFC, 0x14, 0x81},
                         acc[3] = {0x70, 0xF0, 0xF8};

    fake_sector(17, a17, acc, b17);
}

typedef enum { B_PLAIN, B_GEN1A, B_GEN1B, B_QL88, B_HUID, B_MPLUS, B_FUID, B_QL88_USED, B_HUID_USED, B_COUNT } made_t;

/* an unused blank of a kind, or a used up one, with sectors at least */
static void make_blank(made_t kind, uint32_t sectors)
{
    uint8_t key[6];
    bool ql = kind == B_QL88 || kind == B_QL88_USED, huid = kind == B_HUID || kind == B_HUID_USED;

    blank(ql ? 18 : sectors, 0, kind == B_PLAIN ? FAKE_NEVER : kind == B_MPLUS ? FAKE_ALWAYS : FAKE_ONCE);
    fake_card.gen1a = kind == B_GEN1A;
    fake_card.gen1b = kind == B_GEN1B;
    if (kind == B_MPLUS) {
        fake_card.mplus = true;
        memcpy(fake_card.block255, block255_4, 16);
    }
    if (kind == B_FUID)
        set_uid(fuid_uid);
    if (ql)
        public_17();
    if (kind == B_QL88_USED || huid) {
        mfc_uid_key(fake_card.uid, mfc_keys[ql ? MFC_QL88_LINE : MFC_HUID_LINE].key, key);
        for (uint32_t s = 0; s < (ql ? 17u : sectors); s++)
            fake_sector(s, key, NULL, factory_key);
    }
    if (kind == B_QL88_USED || kind == B_HUID_USED) {
        memcpy(fake_trailer(0) + 6, locked_access, 4);
    }
}

/* what the page says of each, and what comes of it */
static void test_kinds(void)
{
    static const struct {
        made_t kind;
        const char *name, *later, *question;
        bool used; /* block 0 must never go out */
    } v[] = {
        {B_PLAIN, "Kind of blank not known", "May take a new UID only once.", "Some blanks take this\nonly once.", false},
        {B_GEN1A, "Gen1a blank", "The UID can be changed again.", NULL, false},
        {B_GEN1B, "Gen1b blank", "The UID can be changed again.", NULL, false},
        {B_QL88, "QL88 blank", "The UID can be set once only.", "only once.", false},
        {B_HUID, "HUID blank", "The UID can be set once only.", "only once.", false},
        {B_MPLUS, "M+ blank", "The UID can be changed again.", "It can be changed\nagain.", false},
        {B_FUID, "FUID blank, not written yet", "The UID can be set once only.", "only once.", false},
        {B_QL88_USED, "QL88 blank", "The blank's access bits keep its UID.", NULL, true},
        {B_HUID_USED, "HUID blank", "The blank's access bits keep its UID.", NULL, true},
    };

    for (uint32_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        for (uint32_t type = 2; type <= 3; type++) { /* 18 sectors, 1K */
            uint32_t sectors = mfc_types[type].sectors;
            uint8_t last[64], question[140];
            const char *name = v[i].name;
            bool wake = v[i].kind == B_GEN1A || v[i].kind == B_GEN1B;

            fresh();
            memory_card(type);
            make_blank(v[i].kind, sectors);
            if (fake_card.sectors < sectors)
                continue;
            load();
            memcpy(last, fake_card.data + 16 * 68, 64);
            look();
            CHECK(write_state() == WRITE_READY && write_allowed() && !fake_writes, "%s: look\n%s", name, lines());
            CHECK(strstr(lines(), name) && strstr(lines(), v[i].later), "%s: said\n%s", name, lines());
            CHECK(!v[i].used == !strstr(lines(), "Data only, the UID stays"), "%s: data only\n%s", name, lines());
            if (v[i].kind == B_HUID) {
                uint8_t key[6];
                char want[40] = "Key from UID: ";
                mfc_uid_key(fake_card.uid, mfc_keys[MFC_HUID_LINE].key, key);
                card_hex(want + strlen(want), key, 6, 0);
                CHECK(strstr(lines(), want), "%s: %s\n%s", name, want, lines());
            }
            if (v[i].kind == B_QL88 && type == 2)
                CHECK(strstr(lines(), "Sector 17 is not written."), "%s\n%s", name, lines());
            CHECK(!write_go(fake_now, NULL), "%s: go", name);
            settle();
            CHECK((write_state() == WRITE_ASKING) == (!wake && !v[i].used), "%s: asks\n%s", name, lines());
            if (write_state() == WRITE_ASKING) {
                write_question((char *)question, sizeof question);
                CHECK(v[i].question && strstr((char *)question, v[i].question), "%s: %s", name, question);
                CHECK(!fake_block0_writes, "%s: before the answer", name);
                CHECK(!write_answer(fake_now, "11223344"), "%s: answer", name);
                settle();
            }
            write_result_t want = v[i].used || v[i].kind == B_PLAIN ? WRITE_DATA_ONLY : WRITE_COMPLETE;
            expect(want, name);
            CHECK(copied(16, want == WRITE_COMPLETE ? 0 : 4), "%s: data\n%s", name, lines());
            CHECK(fake_block0_writes == (v[i].used ? 0u : 1u), "%s: %u writes of block 0", name,
                  (unsigned)fake_block0_writes);
            if (v[i].kind == B_QL88 || v[i].kind == B_QL88_USED) {
                CHECK(!memcmp(last, fake_card.data + 16 * 68, 64), "%s: sector 17 changed", name);
                if (type == 2)
                    CHECK(!memcmp(fake_card.data + 16 * 64, memory.data + 16 * 64, 48), "%s: sector 16", name);
            }
            CHECK(!v[i].used == !strstr(lines(), "Sector 0 keeps its access bits."), "%s: result\n%s", name, lines());
            if (v[i].used) { /* keys of the card, access bits of the blank */
                const uint8_t *t = fake_trailer(0);
                CHECK(!memcmp(t, key_a, 6) && !memcmp(t + 6, locked_access, 4) && !memcmp(t + 10, key_b, 6) &&
                          !memcmp(fake_card.data + 16, memory.data + 16, 32),
                      "%s: sector 0\n%s", name, lines());
                /* and again: still never block 0 */
                look();
                CHECK(write_allowed(), "%s: again\n%s", name, lines());
                go(true);
                expect(WRITE_DATA_ONLY, name);
                CHECK(!fake_block0_writes, "%s: block 0 again", name);
            } else if (want == WRITE_COMPLETE && !wake) { /* written once: the same card asks for no second write */
                look();
                go(true);
                expect(WRITE_COMPLETE, name);
                CHECK(fake_block0_writes == 1, "%s: block 0 sent twice", name);
            }
        }
    }

    /* a used FUID cannot be told from any card: asked, refused, and the data stays */
    fresh();
    memory_card(3);
    blank(16, 0, FAKE_NEVER);
    load();
    look();
    go(false);
    expect(WRITE_DATA_ONLY, "kept");
    CHECK(!fake_block0_writes && strstr(lines(), "The UID stays"), "kept\n%s", lines());

    /* marks of an M+ that do not fit */
    for (uint32_t at = 0; at < 16; at += 1) {
        fresh();
        memory_card(3);
        make_blank(B_MPLUS, 16);
        fake_card.block255[at] ^= at == 0 || at == 2 || at == 3 ? 1 : 4;
        load();
        look();
        CHECK(strstr(lines(), "Kind of blank not known"), "block 255 byte %u\n%s", (unsigned)at, lines());
        check_quiet("not an M+");
    }

    /* the card's own access bits block the UID of a blank that could change it */
    static const uint8_t ro0[3] = {0xE7, 0x8F, 0x01}; /* block 0 read only, trailer keys by B */
    uint8_t c[4];
    CHECK(mfc_access(ro0, c) && c[0] == 2, "condition %u", c[0]);
    fresh();
    memory_card(3);
    trailer(0, key_a, ro0, key_b);
    make_blank(B_MPLUS, 16);
    load();
    look();
    CHECK(strstr(lines(), "The card's access bits will block the UID."), "%s", lines());
}

/* another blank of the same kind and UID comes back, at every step */
static void test_twin(void)
{
    uint32_t swapped = 0;

    for (uint32_t late = 0; late < 2; late++) {
        for (uint32_t at = 0;; at++) {
            fresh();
            memory_card(4);
            make_blank(B_FUID, 5);
            static fake_card_t unused;
            unused = fake_card;
            load();
            look();
            fake_remove_after = (int)at;
            fake_remove_late = late;
            fake_return_ms = 2000;
            fake_twin = &unused;
            go(true);
            CHECK(write_state() == WRITE_DONE, "twin %u: state %d", (unsigned)at, write_state());
            check_quiet("twin");
            if (!fake_swaps)
                break;
            swapped++;
            /* if the twin got the UID, it has the data */
            if (memcmp(fake_card.uid, fuid_uid, 4)) {
                for (uint32_t b = 1; b < 20; b++) {
                    CHECK(b % 4 == 3 || !memcmp(fake_card.data + 16 * b, memory.data + 16 * b, 16),
                          "twin %u %u: UID without block %u\n%s", (unsigned)late, (unsigned)at, (unsigned)b, lines());
                }
            }
        }
    }
    CHECK(swapped > 100, "%u swaps", (unsigned)swapped);

    /* exchanged while the question is open */
    for (uint32_t other = 0; other < 2; other++) {
        fresh();
        memory_card(3);
        make_blank(B_FUID, 16);
        load();
        look();
        CHECK(!write_go(fake_now, NULL), "go");
        settle();
        CHECK(write_state() == WRITE_ASKING, "asks\n%s", lines());
        make_blank(B_FUID, 16);
        if (other)
            fake_card.uid[0] ^= 1;
        uint32_t writes = fake_writes;
        CHECK(!write_answer(fake_now, "11223344"), "answer");
        settle();
        expect(WRITE_UNFINISHED, "exchanged");
        CHECK(!fake_block0_writes && fake_writes == writes, "exchanged: written\n%s", lines());
    }

    /* the field stays gone during the check: a limit */
    fresh();
    memory_card(3);
    make_blank(B_FUID, 16);
    load();
    look();
    CHECK(!write_go(fake_now, NULL), "go");
    settle();
    CHECK(!write_answer(fake_now, "11223344"), "answer");
    for (uint32_t i = 0; i < 20; i++)
        step();
    write_stop();
    settle();
    expect(WRITE_UNFINISHED, "stopped in the check");
    CHECK(!fake_block0_writes, "stopped in the check");
}

/* ---- 7-byte UIDs ---- */

static const uint8_t uid7[7] = {0x04, 0x51, 0x62, 0x73, 0x84, 0x95, 0xA6};

/* read off a card, saved as a file, loaded again: the card in memory */
static void seven_from_a_card(void)
{
    static char text[CARDFILE_MAX];
    static card_t back;
    static cardfile_t parser;
    size_t o = 0;
    uint32_t n;

    fresh();
    fake_classic(16, 0, 7);
    memcpy(fake_card.uid, uid7, 7);
    memcpy(fake_card.data, uid7, 7);
    fake_card.data[7] = 0x08;
    fake_card.data[8] = 0x44;
    reading_read(fake_now, WHERE_ALL);
    for (uint32_t i = 0; i < 200000 && reading_active(); i++)
        reading_step(++fake_now);
    const card_t *c = memcard();
    CHECK(c->kind == CARD_CLASSIC && c->id.uid_len == 7 && !memcmp(c->id.uid, uid7, 7) &&
              mfc_sectors_read(c) == 16 && !memcmp(c->data, fake_card.data, 16),
          "7 byte read: kind %d", c->kind);
    CHECK(cardfile_ext(c) && !strcmp(cardfile_ext(c), ".nfc"), "7 byte: no file");
    char line[CARDFILE_LINE];
    for (uint32_t i = 0; (n = cardfile_line(c, i, line)) != 0 && o + n < sizeof text; i++, o += n)
        memcpy(text + o, line, n);
    cardfile_begin(&parser, &back, FILE_NFC);
    CHECK(cardfile_feed(&parser, (const uint8_t *)text, (uint32_t)o), "7 byte: feed");
    const char *why = cardfile_end(&parser);
    CHECK(!why && back.id.uid_len == 7 && !memcmp(back.id.uid, uid7, 7) && !memcmp(back.data, c->data, 1024) &&
              strstr(text, "UID: 04 51 62 73 84 95 A6"),
          "7 byte: saved and loaded: %s", why ? why : "differs");
    memory = back;
}

static void test_seven(void)
{
    static const struct {
        made_t kind;
        uint32_t uid_len;
        bool mplus7;
        const char *line;
    } v[] = {
        {B_PLAIN, 4, false, "This blank cannot take a 7-byte UID."},
        {B_GEN1A, 4, false, "This blank cannot take a 7-byte UID."},
        {B_PLAIN, 7, false, "No known way to set a 7-byte UID here."},
        {B_GEN1A, 7, false, "No known way to set a 7-byte UID here."},
        {B_PLAIN, 7, true, "The UID can be changed again."},
    };

    seven_from_a_card();
    card_t seven = memory;
    for (uint32_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        fresh();
        memory = seven;
        if (v[i].uid_len == 7) {
            fake_classic(16, 0, 7); /* another 7-byte UID */
            fake_may_write = true;
            fake_card.block0 = FAKE_ALWAYS;
            fake_card.gen1a = v[i].kind == B_GEN1A;
            if (v[i].mplus7) {
                fake_card.mplus = true;
                memcpy(fake_card.block255, block255_7, 16);
            }
        } else {
            make_blank(v[i].kind, 16);
        }
        load();
        look();
        CHECK(write_state() == WRITE_READY && write_allowed() && strstr(lines(), v[i].line), "7 byte %u\n%s",
              (unsigned)i, lines());
        CHECK(!v[i].mplus7 == !strstr(lines(), "M+ blank for 7-byte UIDs"), "7 byte %u: kind\n%s", (unsigned)i, lines());
        go(true);
        expect(v[i].mplus7 ? WRITE_COMPLETE : WRITE_DATA_ONLY, "7 byte");
        CHECK(fake_block0_writes == (v[i].mplus7 ? 1u : 0u), "7 byte %u: block 0", (unsigned)i);
        CHECK(!v[i].mplus7 || !memcmp(fake_card.uid, uid7, 7), "7 byte %u: UID", (unsigned)i);
    }

    /* block 0 that does not fit the card's UID */
    fresh();
    memory = seven;
    memory.data[2] ^= 1;
    fake_classic(16, 0, 7);
    load();
    refused("block 0 of another UID", "!UID and block 0 do not fit.");
}
