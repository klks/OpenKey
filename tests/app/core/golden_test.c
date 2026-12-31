/* SPDX-License-Identifier: MIT */
/* Every command's answer, written to golden.txt; run_tests.py compares it with tests/app/core/golden.txt. */
#include "crc32.h"
#include "fake_rf.h"
#include "test.h"

#define LONG_ANSWER 2000u /* longer answers are written as size and CRC */

/* "@..." sets up the fakes, "~..." is typed without waiting for its answer */
static const char *const script[] = {
    "format ok", "@wait 20000", "help", "HELP", "help me", "", " ", "\t", "  \t ", "nonsense", "nonsense a b c d e f g", "inf", "infox",
    "info", "  info  ", "\tinfo\t", "info x", "mem", "mem x", "pages", "pages x",
    "open", "open about", "open nowhere", "open about x", "open  about", "page", "page x", "texts", "texts x",
    "clone", "clone x", "open home",
    "key", "key OK", "key FOO", "key OK 0", "key OK -1", "key OK 1x", "key OK 99999999999999", "key OK 1 2",
    "key ok 50", "key BACK", "key\tBACK\t20",
    "shot", "shot x",
    "update", "update ok", "update cancel", "update please", "update ok now",
    "setup", "setup ok", "setup yes", "setup ok ok", "format", "format yes", "format ok ok",
    "set", "set brightness", "set brightness 10", "set brightness 9", "set brightness 101", "set brightness 0x20",
    "set dim 0", "set dim 45", "set dim -1", "set off 600", "set off 30", "set off 2m", "set battery aa",
    "set battery nimh", "set battery lipo", "set volume 3", "set dim 15 30", "set password own",
    "set password 1", "set own 1234567", "set own 1234567g", "set keymem on", "set mlock none", "set", "set brightness 100",
    "set dim 30", "set off 120", "set battery lipo",
    "sound", "sound key", "sound good", "sound bad", "sound ask", "sound none", "sound key x",
    "@idle", "detect", "detect x", "detect back", "detect front", "detect lf", "detect everywhere", "detect back x", "found",
    "found x", "@idle",
    "read", "read stop", "read x", "read 0", "read 1", "read 99", "read back ok", "read back x ok", "read stop", "@idle",
    "card", "card keys", "card data", "card x", "card keys x",
    "edit", "edit x", "edit new", "edit new 1k", "edit new 9k", "edit page 1 00000000", "edit uid 0102",
    "edit uid 010", "edit uid 01020304", "edit uid zz020304", "edit uid 0102030405060708090A0B",
    "edit block 1 00112233445566778899AABBCCDDEEFF", "edit block 1 00112233445566778899aabbccddeeff",
    "edit block 1 00112233", "edit block 0 00112233445566778899AABBCCDDEEFF", "edit block 300 00",
    "edit key 1 a A0A1A2A3A4A5", "edit key 1 B a0a1a2a3a4a5", "edit key 1 c A0A1A2A3A4A5", "edit key 40 a A0A1A2A3A4A5",
    "edit key 1 b A0A1A2A3A4", "edit access 1 0 0 0 1", "edit access 1 0 0 0 9", "edit access 0 1 1 1 1",
    "edit id 0102030405", "edit periods 32", "edit hid 2004060E", "edit facility 3", "edit number 4",
    "edit animal yes", "edit length 4", "edit data 0102", "edit as id", "edit country 999", "card",
    "edit new em4100", "edit new em4100 ok", "edit id 0102030405", "edit id 01020304", "edit id 010203040", "edit id 01020304zz",
    "edit periods 32", "edit periods 65", "edit periods x", "edit uid 0102", "card",
    "edit new hid ok", "edit hid 2004060E", "edit hid 2004060e00", "edit hid 2004060", "edit hid 2004060g",
    "edit facility 12", "edit facility 256", "edit number 1234", "edit number 65536", "card",
    "edit new fdxb ok", "edit country 999", "edit country 1000", "edit number 123456789012", "edit number 1234567890123",
    "edit number 12a", "edit animal yes", "edit animal maybe", "card",
    "edit new sid ok", "edit length 4", "edit length 99", "edit data 0102030405", "edit data 010", "edit data", "card",
    "edit new gid ok", "edit new nsc ok", "card",
    "edit new 4k ok", "edit uid 04112233", "edit block 4 00112233445566778899AABBCCDDEEFF",
    "edit key 39 b FFFFFFFFFFFF", "edit access 39 0 0 0 1", "edit access 39 0 0 0 7", "edit access 39 0 0 0 7 ok", "card",
    "card keys", "card data",
    "@idle", "edit new 1k ok", "edit new 1k ok extra", "edit block 0 00112233445566778899AABBCCDDEEFF ok",
    "save", "save x", "save replace", "cards", "cards x", "load", "load x", "load x ok", "load  x  ok  ",
    "rename", "rename a", "rename a.nfc b", "rename A.NFC  b c", "delete", "delete x", "delete x ok", "save  my card  ",
    "cards", "load 1", "load my card.nfc ok", "rename my card.nfc other", "cards", "delete other.nfc ok", "cards",
    "@idle", "readers", "readers x",
    "lf", "lf x", "lf em", "lf em 125", "lf em 126", "lf em 0", "lf em 125 x", "lf hid", "lf hid low", "lf hid high",
    "lf hid low x", "lf fdxb", "lf fdxb x", "lf read", "lf read 0 0", "lf read 0 7", "lf read 0 8", "lf read 1 1",
    "lf read 1 3", "lf read 2 1", "lf read 0 1 raw", "lf read 0 1 raw x", "lf read 0 1 x", "lf em4305",
    "lf em4305 info", "lf em4305 info 40", "lf em4305 info 55 raw", "lf em4305 info raw", "lf em4305 info 41",
    "lf em4305 info 40 raw x", "lf em4305 x", "@idle",
    "lf hts", "lf hts x", "lf hts page 1", "lf hts page 1-3", "lf hts page 3-1", "lf hts login page 2",
    "lf hts login", "lf hts high load warm", "lf hts wait 5", "lf hts wait", "lf hts break 3", "lf hts repeat 0",
    "lf hts repeat 2", "lf hts khz 125", "lf hts khz 500", "lf hts khz 126", "lf hts none", "lf hts none page 1",
    "lf hts page 1 page 2", "lf hts a b c d e f g h i j k l m n o p q r",
    "lf\thts", "lfhts", "lf  hts  none",
    "@idle", "nsc", "nsc x", "nsc raw", "nsc listen", "nsc raw 200", "nsc raw 3500", "nsc raw 3501", "nsc raw x",
    "nsc listen 0", "nsc raw 1 2",
    "nt", "nt magic", "nt x", "nt magic x",
    "@idle", "test", "test report", "test x", "test x y", "test a b c",
    "@idle", "freq", "freq x", "freq start", "@wait 500", "freq", "freq stop", "freq  stop  ", "freq start x",
    "@idle", "write", "write x", "write look", "write", "write stop", "write look khz 125", "write look khz 99999",
    "write look khz", "write look x", "write as id82", "write as t55", "write as x", "write go", "write go 01020304",
    "write uid no", "write uid 01020304", "write seal", "write seal 0102", "write seal 0102 ok", "write stop x",
    "write a b c d", "write a b c d e", "write 012345678901234567890123456789012345678901234567890123456789",
    "write stop",
    "@idle", "phone", "phone start", "phone card", "phone add", "write stop", "phone add", "phone write", "phone x",
    "phonex", "open home",
    "@idle", "erase", "erase x", "erase look", "erase", "erase show hf", "erase show lf", "erase show x", "erase go",
    "erase go 01020304", "erase stop", "erase stop x", "erase a b c", "erase a b c d",
    "erase 012345678901234567890123456789012345678901234567890123456789", "erase stop",
    "@idle", "mf", "mf x", "mf magic", "mf magic x", "mf block", "mf block read", "mf block read b 4 a FFFFFFFFFFFF",
    "mf block read f 4 b ffffffffffff", "mf block read b 4 c FFFFFFFFFFFF", "mf block read b 256 a FFFFFFFFFFFF",
    "mf block read b 4 a FFFFFFFFFFF", "mf block read b 4 a FFFFFFFFFFFFF", "mf block read b 4 a FFFFFFFFFFFG",
    "mf block read b 4 a FFFFFFFFFFFF x",
    "mf block write b 4 a FFFFFFFFFFFF 00112233445566778899AABBCCDDEEFF",
    "mf block write b 4 a FFFFFFFFFFFF 00112233445566778899AABBCCDDEEFF ok",
    "mf block write b 3 a FFFFFFFFFFFF 00112233445566778899AABBCCDDEEFF ok",
    "mf block write b 0 a FFFFFFFFFFFF 00112233445566778899AABBCCDDEEFF force",
    "mf block write b 4 a FFFFFFFFFFFF 00112233 ok", "mf gen1a", "mf gen1a read b 0", "mf gen1a read x 0",
    "mf gen1a read b 0 x", "mf gen1a read b 256", "mf  block  read b 4 a FFFFFFFFFFFF",
    "@idle", "hf", "hf x", "hf raw", "hf raw b", "hf raw b 26", "hf raw b 2", "hf raw b 26 bits=7", "@idle", "hf raw b 26 bits=9",
    "hf raw b 26 bits=0", "hf raw b 3000 crc", "hf raw f 50 00 crc", "hf raw f 5000 crc", "hf raw b 5000 crc keep",
    "hf raw b 5000 crc nosel", "hf raw b 26 bits=7 crc", "hf raw b A000 crc", "hf raw b A000 crc ok", "hf raw b zz",
    "hf raw b 0102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F20 crc",
    "hf raw b 0102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F2021222324252627282930313233343536373839404142434445464748494A4B4C4D4E4F5051525354555657585960",
    "hf raw b 26 a b c d e f g", "hf raw b 26 a b c d e f g h",
    "@idle", "simulate", "simulate x", "simulate start", "simulate", "simulate stop", "simulate start 125", "simulate stop",
    "simulate start 0", "simulate start 9999", "simulate start 10000", "simulate start 01000", "simulate start x",
    "simulate start 125 inverted", "simulate stop", "simulate start inverted", "simulate stop",
    "simulate start 125 126", "simulate stop x", "simulate a b c d", "simulate a b c d e",
    "simulate 012345678901234567890123456789012345678901234567890123456789",
    "@idle", "keys", "keys x", "keys list", "keys list x", "keys memory", "keys memory x", "keys forget", "keys forget x",
    "keys forget ok", "@idle", "keys stop", "keys stop x", "keys kind", "keys kind x", "keys stop", "keys check", "keys check 4 a",
    "keys check 4 c", "keys check 256 a", "keys stop", "keys try 4 a FFFFFFFFFFFF", "keys stop", "keys try 4 a FFFFFFFFFFF",
    "keys try 4 B ffffffffffff", "keys stop", "keys any 4 a FFFFFFFFFFFFA0A1A2A3A4A5", "keys stop", "keys any 4 a FFFFFFFFFFF",
    "keys any 4 a FFFFFFFFFFFFA0A1A2A3A4AZ", "keys static", "keys static 0 a 4 a", "keys stop", "keys nested 0 a 4 b",
    "keys stop", "keys nested 0 a 4", "keys darkside 4 a", "keys stop", "keys darkside", "keys maker", "keys stop",
    "keys maker x", "keys a b c d e f", "keys a b c d e f g",
    "@idle", "capture", "capture x", "capture start", "capture stop", "capture start x", "capture a b c",
    "@idle", "wifi", "wifi x", "wifi trace", "wifi trace names", "wifi trace x", "wifi trace names x", "wifi info",
    "wifi raw", "wifi raw 0 AT", "wifi raw 31 AT", "wifi join", "wifi join \"my net\" \"pass word\"",
    "wifi join \"open", "wifi leave", "wifi auto", "wifi auto on", "wifi auto off", "wifi auto x", "wifi scan",
    "wifix",
    /* with cards */
    "@idle", "@classic", "detect back", "@wait 3000", "found", "read ok", "@wait 5000", "card", "card keys", "card data", "read 1", "read back", "read back ok",
    "@idle", "card", "found", "keys kind", "keys", "keys check 4 a", "keys", "keys try 4 a FFFFFFFFFFFF", "keys",
    "keys any 4 a A0A1A2A3A4A5FFFFFFFFFFFF", "keys", "keys stop", "@idle", "mf magic", "@idle", "nt magic", "@idle", "hf raw b 26 bits=7",
    "hf raw b 26 bits=7 keep", "hf raw b 5000 crc nosel", "@idle", "mf block read b 4 a FFFFFFFFFFFF",
    "mf block read b 4 b FFFFFFFFFFFF", "mf gen1a read b 0", "@idle", "save", "cards", "write look", "write", "write stop",
    "erase look", "@wait 2000", "erase", "erase stop", "@idle", "phone", "phone card", "phone", "write stop", "open home",
    "simulate start", "@idle", "@none", "@em", "detect lf", "@wait 3000", "read lf ok", "@wait 5000", "card", "simulate start", "simulate", "simulate stop", "@idle", "lf", "lf em 125",
    "lf hid", "lf fdxb", "lf read 0 0", "lf em4305 info", "lf hts none", "write look", "write", "write stop",
    "@idle", "save", "save replace", "cards", "@none", "@idle",
    /* while an answer waits: looking, keys and the stop forms run, the rest waits */
    "~lf", "~page", "~texts", "~key BACK", "~ write stop ", "~erase stop", "~keys stop", "~read stop",
    "~simulate stop", "~freq stop", "~write  stop  x", "~info", "page",
    "~lf", "~shot", "page",
    /* too long, not text */
    "@long", "@long info", "in\x01" "fo", "\xff\xfe", "page",
    "recovery x", "recovery", "reboot", "off", "hang x", "hang", "@wait 400", /* the off, before format */
    "format ok", "format ok", "info", "@wait 20000", "cards",
};

