/* SPDX-License-Identifier: MIT */
/* The card file formats. */
#include "cards_test.h"
#include "fake_text.h"
#include "lf_id.h"
#include "ntag.h"

/* ---- the format ---- */

void test_round_trip(void)
{
    static card_t c;
    static const uint32_t uid_lens[] = {4, 7, 10};

    for (int round = 0; round < 40; round++) {
        for (uint32_t type = 0; type < MFC_TYPES; type++) {
            make_classic(&c, type, uid_lens[round % 2]);
            uint32_t n = write_text(&c);
            CHECK(n < CARDFILE_MAX, "%s: %u bytes", mfc_types[type].name, n);
            const char *why = parse(text, n, false, round % 3 ? 512 : 1 + rnd() % 40);
            CHECK(!why && equal(&c, &parsed), "round trip %s: %s", mfc_types[type].name, why ? why : "differs");
        }
        make_other(&c, uid_lens[round % 3]);
        uint32_t n = write_text(&c);
        CHECK(!parse(text, n, false, 7) && equal(&c, &parsed), "round trip 3A");
        make_em(&c, round % 3 == 0 ? 64 : round % 3 == 1 ? 32 : 16);
        n = write_text(&c);
        CHECK(!parse(text, n, true, 7) && equal(&c, &parsed), "round trip EM4100");
    }
}

static const char example_nfc[] = "Filetype: Flipper NFC device\n"
                                  "Version: 4\n"
                                  "Device type: Mifare Classic\n"
                                  "UID: BA E2 7C 9D\n"
                                  "ATQA: 00 02\n"
                                  "SAK: 18\n"
                                  "Mifare Classic type: 4K\n"
                                  "Data format version: 2\n"
                                  "Block 0: BA E2 7C 9D B9 18 02 00 46 44 53 37 30 56 30 31\n"
                                  "Block 1: ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ??\n";
const char example_rfid[] = "Filetype: Flipper RFID key\n"
                                   "Version: 1\n"
                                   "Key type: EM4100\n"
                                   "Data: 01 23 45 67 89\n";

void test_examples(void)
{
    static card_t c;
    static const uint8_t block0[16] = {0xBA, 0xE2, 0x7C, 0x9D, 0xB9, 0x18, 0x02, 0x00,
                                       0x46, 0x44, 0x53, 0x37, 0x30, 0x56, 0x30, 0x31};

    memset(&c, 0, sizeof c);
    c.kind = CARD_CLASSIC;
    c.type = 0;
    c.id = (iso_id_t){{0xBA, 0xE2, 0x7C, 0x9D}, 4, {0x02, 0x00}, 0x18};
    card_put(&c, 0, block0, 16);
    write_text(&c);
    CHECK(!strncmp(text, example_nfc, strlen(example_nfc)), "the NFC example: %.400s", text);
    CHECK(strstr(text, "\nBlock 255: ?? ??"), "every block");

    make_em(&c, 64);
    memcpy(c.em_id, "\x01\x23\x45\x67\x89", 5);
    write_text(&c);
    CHECK(!strcmp(text, example_rfid), "the RFID example: %s", text);
    CHECK(!parse(example_rfid, strlen(example_rfid), true, 512) && equal(&c, &parsed), "and back");
    c.periods = 32;
    write_text(&c);
    CHECK(strstr(text, "89\n# OpenKey periods: 32\n"), "periods: %s", text);
    CHECK(!strstr(text, "carrier"), "no carrier line: %s", text);

    /* the carrier: only above 125 kHz */
    c.periods = 64;
    c.khz = 125;
    write_text(&c);
    CHECK(!strcmp(text, example_rfid), "125 kHz is not written: %s", text);
    static const uint16_t high[5] = {175, 250, 300, 375, 500};
    for (uint32_t i = 0; i < 5; i++) {
        char line[40];
        c.khz = high[i];
        write_text(&c);
        snprintf(line, sizeof line, "89\n# OpenKey carrier: %u\n", high[i]);
        CHECK(strstr(text, line), "carrier: %s", text);
        static char copy[600];
        strcpy(copy, text);
        CHECK(!parse(copy, strlen(copy), true, 7) && parsed.khz == high[i] && equal(&c, &parsed), "%u and back", high[i]);
    }
    static const char *const bad[] = {"# OpenKey carrier: 0\n", "# OpenKey carrier: 134\n",
                                      "# OpenKey carrier: 250\n# OpenKey carrier: 250\n"};
    for (uint32_t i = 0; i < 3; i++) {
        static char copy[600];
        snprintf(copy, sizeof copy, "%s%s", example_rfid, bad[i]);
        CHECK(parse(copy, strlen(copy), true, 512) != NULL, "refused: %s", bad[i]);
    }
}

