/* SPDX-License-Identifier: MIT */
/* Editing a card. */
#include "cards_test.h"

/* ---- editing ---- */

/* the trailer's access bytes bit by bit, as the data sheet lays them out */
static void sheet_bytes(const uint8_t cond[4], uint8_t out[3])
{
    out[0] = out[1] = out[2] = 0;
    for (int g = 0; g < 4; g++) {
        int c1 = cond[g] >> 2 & 1, c2 = cond[g] >> 1 & 1, c3 = cond[g] & 1;
        out[0] |= (uint8_t)((!c1) << g | (!c2) << (4 + g));
        out[1] |= (uint8_t)((!c3) << g | c1 << (4 + g));
        out[2] |= (uint8_t)(c2 << g | c3 << (4 + g));
    }
}

void test_access_bits(void)
{
    static card_t c;
    uint32_t refused = 0;

    edit_new(&c, NEW_1K);
    for (uint32_t all = 0; all < 4096; all++) {
        uint8_t cond[4], want[3], back[4];
        for (int g = 0; g < 4; g++)
            cond[g] = all >> (3 * g) & 7;
        sheet_bytes(cond, want);
        bool final = cond[3] != 1 && cond[3] != 3 && cond[3] != 5;
        static card_t before;
        before = c;
        const char *why = edit_access(&c, 1, cond, false);
        CHECK(final ? why == edit_final && !memcmp(&before, &c, sizeof c) : !why, "%u without ok: %s", all,
              why ? why : "-");
        refused += why != NULL;
        CHECK(!edit_access(&c, 1, cond, true), "%u with ok", all);
        const uint8_t *t = c.data + 7 * 16;
        CHECK(!memcmp(t + 6, want, 3) && t[9] == 0x69, "%u: %02X %02X %02X", all, t[6], t[7], t[8]);
        CHECK(mfc_access(t + 6, back) && !memcmp(back, cond, 4), "%u: not read back", all);
    }
    CHECK(refused == 5 * 512, "%u asked first", refused);

    /* what the eight conditions allow, from the two tables of the data sheet */
    static const char *const data[8] = {
        "read A|B, write A|B\nadd A|B, subtract A|B", "read A|B, write -\nadd -, subtract A|B",
        "read A|B, write -\nadd -, subtract -",       "read B, write B\nadd -, subtract -",
        "read A|B, write B\nadd -, subtract -",       "read B, write -\nadd -, subtract -",
        "read A|B, write B\nadd B, subtract A|B",     "read -, write -\nadd -, subtract -"};
    static const char *const trailer[8][3] = {
        {"write A", "read A, write -", "read A, write A"}, {"write A", "read A, write A", "read A, write A"},
        {"write -", "read A, write -", "read A, write -"}, {"write B", "read A|B, write B", "read -, write B"},
        {"write B", "read A|B, write -", "read -, write B"}, {"write -", "read A|B, write B", "read -, write -"},
        {"write -", "read A|B, write -", "read -, write -"}, {"write -", "read A|B, write -", "read -, write -"}};
    for (uint32_t i = 0; i < 8; i++) {
        char got[96], want[96];
        edit_words(i, false, got, sizeof got);
        CHECK(!strcmp(got, data[i]), "data %u: %s", i, got);
        edit_words(i, true, got, sizeof got);
        snprintf(want, sizeof want, "key A: %s\naccess: %s\nkey B: %s", trailer[i][0], trailer[i][1], trailer[i][2]);
        CHECK(!strcmp(got, want), "trailer %u: %s", i, got);
    }
}

/* every block and row that was not edited is as before, also what is unknown */
static void same_but(const card_t *a, uint32_t from, uint32_t n, const char *what)
{
    const card_t *c = memcard();

    for (uint32_t i = 0; i < CARD_BYTES; i++) {
        if (i >= from && i < from + n)
            continue;
        if (card_byte_known(a, i) != card_byte_known(c, i) || (card_byte_known(a, i) && a->data[i] != c->data[i])) {
            CHECK(0, "%s: byte %u changed", what, i);
            return;
        }
    }
}

static void unchanged(const char *line, const char *why)
{
    static card_t before;
    uint32_t edits = memcard_edits();

    before = *memcard();
    SAYS(line, why);
    CHECK(!memcmp(&before, memcard(), sizeof before) && edits == memcard_edits(), "%s changed the card", line);
}