static FILE *file;
static uint32_t later; /* rounds until the last answer was done */

static void app_ms(uint32_t ms)
{
    for (uint32_t end = fake_now + ms; fake_now < end;) {
        fake_now += 1;
        app_step(fake_now, true);
    }
}

/* as the serial port: nothing is taken while the command layer is not listening */
static void type(const char *s)
{
    for (uint32_t i = 0; i < 200000 && !cmd_listening(); i++) {
        app_ms(1);
        cmd_step();
    }
    while (*s)
        cmd_byte((uint8_t)*s++);
    cmd_byte('\n');
}

static void wait_answer(void)
{
    later = 0;
    for (; later < 200000 && cmd_busy(); later++) {
        app_ms(1);
        cmd_step();
    }
}

static void record(const char *line)
{
    fprintf(file, "> %s\n", line);
    if (out_len > LONG_ANSWER)
        fprintf(file, "[%u bytes, crc %08X]\n", (unsigned)out_len, (unsigned)ok_crc32(0, out, out_len));
    else
        fwrite(out, 1, out_len, file);
    if (later)
        fprintf(file, "[after %u rounds]\n", (unsigned)later);
}

static void setup(const char *what)
{
    static const uint8_t id[5] = {0x12, 0x34, 0x56, 0x78, 0x90};
    static char longest[CMD_LINE_MAX + 20];

    if (!strcmp(what, "classic")) {
        fake_classic(16, 0, 4);
        fake_may_write = true; /* the wake-ups and erase of a magic card */
    } else if (!strcmp(what, "em")) {
        fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .late_us = 22};
        memcpy(fake_tag.id, id, 5);
    } else if (!strcmp(what, "none")) {
        fake_card.present = false;
        fake_tag.present = false;
    } else if (!strcmp(what, "idle")) {
        static const char *const stops[] = {"read stop", "write stop", "erase stop", "keys stop", "simulate stop",
                                            "freq stop", "open home"};
        for (uint32_t i = 0; i < sizeof stops / sizeof stops[0]; i++) {
            type(stops[i]);
            wait_answer();
        }
        app_ms(3000);
    } else if (!strncmp(what, "wait ", 5)) {
        app_ms((uint32_t)atoi(what + 5));
    } else if (!strncmp(what, "long", 4)) {
        memset(longest, 'a', sizeof longest - 1);
        if (what[4])
            memcpy(longest, what + 5, strlen(what + 5));
        out_len = 0;
        type(longest);
        wait_answer();
        record(what);
    }
}

void test_golden(const char *dir)
{
    char path[1024];

    snprintf(path, sizeof path, "%s/golden.txt", dir);
    file = fopen(path, "wb");
    CHECK(file != NULL, "cannot write %s", path);
    if (!file)
        return;
    blank(true);
    put_app(&old_s);
    fake_rf_reset();
    fake_may_write = true;
    fake_now = 1000;
    input_init(0);
    app_init();
    cmd_init();
    app_ms(100);
    for (uint32_t i = 0; i < sizeof script / sizeof script[0]; i++) {
        const char *s = script[i];
        out_len = 0;
        out[0] = 0;
        if (*s == '@') {
            setup(s + 1);
            continue;
        }
        type(*s == '~' ? s + 1 : s);
        later = 0;
        if (*s != '~')
            wait_answer();
        record(s);
    }
    fclose(file);
}