/* HID and FDX-B .rfid */
#define KEY(type, data) "Filetype: Flipper RFID key\nVersion: 1\nKey type: " type "\nData: " data "\n"

void test_lf_files(void)
{
    static card_t c;
    static char copy[600];

    /* the spec's values */
    memset(&c, 0, sizeof c);
    c.kind = CARD_HID;
    c.hid = 0x02006EC0C86ull;
    write_text(&c);
    CHECK(!strcmp(text, KEY("H10301", "76 06 43")), "H10301: %s", text);
    c.hid = 0x12345678ABCull;
    write_text(&c);
    CHECK(!strcmp(text, KEY("HIDProx", "12 34 56 78 AB C0")), "HIDProx: %s", text);
    memset(&c, 0, sizeof c);
    c.kind = CARD_FDXB;
    card_fdxb_take(&c, 0x8000F9DCBE991A14ull, 0);
    write_text(&c);
    CHECK(!strcmp(text, KEY("FDX-B", "28 58 99 7D 3B 9F 00 01 00 00 00")), "FDX-B: %s", text);

    for (uint32_t k = 0; k < 1000; k++) {
        memset(&c, 0, sizeof c);
        if (k % 3 == 2) {
            c.kind = CARD_FDXB;
            card_fdxb_take(&c, (uint64_t)rnd() << 40 ^ (uint64_t)rnd() << 20 ^ rnd(), rnd() & 0xFFFFFFu);
        } else {
            c.kind = CARD_HID;
            c.hid = k % 3 ? ((uint64_t)rnd() << 24 ^ rnd()) & HID_MOST : hid_26(rnd() % 256, rnd() % 65536);
        }
        uint32_t n = write_text(&c);
        strcpy(copy, text);
        const char *why = parse(copy, n, true, 1 + rnd() % 80);
        CHECK(!why && parsed.kind == c.kind &&
                  (c.kind == CARD_HID ? parsed.hid == c.hid
                                      : card_fdxb_data(&parsed) == card_fdxb_data(&c) && parsed.fdx_app == c.fdx_app),
              "%u: round trip: %s", k, why ? why : "differs");
        if (k < 30) { /* cut anywhere, and damaged */
            for (uint32_t cut = 0; cut + 1 < n; cut++)
                CHECK(parse(copy, cut, true, 512), "%u: cut at %u of %u accepted", k, cut, n);
            for (uint32_t i = 0; i < 100; i++) {
                strcpy(copy, text);
                copy[rnd() % n] = (char)rnd();
                parse(copy, n, true, 1 + rnd() % 80);
            }
        }
    }

    static const char *const bad[] = {
        KEY("H10301", "76 06"),
        KEY("H10301", "76 06 43 00"),
        KEY("HIDProx", "12 34 56 78 AB"),
        KEY("HIDProx", "12 34 56 78 AB C0 00"),
        KEY("HIDProx", "12 34 56 78 AB C1"), /* 48 bits */
        KEY("FDX-B", "28 58 99 7D 3B 9F 00 01 00 00"),
        KEY("FDX-B", "28 58 99 7D 3B 9F 00 01 00 00 00 00"),
        KEY("EM4100", "01 23 45"),
        KEY("H10301", "76 06 4G"),
        KEY("HID", "76 06 43"),
        KEY("H10301", "76 06 43") "Data: 76 06 43\n",
        KEY("H10301", "76 06 43") "Key type: H10301\n",
    };
    for (uint32_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
        CHECK(parse(bad[i], strlen(bad[i]), true, 512), "accepted: %s", bad[i]);
}

/* a small card, edited */
#define HEAD(version, atqa) \
    "Filetype: Flipper NFC device\nVersion: " version "\nDevice type: ISO14443-3A\nUID: 04 A1 B2 C3\n" \
    "ATQA: " atqa "\nSAK: 20\n"

void test_variants(void)
{
    static card_t c, want;

    make_classic(&c, 3, 4);
    uint32_t n = write_text(&c);
    want = c;
    static char other[1 << 17];
    uint32_t o = 0;
    memcpy(other, "\xEF\xBB\xBF# first\r\n\r\n", 14), o = 14;
    for (uint32_t i = 0; i < n; i++) {
        if (text[i] == '\n') {
            o += (uint32_t)sprintf(other + o, "\r\n%s", i % 3 ? "" : "# a comment\r\n\r\n");
        } else {
            other[o++] = text[i];
        }
    }
    /* lower case in every block line */
    for (char *p = other; (p = strstr(p, "Block ")) != NULL;) {
        for (p = strchr(p, ':'); *p != '\r'; p++)
            *p = *p >= 'A' && *p <= 'F' ? (char)(*p + 32) : *p;
    }
    o -= 2; /* no line end at the end */
    while (o && (other[o - 1] == '\r' || other[o - 1] == '\n'))
        o--;
    CHECK(!parse(other, o, false, 512) && equal(&want, &parsed), "CRLF, comments, lower case, no last line end");

    CHECK(!parses(HEAD("2", "44 00")) && parsed.id.atqa[0] == 0x44 && parsed.id.atqa[1] == 0, "version 2 low first");
    CHECK(!parses(HEAD("3", "00 44")) && parsed.id.atqa[0] == 0x44, "version 3 high first");
    CHECK(!parses(HEAD("4", "00 44")) && parsed.id.atqa[0] == 0x44, "version 4");
    static char longer[2000];
    memset(longer, 'x', sizeof longer);
    longer[0] = '#';
    strcpy(longer + 900, "\n" HEAD("4", "00 44") "# ");
    CHECK(!parses(longer), "long comment: %s", parses(longer));

    static const struct {
        const char *file, *what;
    } bad[] = {
        {"", "empty"},
        {"\n\n# nothing\n", "comments only"},
        {HEAD("5", "00 44"), "version 5"},
        {HEAD("1", "00 44"), "version 1"},
        {HEAD("4", "00 4"), "short ATQA"},
        {HEAD("4", "00 444"), "long ATQA"},
        {HEAD("4", "00  44"), "two spaces"},
        {HEAD("4", "0G 44"), "wrong hex"},
        {HEAD("4", "00 44") "UID: 04 A1 B2 C3\n", "UID twice"},
        {HEAD("4", "00 44") "Block 0: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00\n", "block on a 3A card"},
        {HEAD("4", "00 44") "Something: 1\n", "unknown line"},
        {"Filetype: Flipper NFC device\nVersion: 4\nDevice type: NTAG/Ultralight\n", "another type"},
        {"Filetype: Flipper NFC device\nVersion: 4\nDevice type: ISO14443-3A\nUID: 04 A1 B2\nATQA: 00 44\nSAK: 20\n",
         "3 byte UID"},
        {"Filetype: Flipper RFID key\nVersion: 1\n", "the other file type"},
        {"UID: 04 A1 B2 C3\n", "no header"},
    };
    for (uint32_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
        CHECK(parses(bad[i].file), "%s accepted", bad[i].what);
    CHECK(!parse(KEY("H10301", "01 02 03"), strlen(KEY("H10301", "01 02 03")), true, 9) && parsed.kind == CARD_HID, "H10301");

    /* classic: blocks */
    make_classic(&c, 4, 4);
    n = write_text(&c);
    char *at = strstr(text, "Block 19:");
    CHECK(at != NULL, "mini has 20 blocks");
    strcpy(other, text);
    sprintf(other + n, "Block 20: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00\n");
    CHECK(parses(other), "one block too many");
    sprintf(other + n, "Block 3: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00\n");
    CHECK(parses(other), "a block twice");
    sprintf(other + (at - text), "Block 99999999999: 00\n");
    CHECK(parses(other), "a huge block number");
    sprintf(other + (at - text), "Block 19: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00\n");
    CHECK(parses(other), "17 bytes");
    sprintf(other + (at - text), "Block 19: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00%0200d\n", 0);
    CHECK(parses(other), "a long line");
    other[at - text] = 0;
    CHECK(parses(other), "a block missing");
    memcpy(other, text, n);
    other[n / 2] = 0;
    CHECK(parse(other, n, false, 100), "a zero byte");
}

static void make_nt(card_t *c, nt_type_t type, bool unknown)
{
    memset(c, 0, sizeof *c);
    c->kind = CARD_ULTRALIGHT;
    c->nt.type = (uint8_t)type;
    c->nt.pages = nt_types[type].pages ? nt_types[type].pages : 48;
    c->id.uid_len = 7;
    for (uint32_t i = 0; i < 7; i++)
        c->id.uid[i] = (uint8_t)rnd();
    c->id.atqa[0] = 0x44;
    for (uint32_t p = 0; p < c->nt.pages; p++) {
        uint8_t d[4] = {(uint8_t)rnd(), (uint8_t)rnd(), (uint8_t)rnd(), (uint8_t)rnd()};
        if (p == 0)
            memcpy(d, c->id.uid, 3);
        if (p == 1)
            memcpy(d, c->id.uid + 3, 4);
        if (!unknown || p < c->nt.pages - 5u)
            card_put(c, p * 4, d, 4);
    }
}

/* the cards whose files have, or have not, comments of ours */
#define CUT_KINDS 14u
static const char *cut_card(card_t *c, uint32_t k)
{
    static const char *const names[CUT_KINDS] = {"1K", "4K", "Mini", "2K", "1K 18", "chip", "3A", "EM4100 32",
                                                 "EM4100 both", "EM4100 64", "NTAG213", "NTAG213 unknown",
                                                 "block 0 differs", "FDX-B 1001"};
    static const uint32_t types[] = {3, 0, 4, 1, 2, 3};

    if (k < 6)
        make_classic(c, types[k], k == 2 ? 7 : 4);
    if (k == 5) {
        c->chip = CHIP_NONE + 1;
        c->maker[0] = 0x0C;
    } else if (k == 6) {
        make_other(c, 7);
    } else if (k >= 7 && k <= 9) {
        make_em(c, k == 9 ? 64 : 32);
        c->khz = k == 8 ? 250 : 125;
    } else if (k == 10 || k == 11) {
        make_nt(c, NT_213, k == 11);
    } else if (k == 12) {
        static const uint8_t other[5] = {1, 2, 3, 4, 5};
        make_classic(c, 3, 4);
        card_put(c, 0, other, 5);
    } else if (k == 13) {
        memset(c, 0, sizeof *c);
        c->kind = CARD_FDXB;
        c->fdx_country = 1001;
        c->fdx_number = 123456789012ull;
    }
    return names[k];
}

/* OpenKey's marks taken out: a file as it was written before them */
static uint32_t unmarked(char *s)
{
    static const char *const marks[] = {"# OpenKey needs its end line\n", "# OpenKey end\n"};

    for (uint32_t i = 0; i < 2; i++) {
        char *at = strstr(s, marks[i]);
        if (at)
            memmove(at, at + strlen(marks[i]), strlen(at + strlen(marks[i])) + 1);
    }
    return (uint32_t)strlen(s);
}

void test_cut_files(void)
{
    static card_t c, full;
    static char file[1 << 17];
    uint32_t cuts = 0, taken = 0;

    for (uint32_t k = 0; k < CUT_KINDS; k++) {
        const char *what = cut_card(&c, k);
        const char *ext = cardfile_ext(&c);
        cardfile_format_t format = ext[1] == 'r' ? FILE_RFID : FILE_NFC;
        uint32_t n = write_text(&c);
        memcpy(file, text, n + 1);
        const char *why = parse(file, n, format, 512);
        full = parsed;
        CHECK(!why, "%s: %s", what, why);
        if (c.kind == CARD_ULTRALIGHT)
            CHECK(full.nt.type == c.nt.type && full.nt.pages == c.nt.pages && !memcmp(full.data, c.data, sizeof c.data) &&
                      !memcmp(full.known, c.known, sizeof c.known), "%s: not the card", what);
        else if (c.kind == CARD_FDXB)
            CHECK(full.fdx_country == c.fdx_country && full.fdx_number == c.fdx_number, "%s: not the card", what);
        else
            CHECK(equal(&c, &full) && (c.kind != CARD_EM4100 || full.khz == c.khz) && full.chip == c.chip &&
                      !memcmp(full.maker, c.maker, sizeof c.maker), "%s: not the card", what);
        CHECK(cardfile_peek((const uint8_t *)file, n < 512 ? n : 512, format) != CARDFILE_UNKNOWN, "%s: peek", what);
        /* every cut: refused, or the very same card */
        for (uint32_t cut = 0; cut < n; cut++, cuts++) {
            if (parse(file, cut, format, 512))
                continue;
            taken++;
            CHECK(!memcmp(&full, &parsed, sizeof full), "%s: cut at %u of %u gives another card", what,
                  (unsigned)cut, (unsigned)n);
        }
        /* an older file loads as it did; cut in a line of ours it does not */
        uint32_t m = unmarked(file);
        CHECK(!parse(file, m, format, 512) && !memcmp(&full, &parsed, sizeof full), "%s: older file", what);
        for (char *line = strstr(file, "# OpenKey"); line; line = strstr(line + 1, "# OpenKey")) {
            uint32_t from = (uint32_t)(line - file), to = (uint32_t)(strchr(line, '\n') - file);
            for (uint32_t cut = from + 3; cut <= to; cut++)
                CHECK(parse(file, cut, format, 512), "%s: older file cut at %u accepted", what, (unsigned)cut);
        }
    }
    /* noise, and damaged good files */
    make_classic(&c, 3, 4);
    uint32_t n = write_text(&c);
    static char noise[1 << 17];
    for (int round = 0; round < 3000; round++) {
        memcpy(noise, text, n);
        for (uint32_t i = 0; i < 1 + rnd() % 8; i++)
            noise[rnd() % n] = (char)(rnd() % 2 ? rnd() : "\n:?# 0"[rnd() % 6]);
        parse(noise, n, false, 1 + rnd() % 600);
        uint32_t len = rnd() % 500;
        for (uint32_t i = 0; i < len; i++)
            noise[i] = (char)rnd();
        CHECK(parse(noise, len, round & 1, 64), "noise accepted");
    }
    printf("  %-44s %5u cuts, %u still whole\n", "cut card files", cuts, taken);
}

static void make_t55(card_t *c, uint32_t unknown)
{
    memset(c, 0, sizeof *c);
    c->kind = CARD_T5577;
    for (uint32_t i = 0; i < T55_WORDS; i++) {
        if (unknown >> i & 1)
            continue;
        c->t55[i] = rnd() << 16 ^ rnd();
        c->t55_known |= (uint16_t)(1u << i);
    }
}

static const char example_t55[] = "Filetype: OpenKey T5577\n"
                                  "Version: 1\n"
                                  "Production: E0 15 0A 20 C9 B3 32 70\n"
                                  "Block 0: 00 08 80 48\n"
                                  "Block 1: 0F 1E 2D 3C\n"
                                  "Block 2: ?? ?? ?? ??\n";

void test_t55_files(void)
{
    static card_t c;
    static char copy[2000];

    memset(&c, 0, sizeof c);
    c.kind = CARD_T5577;
    c.t55[0] = 0xE0150A20u, c.t55[1] = 0xC9B33270u, c.t55[2] = 0x00088048u, c.t55[3] = 0x0F1E2D3Cu;
    c.t55_known = 0x0F;
    write_text(&c);
    CHECK(!strncmp(text, example_t55, strlen(example_t55)), "the .t55 example: %s", text);
    CHECK(strstr(text, "Block 7: ?? ?? ?? ??\n"), "all blocks: %s", text);
    CHECK(!strcmp(TX(cardfile_ext(&c)), ".t55"), "extension");

    for (uint32_t k = 0; k < 500; k++) {
        make_t55(&c, k ? rnd() & 0x3FF : 0);
        uint32_t n = write_text(&c);
        strcpy(copy, text);
        const char *why = parse(copy, n, FILE_T55, 1 + rnd() % 80);
        uint32_t known = c.t55_known, block0 = c.t55[T55_PAGE0];
        CHECK(!why && parsed.kind == CARD_T5577 && !memcmp(parsed.t55, c.t55, sizeof c.t55) &&
                  (parsed.t55_known & 0x3FF) == known && parsed.periods == t55_periods(block0) &&
                  !(parsed.t55_known & T55_TERMINATOR) == !(block0 & 8) && parsed.khz == 125,
              "%u: round trip: %s", k, why ? why : "differs");
        if (k < 20) { /* cut anywhere, and damaged */
            for (uint32_t cut = 0; cut + 1 < n; cut++)
                CHECK(parse(copy, cut, FILE_T55, 512), "%u: cut at %u of %u accepted", k, cut, n);
            for (uint32_t i = 0; i < 300; i++) {
                strcpy(copy, text);
                copy[rnd() % n] = (char)rnd();
                parse(copy, n, FILE_T55, 1 + rnd() % 80);
            }
        }
    }

    /* one line changed or added */
    make_t55(&c, 0);
    write_text(&c);
    static const char *const bad[] = {
        "Block 0: 00 00 00 00\n", "Block 8: 00 00 00 00\n", "Block 7\n", "Block \n", "Production: 00\n",
        "Data: 00\n", "Block 10: 00 00 00 00\n",
    };
    for (uint32_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        snprintf(copy, sizeof copy, "%s%s", text, bad[i]);
        CHECK(parse(copy, strlen(copy), FILE_T55, 512), "accepted: %s", bad[i]);
    }
    static const char *const words[] = {"00 00 00", "00 00 00 00 00", "?? 00 00 00", "00 00 00 ??", "00  00 00 00",
                                        "0G 00 00 00", "00 00 00 0", "?? ?? ?? ?", "00000000", ""};
    for (uint32_t i = 0; i < sizeof words / sizeof words[0]; i++) {
        snprintf(copy, sizeof copy, "%sBlock 7: %s\n", text, words[i]);
        char *at = strstr(copy, "Block 7: ");
        snprintf(at, sizeof copy - (size_t)(at - copy), "Block 7: %s\n", words[i]);
        CHECK(parse(copy, strlen(copy), FILE_T55, 512), "accepted: %s", words[i]);
    }
    CHECK(parse(example_rfid, strlen(example_rfid), FILE_T55, 512), "an RFID file");
    CHECK(parse(text, strlen(text), FILE_RFID, 512) && parse(text, strlen(text), FILE_NFC, 512), "as another");
    CHECK(cardfile_peek((const uint8_t *)text, 30, FILE_T55) == CARDFILE_T5577 &&
              cardfile_peek((const uint8_t *)example_rfid, 30, FILE_T55) == CARDFILE_UNKNOWN,
          "peek");

    /* saved, listed and loaded on the drive */
    unit();
    make_t55(&c, 0x30);
    c.t55[0] = 0xE0150A20u;
    set_card(&c);
    SAYS("save", "T5577 E0150A20.t55\r\nok");
    SAYS("save", "T5577 E0150A20 2.t55\r\nok");
    SAYS("cards", "1 T5577 E0150A20 2.t55 T5577\r\n2 T5577 E0150A20.t55 T5577\r\nok");
    SAYS("rename T5577 E0150A20 2.t55 Door", "ok");
    SAYS("edit new 1k ok", "ok");
    SAYS("load Door.t55 ok", "ok");
    SAYS("card", "state done\r\ntype T5577\r\n");
    CHECK(strstr(out, "file Door.t55") && !memcmp(memcard()->t55, c.t55, sizeof c.t55), "loaded: %s", out);
    SAYS("delete Door.t55 ok", "ok");
}

/* what the fields of a file say has to fit */
#define NFC(uid, rest) "Filetype: Flipper NFC device\nVersion: 4\n" rest "UID: " uid "\nATQA: 00 04\nSAK: 08\n"

static void refused(const card_t *c, const char *from, const char *to, const char *why)
{
    static char file[1 << 17];
    uint32_t n = write_text(c);
    memcpy(file, text, n + 1);
    char *at = strstr(file, from);
    CHECK(at && strlen(from) == strlen(to), "no '%s'", from);
    if (!at)
        return;
    memcpy(at, to, strlen(to));
    const char *got = parse(file, n, cardfile_ext(c)[1] == 'r' ? FILE_RFID : FILE_NFC, 512);
    CHECK(got && !strcmp(got, TX(why)), "'%s' for '%s': %s", to, why, got ? got : "loaded");
}

void test_fields(void)
{
    static card_t c;
    static const uint8_t block0[5] = {0x11, 0x22, 0x33, 0x44, 0x44};

    make_classic(&c, 3, 4);
    memcpy(c.id.uid, block0, 4);
    card_put(&c, 0, block0, 5);
    refused(&c, "UID: 11", "UID: 12", "UID does not match block 0");
    refused(&c, "Block 0: 11 22 33 44 44", "Block 0: 11 22 33 44 45", "wrong UID check byte");
    make_nt(&c, NT_213, false);
    memcpy(c.id.uid, "\x04\x11\x22\x33\x44\x55\x66", 7);
    card_put(&c, 0, (const uint8_t *)"\x04\x11\x22\xBF\x33\x44\x55\x66", 8);
    refused(&c, "UID: 04 11", "UID: 04 12", "UID does not match block 0");
    refused(&c, "Page 1: 33", "Page 1: 34", "UID does not match block 0");

    static const struct {
        const char *file, *why;
    } bad[] = {
        {NFC("01 02 03 04 05 06 07 08 09 0A", "Device type: Mifare Classic\n") "Mifare Classic type: MINI\n",
         "blocks missing"},
        {NFC("01 02 03 04", "Device type: NTAG/Ultralight\n") "NTAG/Ultralight type: NTAG213\nPages total: 45\n",
         "pages missing"},
        {"Filetype: Flipper RFID key\nVersion: 1\nKey type: FDX-B\nData: 00 00 00 00 00 5F 80 00 00 00 00\n",
         "country 0 to 999"},
    };
    for (uint32_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        const char *got = parse(bad[i].file, strlen(bad[i].file), strstr(bad[i].file, "RFID") ? FILE_RFID : FILE_NFC, 512);
        CHECK(got && !strcmp(got, bad[i].why), "%u: %s", (unsigned)i, got ? got : "loaded");
    }
    /* whole files, with a UID of the wrong length */
    make_classic(&c, 4, 4);
    c.id.uid_len = 10;
    memset(c.data, 0, 16);
    memset(c.known, 0, 2);
    uint32_t n = write_text(&c);
    const char *got = parse(text, n, FILE_NFC, 512);
    CHECK(got && !strcmp(got, "UID length does not fit the type"), "10 byte Classic: %s", got ? got : "loaded");
    make_nt(&c, NT_210, false);
    c.id.uid_len = 4;
    n = write_text(&c);
    got = parse(text, n, FILE_NFC, 512);
    CHECK(got && !strcmp(got, "UID length does not fit the type"), "4 byte NTAG: %s", got ? got : "loaded");
    for (uint32_t country = 999; country <= 1000; country++) {
        memset(&c, 0, sizeof c);
        c.kind = CARD_FDXB;
        c.fdx_country = (uint16_t)country;
        write_text(&c);
        CHECK(!strstr(text, "# OpenKey") == (country == 999), "%u: %s", (unsigned)country, text);
    }

    /* the list reads a file as the loader does */
    static const char *const lists[] = {
        "\xEF\xBB\xBF" KEY("H10301", "01 02 03"),
        "# by hand\n\n \r\n" KEY("H10301", "01 02 03"),
        "Filetype: Flipper RFID key\r\n# a long comment, longer than the line the list keeps of it\r\nKey type: H10301 \r\n",
    };
    for (uint32_t i = 0; i < 3; i++)
        CHECK(cardfile_peek((const uint8_t *)lists[i], (uint32_t)strlen(lists[i]), FILE_RFID) == CARDFILE_HID,
              "list %u", (unsigned)i);
    static const char t55[] = "\xEF\xBB\xBF# x\nFiletype: OpenKey T5577\n";
    CHECK(cardfile_peek((const uint8_t *)t55, sizeof t55 - 1, FILE_T55) == CARDFILE_T5577, "list t55");
}

/* "save" without a name takes every card there is */
static void saves_as(const card_t *c, const char *file)
{
    static char command[80], answer[80];

    set_card(c);
    snprintf(answer, sizeof answer, "%s\r\nok", file);
    SAYS("save", answer);
    CHECK(strlen(file) > 4 && cards_file() && !strcmp(TX(cards_file()), file), "%s: %s", file, cards_error());
    snprintf(command, sizeof command, "load %s ok", file);
    SAYS(command, "ok");
    CHECK(!cards_error() && memcard()->kind == c->kind, "%s: %s", file, cards_error());
}

void test_suggested_names(void)
{
    static card_t c;
    char file[64];

    unit();
    for (uint32_t t = 0; t < NT_TYPES; t++) {
        char brief[16];
        make_nt(&c, (nt_type_t)t, false);
        memcpy(c.id.uid, "\x04\x11\x22\x33\x44\x55\x66", 7);
        card_put(&c, 0, (const uint8_t *)"\x04\x11\x22\xBF\x33\x44\x55\x66", 8);
        snprintf(brief, sizeof brief, "%s", nt_types[t].brief);
        for (char *p = brief; *p; p++) {
            if (*p == '?' || *p == '+')
                *p = '_';
        }
        snprintf(file, sizeof file, "%s 04112233445566.nfc", brief);
        saves_as(&c, file);
        CHECK(memcard()->nt.type == t, "type %u", (unsigned)t);
    }
    static const char *const types[MFC_TYPES] = {"4K", "2K", "1K", "1K", "Mini"};
    for (uint32_t t = 0; t < MFC_TYPES; t++) {
        unit();
        make_classic(&c, t, 4);
        snprintf(file, sizeof file, "%s %02X%02X%02X%02X.nfc", types[t], c.id.uid[0], c.id.uid[1], c.id.uid[2],
                 c.id.uid[3]);
        saves_as(&c, file);
    }
    unit();
    static const struct {
        uint8_t atqa, sak;
        const char *name;
    } others[] = {{0x44, 0x20, "CPU"}, {0x03, 0x00, "SM7"}, {0x44, 0x00, "NFC"}};
    for (uint32_t i = 0; i < 3; i++) {
        make_other(&c, 4);
        c.id.atqa[0] = others[i].atqa;
        c.id.sak = others[i].sak;
        memcpy(c.id.uid, "\x01\x02\x03\x04", 4);
        snprintf(file, sizeof file, "%s 01020304.nfc", others[i].name);
        saves_as(&c, file);
    }
    make_em(&c, 64);
    memcpy(c.em_id, "\x12\x34\x56\x78\x90", 5);
    c.khz = 125;
    saves_as(&c, "EM4100 1234567890.rfid");
    c.kind = CARD_NSC;
    c.periods = 0;
    c.khz = 0;
    saves_as(&c, "NSC 1234567890.nfc");
    memset(&c, 0, sizeof c);
    c.kind = CARD_HID;
    c.hid = hid_26(118, 1603);
    saves_as(&c, "HID 118 1603.rfid");
    c.hid = 0x12345678ABCull;
    saves_as(&c, "HID 12345678ABC.rfid");
    memset(&c, 0, sizeof c);
    c.kind = CARD_FDXB;
    c.fdx_country = 999;
    c.fdx_number = 123456789012ull;
    saves_as(&c, "FDXB 999 123456789012.rfid");

    /* the same names without the pack's texts */
    fake_texts_need_pack = true;
    CHECK(!text_from_pack(), "no pack");
    saves_as(&c, "FDXB 999 123456789012 2.rfid");
    memset(&c, 0, sizeof c);
    c.kind = CARD_HID;
    c.hid = hid_26(118, 1603);
    saves_as(&c, "HID 118 1603 2.rfid");
    c.hid = 0x12345678ABCull;
    saves_as(&c, "HID 12345678ABC 2.rfid");
    make_em(&c, 64);
    memcpy(c.em_id, "\x12\x34\x56\x78\x90", 5);
    c.kind = CARD_NSC;
    c.periods = 0;
    c.khz = 0;
    saves_as(&c, "NSC 1234567890 2.nfc");
    fake_texts_need_pack = false;
    memset(&c, 0, sizeof c);
    make_t55(&c, 0);
    c.t55[0] = 0xE0150A20u;
    saves_as(&c, "T5577 E0150A20.t55");
    for (uint32_t i = 0; i < 2; i++) {
        lfid_new(&c, i ? CARD_GID : CARD_SID);
        c.t55[T55_PAGE0 + 1] = 0x11223344u;
        saves_as(&c, i ? "GID 11223344.t55" : "SID 11223344.t55");
    }
}