void test_edit_commands(void)
{
    static card_t a, was;

    unit();
    SAYS("edit", "error no card in memory");
    SAYS("edit uid 01020304", "error no card in memory");
    SAYS("edit new 2k", "error edit new 1k");
    SAYS("edit new 1k", "ok");
    CHECK(!memcmp(memcard()->data, "\1\2\3\4\4\x08\x04\0", 8), "block 0 of a new 1K");
    SAYS("card", "type Mifare Classic 1K\r\nuid 01020304\r\natqa 0400\r\nsak 08");
    CHECK(strstr(out, "sectors 16 of 16 read\r\nkeys 16 of 32 found\r\nkey B readable 16\r\n") && strstr(out, "changed yes"), "%s", out);
    SAYS("card data", "3 FF FF FF FF FF FF FF 07 80 69 FF FF FF FF FF FF\r\n");
    SAYS("edit new 4k", "error the card in memory is not saved: add ok");
    SAYS("edit uid 0A0B0C0D", "ok");
    SAYS("card data", "0 0A 0B 0C 0D 00 08 04 00 ");
    unchanged("edit uid 01020304050607", "error the UID keeps its length");
    unchanged("edit uid 88020304", "error 88 announces a longer UID");
    unchanged("edit uid 0102030", "error bad value");
    unchanged("edit uid 0102030g", "error bad value");
    unchanged("edit uid", "error edit new, uid");
    unchanged("edit sak 20", "error edit new, uid, block");
    unchanged("edit atqa 0044", "error edit new, uid, block");
    SAYS("edit block 1 000102030405060708090a0b0c0d0e0f", "ok");
    SAYS("card data", "1 00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F");
    unchanged("edit block 64 000102030405060708090a0b0c0d0e0f", "error no such block");
    unchanged("edit block 1 0001", "error bad value");
    unchanged("edit block 0 01020304000000000000000000000000", "error the check byte does not fit the UID");
    unchanged("edit block 0 88000000880000000000000000000000", "error 88 announces a longer UID");
    SAYS("edit block 0 1122334444080400000000000000000F", "ok");
    SAYS("card", "uid 11223344");
    unchanged("edit block 3 FFFFFFFFFFFFFF078169FFFFFFFFFFFF", "error the access bits contradict themselves");
    unchanged("edit block 3 FFFFFFFFFFFFFF000000FFFFFFFFFFFF", "error the access bits contradict");
    unchanged("edit block 3 FFFFFFFFFFFFFF0F0069FFFFFFFFFFFF", "add ok");
    SAYS("edit block 3 FFFFFFFFFFFFFF0F0069FFFFFFFFFFFF ok", "ok");
    SAYS("edit key 1 a a0a1a2a3a4a5", "ok");
    SAYS("edit key 1 b B0B1B2B3B4B5", "ok");
    SAYS("card keys", "1 A0A1A2A3A4A5 - FF0780");
    SAYS("card data", "7 A0 A1 A2 A3 A4 A5 FF 07 80 69 B0 B1 B2 B3 B4 B5");
    unchanged("edit key 16 a a0a1a2a3a4a5", "error no such key");
    unchanged("edit key 1 c a0a1a2a3a4a5", "error bad value");
    unchanged("edit key 1 a a0a1", "error bad value");
    SAYS("edit access 2 4 4 4 3", "ok");
    SAYS("card data", "11 FF FF FF FF FF FF ");
    unchanged("edit access 2 0 0 0 0", "add ok");
    unchanged("edit access 16 0 0 0 1", "error no such sector");
    unchanged("edit access 2 8 0 0 1", "error bad value");
    unchanged("edit access 2 0 0 1", "error edit new");
    SAYS("edit access 2 0 0 0 0 ok", "ok");
    unchanged("edit id 0102030405", "error not an EM4100 tag");
    unchanged("edit periods 32", "error not an EM4100 tag");

    SAYS("edit new 4k ok", "ok");
    CHECK(!memcmp(memcard()->data, "\1\2\3\4\4\x18\x02\0", 8), "block 0 of a new 4K");
    SAYS("edit access 39 1 2 3 3", "ok");
    SAYS("edit block 255 A0A1A2A3A4A578778869B0B1B2B3B4B5", "ok");
    SAYS("card keys", "39 A0A1A2A3A4A5 B0B1B2B3B4B5");
    unchanged("edit block 256 00000000000000000000000000000000", "error bad value");

    SAYS("edit new em4100 ok", "ok");
    SAYS("card", "type EM4100\r\nid 0000000000\r\ndecimal 0000000000\r\nnumber 000,00000");
    SAYS("edit id 12345678ab", "ok");
    SAYS("card", "id 12345678AB\r\ndecimal 0878082219\r\nnumber 086,30891");
    SAYS("edit periods 16", "ok");
    SAYS("card", "periods 16");
    unchanged("edit periods 48", "error 16, 32 or 64");
    unchanged("edit periods x", "error bad value");
    unchanged("edit id 01", "error bad value");
    unchanged("edit uid 01020304", "error this card has none");
    unchanged("edit block 1 00000000000000000000000000000000", "error no such block");
    unchanged("edit key 0 a FFFFFFFFFFFF", "error no such key");
    a = *memcard();
    CHECK(!edit_decimal(&a, 4294967295u) && a.em_id[0] == 0x12 && a.em_id[1] == 0xFF && a.em_id[4] == 0xFF, "decimal");
    CHECK(!edit_number(&a, 255, 65535) && edit_number(&a, 256, 0) && edit_number(&a, 0, 65536) && a.em_id[2] == 255,
          "number");

    /* edit, save, load: equal; and into the same file again */
    for (uint32_t kind = 0; kind < 4; kind++) {
        static const char *const make[] = {"edit new 1k ok", "edit new 4k ok", "edit new em4100 ok", ""};
        char name[32], line[64];
        unit();
        if (kind == 3) { /* one with unknown bytes and keys */
            make_classic(&a, 3, 4);
            set_card(&a);
        } else {
            SAYS(make[kind], "ok");
        }
        if (kind == 2)
            SAYS("edit id 0011223344", "ok");
        else
            SAYS("edit key 0 a A0A1A2A3A4A5", "ok");
        a = *memcard();
        snprintf(name, sizeof name, "edited %u", kind);
        snprintf(line, sizeof line, "save %s", name);
        SAYS(line, "ok");
        app_ms(3000);
        SAYS("card", "changed no");
        SAYS("save replace", "ok");
        app_ms(3000);
        CHECK(!cards_error(), "replace: %s", cards_error());
        if (kind == 2)
            SAYS("edit id 5566778899", "ok");
        else
            SAYS("edit uid 21222324", kind == 3 ? "" : "ok");
        SAYS("edit key 1 b B0B1B2B3B4B5", kind == 2 ? "error" : "ok");
        was = *memcard();
        SAYS("card", "changed yes");
        SAYS("save replace", "ok");
        app_ms(3000);
        SAYS("card", "changed no");
        SAYS("cards", "1 edited");
        CHECK(!strstr(out, "\r\n2 "), "one file: %s", out);
        snprintf(line, sizeof line, "load %s.%s ok", name, kind == 2 ? "rfid" : "nfc");
        set_card(&a);
        CHECK(!strcmp(say(line), "ok\r\n"), "%s -> %s", line, out);
        app_ms(1000);
        CHECK(!cards_error() && equal(&was, memcard()), "kind %u: differ: %s; %d %d sak %02X %02X uid %02X %02X", kind,
              cards_error(), was.kind, memcard()->kind, was.id.sak, memcard()->id.sak, was.id.uid[0], memcard()->id.uid[0]);
    }

    /* unknown blocks stay unknown */
    unit();
    make_classic(&a, 1, 7);
    set_card(&a);
    SAYS("edit block 5 000102030405060708090a0b0c0d0e0f", "ok");
    same_but(&a, 5 * 16, 16, "block");
    was = *memcard();
    SAYS("edit key 3 a a0a1a2a3a4a5", "ok");
    same_but(&was, 15 * 16, 6, "key");
    was = *memcard();
    SAYS("edit access 4 0 0 0 1", "ok");
    same_but(&was, 19 * 16 + 6, 3, "access");
    CHECK(!card_byte_known(&a, 0) || card_byte_known(memcard(), 0), "block 0");
    was = *memcard();
    SAYS("edit uid 01020304050607", "ok");
    same_but(&was, 0, 7, "uid");
    CHECK(card_byte_known(&was, 0) == card_byte_known(memcard(), 0), "uid made block 0 known");
}
