/* SPDX-License-Identifier: MIT */
/* Ultralight and NTAG: WRITE, the lowest layer and the commands. */
#include "ntag_test.h"
#include "fake_text.h"

/* ---- writing ---- */

static card_t memory;

static bool settle(void)
{
    for (uint32_t i = 0; i < 100000 && (write_state() == WRITE_LOOKING || write_state() == WRITE_WRITING); i++)
        write_step(++fake_now);
    return write_state() != WRITE_LOOKING && write_state() != WRITE_WRITING;
}

static void look(void)
{
    const char *why = write_look(fake_now);

    CHECK(!why && settle(), "look: %s", why ? why : "no end");
}

static void go(void)
{
    const char *why = write_go(fake_now, NULL);

    if (why && write_confirming())
        why = write_go(fake_now, NULL);
    CHECK(!why && settle(), "go: %s\n%s", why ? why : "no end", lines());
    if (write_state() == WRITE_ASKING) { /* a UL-5 */
        why = write_answer(fake_now, "04112233445566");
        CHECK(!why && settle(), "answer: %s\n%s", why ? why : "no end", lines());
    }
}

/* a blank of the card's type with other content, and the card in memory */
static uint8_t before[256 * 4];

static void blank(nt_type_t type)
{
    fake_ntag(type, 0);
    fake_card.uid[6] = 0x77;
    fake_nt.mem[7] = 0x77;
    memcpy(before, fake_nt.mem, sizeof before);
    memcard_set(&memory);
    fake_may_write = true;
    memset(fake_plan, 0, sizeof fake_plan);
    for (uint32_t p = NT_USER_FIRST; p <= nt_types[type].user_last; p++)
        fake_plan[p / 8] |= (uint8_t)(1u << (p % 8));
}

static void source(nt_type_t type)
{
    memory = memory_of(type);
    for (uint32_t p = 4; p <= nt_types[type].user_last; p++) {
        uint8_t d[4] = {(uint8_t)p, 0x5A, (uint8_t)type, (uint8_t)~p};
        card_put(&memory, p * 4, d, 4);
    }
    fresh();
}

static bool user_copied(nt_type_t type)
{
    return !memcmp(fake_nt_page(4), memory.data + 16, 4 * (nt_types[type].user_last - 3u));
}

/* whatever happened: nothing but user pages */
static void rest_unchanged(nt_type_t type, const char *what)
{
    uint32_t end = 4u * (nt_types[type].user_last + 1u);

    CHECK(!memcmp(fake_nt.mem, before, 16) && !memcmp(fake_nt.mem + end, before + end, 4u * fake_nt.pages - end),
          "%s: a page outside the plan changed", what);
    /* at most one question a look, of two, and never to a tag that counts */
    CHECK(fake_nt.auths <= 2 && !fake_nt.limited, "%s: %u passwords", what, (unsigned)fake_nt.auths);
}

static void write_quiet(nt_type_t type, const char *what)
{
    static const uint8_t d[4];

    quiet(what);
    rest_unchanged(type, what);
    CHECK(iso_write_page(0, 4, d) == ISO_LOCKED, "%s: the lock is open", what);
}

static const uint8_t write_types[] = {NT_UL, NT_UL11, NT_UL21, NT_ULC, NT_213, NT_215, NT_216};

void test_write(void)
{
    for (uint32_t i = 0; i < sizeof write_types; i++) {
        nt_type_t type = (nt_type_t)write_types[i];
        const char *what = nt_types[type].brief;

        source(type);
        blank(type);
        look();
        CHECK(write_state() == WRITE_READY && write_allowed() && !fake_writes, "%s: look\n%s", what, lines());
        CHECK(strstr(lines(), "Data only, the UID stays") && strstr(lines(), "Not copied") &&
                  !strstr(lines(), "Changeable"),
              "%s: %s", what, lines());
        CHECK(!strcmp(TX(write_blank_uid()), "04112233445577"), "%s: %s", what, write_blank_uid());
        go();
        CHECK(write_result() == WRITE_DATA_ONLY && user_copied(type), "%s: %d\n%s", what, write_result(), lines());
        CHECK(strstr(lines(), "The UID stays 04 11 22 33 44 55 77."), "%s: %s", what, lines());
        write_quiet(type, what);
        /* again: nothing differs */
        uint32_t writes = fake_writes;
        look();
        CHECK(strstr(lines(), "All pages are equal"), "%s: %s", what, lines());
        go();
        CHECK(write_result() == WRITE_DATA_ONLY && fake_writes == writes, "%s: written again", what);
    }

    /* the original itself: asked twice */
    source(NT_213);
    blank(NT_213);
    fake_card.uid[6] = 0x66;
    fake_nt.mem[7] = 0x66;
    memcpy(before, fake_nt.mem, sizeof before);
    look();
    CHECK(strstr(lines(), "Is this the original?"), "%s", lines());
    CHECK(write_go(fake_now, NULL) && write_confirming() && !fake_writes, "one press");
    go();
    CHECK(write_result() == WRITE_COMPLETE && user_copied(NT_213), "original\n%s", lines());
    write_quiet(NT_213, "original");
}

static void refused(nt_type_t type, const char *what, const char *line)
{
    look();
    if (write_state() == WRITE_READY) {
        CHECK(!write_allowed() && strstr(lines(), line), "%s: allowed, or not said\n%s", what, lines());
        CHECK(write_go(fake_now, NULL) != NULL, "%s: started", what);
    } else {
        CHECK(write_state() == WRITE_DONE && strstr(lines(), line), "%s: %s", what, lines());
    }
    settle();
    CHECK(!fake_writes, "%s: written", what);
    write_quiet(type, what);
}

void test_refusals(void)
{
    static const uint8_t other[4] = {0x11, 0x22, 0x33, 0x44};

    source(NT_213);
    blank(NT_215);
    refused(NT_215, "larger", "not the same type");

    source(NT_215);
    blank(NT_213);
    refused(NT_213, "smaller", "not the same type");

    source(NT_213);
    blank(NT_213);
    fake_nt.mem[11] = 1;
    before[11] = 1;
    refused(NT_213, "locked", "!The blank has locked pages.");

    source(NT_213);
    blank(NT_213);
    fake_nt_page(40)[2] = 1;
    memcpy(before, fake_nt.mem, sizeof before);
    refused(NT_213, "dynamic lock", "!The blank has locked pages.");

    for (uint32_t access = 0; access < 2; access++) {
        source(NT_213);
        blank(NT_213);
        fake_nt_page(41)[3] = 20;
        fake_nt_page(42)[0] = access ? 0x80 : 0;
        memcpy(before, fake_nt.mem, sizeof before);
        refused(NT_213, "password", "!The blank has a password.");
    }

    source(NT_213);
    blank(NT_213);
    fake_nt_page(41)[0] = 0x44;
    fake_nt_page(41)[2] = 10;
    memcpy(before, fake_nt.mem, sizeof before);
    refused(NT_213, "mirror on the blank", "!The blank has a text mirror.");

    source(NT_213);
    {
        uint8_t cfg[4] = {0x44, 0, 10, 0xFF};
        card_put(&memory, 41 * 4, cfg, 4);
    }
    blank(NT_213);
    refused(NT_213, "mirror in the card", "!The card has a text mirror");

    source(NT_213);
    memory.known[30] &= (uint8_t)~1u; /* page 60 is none: page 39 is byte 156 */
    memory.known[156 / 8] &= (uint8_t)~(1u << (156 % 8));
    blank(NT_213);
    refused(NT_213, "incomplete", "!The card is not completely read.");

    source(NT_213);
    memory.nt.type = NT_I2CP1K;
    blank(NT_213);
    refused(NT_213, "I2C", "cannot be written.");

    source(NT_213);
    blank(NT_213);
    fake_add(0, 0, other, 4);
    refused(NT_213, "two cards", "Only the blank, please.");

    source(NT_213); /* no chips: FF is no second card */
    blank(NT_213);
    fake_chip_missing[0] = fake_chip_missing[1] = true;
    refused(NT_213, "no chips", "The reader does not answer.");
    fake_chip_missing[0] = fake_chip_missing[1] = false;

    source(NT_213);
    memcard_set(&memory);
    fake_classic(16, 0, 4);
    fake_may_write = true;
    look();
    CHECK(!write_allowed() && strstr(lines(), "not an Ultralight") && !fake_writes, "classic\n%s", lines());
}

/* ---- changeable tags ---- */

static const struct {
    uint8_t card, blank, kind;
    const char *name;
} kinds[] = {
    {NT_213, NT_213, FAKE_DIRECT, "direct write"},  {NT_UL, NT_UL, FAKE_DIRECT, "direct write"},
    {NT_ULC, NT_ULC, FAKE_DIRECT, "direct write"},  {NT_213, NT_213, FAKE_USCUID, "USCUID-UL"},
    {NT_UL11, NT_UL11, FAKE_USCUID, "USCUID-UL"},   {NT_215, NT_215, FAKE_21X, "NTAG21x"},
    {NT_216, NT_216, FAKE_21X, "NTAG21x"},          {NT_213, NT_213, FAKE_PWD, "password"},
    {NT_215, NT_215, FAKE_PWD, "password"},         {NT_UL11, NT_UL11, FAKE_GEN1A, "Gen1a"},
    {NT_213, NT_213, FAKE_GEN1A, "Gen1a"},          {NT_UL21, NT_UL21, FAKE_GEN1B, "Gen1b"},
    {NT_UL21, NT_MIKRON, FAKE_UL5, "UL-5"},         {NT_UL21, NT_MIKRON, FAKE_DIRECT, "direct write"},
};
#define KINDS (sizeof kinds / sizeof kinds[0])

/* a changeable blank, and the card in memory */
static void changeable(uint32_t i)
{
    nt_type_t type = (nt_type_t)kinds[i].card;

    source(type);
    fake_changeable((nt_type_t)kinds[i].blank, kinds[i].kind, 0);
    if (kinds[i].blank == NT_MIKRON) { /* laid out as a UL21 */
        memcpy(fake_nt_page(36), "\0\0\0\xBD", 4);
        memcpy(fake_nt_page(37), "\4\0\0\xFF", 4);
        memset(fake_nt_page(38), 0, 4);
    }
    fake_nt.mem[9] = 0x77; /* the internal byte */
    memcpy(before, fake_nt.mem, sizeof before);
    memcard_set(&memory);
    fake_may_write = true;
    memset(fake_plan, 0, sizeof fake_plan);
    fake_plan[0] = 7;
    for (uint32_t p = NT_USER_FIRST; p <= nt_types[type].user_last; p++)
        fake_plan[p / 8] |= (uint8_t)(1u << (p % 8));
}

static bool uid_copied(uint32_t i)
{
    const uint8_t want[12] = {0x04, 0x11, 0x22, 0xBF, 0x33, 0x44, 0x55, 0x66, 0x44,
                              kinds[i].kind == FAKE_21X ? 0x48 : 0x77, 0, 0};

    return !memcmp(fake_nt.mem, want, 12) && !memcmp(fake_card.uid, memory.id.uid, 7);
}

/* lock bytes, page 3, configuration, password */
static void rest_kept(uint32_t i, const char *what)
{
    uint32_t end = 4u * (nt_types[kinds[i].card].user_last + 1u);

    CHECK(!memcmp(fake_nt.mem + 10, before + 10, 6) && !memcmp(fake_nt.mem + end, before + end, 4u * fake_nt.pages - end),
          "%s: a page outside the plan changed", what);
    /* a kind that was not made out may be asked once; never one that counts */
    CHECK(!fake_nt.limited && fake_nt.wrong <= 1, "%s: a wrong password", what);
}

static void uid_quiet(uint32_t i, const char *what)
{
    static const uint8_t d[4];

    quiet(what);
    rest_kept(i, what);
    CHECK(iso_write_page(0, 0, d) == ISO_LOCKED && iso_write_page(0, 4, d) == ISO_LOCKED, "%s: the lock is open", what);
}

void test_magic(void)
{
    for (uint32_t i = 0; i < KINDS; i++) {
        char what[40], line[40];

        snprintf(what, sizeof what, "%s %s", nt_types[kinds[i].card].brief, kinds[i].name);
        snprintf(line, sizeof line, "(%s)", kinds[i].name);
        changeable(i);
        look();
        CHECK(write_state() == WRITE_READY && write_allowed() && !fake_writes, "%s: look\n%s", what, lines());
        CHECK(strstr(lines(), "Changeable ") && strstr(lines(), line) && strstr(lines(), "UID and data"), "%s: %s", what,
              lines());
        CHECK(strstr(lines(), kinds[i].kind == FAKE_UL5 ? "set once only" : "can be changed again"), "%s: %s", what,
              lines());
        CHECK(fake_nt.auths == (kinds[i].kind == FAKE_PWD), "%s: %u passwords", what, (unsigned)fake_nt.auths);
        go();
        CHECK(write_result() == WRITE_COMPLETE && uid_copied(i) && user_copied((nt_type_t)kinds[i].card),
              "%s: %d\n%s", what, write_result(), lines());
        CHECK(!strcmp(TX(write_blank_uid()), "04112233445566"), "%s: %s", what, write_blank_uid());
        CHECK(fake_nt.uid_writes == 3, "%s: %u UID pages", what, (unsigned)fake_nt.uid_writes);
        uid_quiet(i, what);
        /* again: it is the original now, and no UID page is sent */
        look();
        CHECK(strstr(lines(), "Is this the original?"), "%s: %s", what, lines());
        go();
        CHECK(write_result() == WRITE_COMPLETE && fake_nt.uid_writes == 3, "%s: again\n%s", what, lines());
    }
}

/* up to the question of a UL-5 */
static void ask(void)
{
    changeable(12);
    look();
    CHECK(!write_go(fake_now, NULL) && settle(), "go");
    CHECK(write_state() == WRITE_ASKING && write_busy(), "asked\n%s", lines());
    CHECK(user_copied(NT_UL21) && !fake_nt.uid_writes && !memcmp(fake_nt.mem, before, 16), "the UID before the answer");
}

void test_once(void)
{
    char q[120];

    ask();
    write_question(q, sizeof q);
    CHECK(strstr(q, "04 11 22 33 44 55 66") && strstr(q, "only once"), "%s", q);
    CHECK(write_answer(fake_now, "04112233445567") != NULL && !fake_nt.uid_writes, "another UID");
    CHECK(!write_answer(fake_now, "04112233445566") && settle(), "yes");
    CHECK(write_result() == WRITE_COMPLETE && uid_copied(12) && fake_nt.uid_writes == 3, "%s", lines());
    uid_quiet(12, "yes");

    ask();
    CHECK(!write_answer(fake_now, NULL) && settle(), "no");
    CHECK(write_result() == WRITE_DATA_ONLY && !fake_nt.uid_writes && !memcmp(fake_nt.mem, before, 16) &&
              strstr(lines(), "The UID stays"),
          "%s", lines());
    uid_quiet(12, "no");

    ask();
    fake_now += WRITE_ASK_MS;
    write_step(fake_now);
    CHECK(write_result() == WRITE_UNFINISHED && strstr(lines(), "no answer about the UID") && !fake_nt.uid_writes, "%s", lines());
    uid_quiet(12, "no answer");

    ask();
    write_stop();
    CHECK(write_state() == WRITE_DONE && !fake_nt.uid_writes, "stopped");
    uid_quiet(12, "stopped at the question");

    ask(); /* other data when the answer comes */
    fake_nt_page(20)[0] ^= 1;
    CHECK(!write_answer(fake_now, "04112233445566") && settle(), "yes");
    CHECK(write_result() == WRITE_UNFINISHED && strstr(lines(), "UID kept") && !fake_nt.uid_writes, "%s", lines());
    uid_quiet(12, "data differs");

    ask(); /* gone when the answer comes */
    fake_card.present = false;
    CHECK(!write_answer(fake_now, "04112233445566") && settle(), "yes");
    CHECK(write_result() == WRITE_UNFINISHED && !fake_nt.uid_writes, "%s", lines());
    uid_quiet(12, "gone");

    /* a copy that is not complete is not asked */
    changeable(12);
    fake_nt.lie_page = 20;
    look();
    CHECK(!write_go(fake_now, NULL) && settle(), "go");
    CHECK(write_result() == WRITE_UNFINISHED && !fake_nt.uid_writes, "%s", lines());
}

/* data only, the UID stays, and no UID page goes out */
static void data_only(const char *what, const char *line)
{
    look();
    CHECK(write_allowed() && strstr(lines(), "Data only, the UID stays") && !strstr(lines(), "Changeable") &&
              (!line || strstr(lines(), line)),
          "%s: %s", what, lines());
    go();
    CHECK(write_result() == WRITE_DATA_ONLY && user_copied((nt_type_t)memory.nt.type) && !fake_nt.uid_writes &&
              !memcmp(fake_nt.mem, before, 16),
          "%s: %d\n%s", what, write_result(), lines());
}

void test_unknown(void)
{
    static const uint8_t other[4] = {1, 2, 3, 4};
    static const uint8_t types[] = {NT_UL11, NT_UL21, NT_213, NT_215, NT_216};

    source(NT_213);
    blank(NT_213);
    memcpy(fake_nt.rats, other, fake_nt.rats_len = 4);
    data_only("unknown ATS", "Unknown kind");

    /* a USCUID-UL that does not take pages 0..3 directly */
    changeable(3);
    fake_nt.rats[6] = 0;
    fake_nt.kind = FAKE_GENUINE;
    memcpy(before, fake_nt.mem, sizeof before);
    look();
    CHECK(strstr(lines(), "Unknown kind") && !strstr(lines(), "Changeable"), "%s", lines());

    for (uint32_t i = 0; i < sizeof types; i++) {
        nt_type_t type = (nt_type_t)types[i];
        const char *what = nt_types[type].brief;

        /* wrong passwords are counted: none is sent */
        source(type);
        blank(type);
        fake_nt_page(nt_types[type].cfg + 1u)[0] = 3;
        memcpy(before, fake_nt.mem, sizeof before);
        data_only(what, NULL);
        CHECK(!fake_nt.auths, "%s: AUTHLIM and a password", what);
        write_quiet(type, what);

        /* CFG1 cannot be read: none either */
        source(type);
        blank(type);
        fake_nt_page(nt_types[type].cfg)[3] = 4;
        fake_nt_page(nt_types[type].cfg + 1u)[0] = 0x83;
        memcpy(before, fake_nt.mem, sizeof before);
        refused(type, what, "!The blank has a password.");
        CHECK(!fake_nt.auths, "%s: a password without CFG1", what);
    }

    /* a changeable one of the password kind that counts: left alone */
    changeable(7);
    fake_nt_page(42)[0] = 1;
    memcpy(before, fake_nt.mem, sizeof before);
    look();
    go();
    CHECK(!fake_nt.auths && !fake_nt.uid_writes && write_result() == WRITE_DATA_ONLY, "counting\n%s", lines());

    /* a Mikron tag that is nothing changeable is not a UL21 */
    source(NT_UL21);
    blank(NT_MIKRON);
    refused(NT_MIKRON, "Mikron", "not the same type");

    /* a card with a 4-byte UID gives none */
    changeable(0);
    memory.id.uid_len = 4;
    memcard_set(&memory);
    look();
    CHECK(strstr(lines(), "Data only, the UID stays"), "%s", lines());
}

/* another tag with the same UID at step 2: a genuine one that counts */
void test_swapped(void)
{
    static const uint8_t swapped[] = {0, 7, 9, 12};

    for (uint32_t i = 0; i < sizeof swapped; i++) {
        uint32_t k = swapped[i];
        changeable(k);
        look();
        uint32_t auths = fake_nt.auths;
        fake_nt.kind = FAKE_GENUINE;
        uint32_t cfg = kinds[k].card == NT_UL21 ? 37 : kinds[k].card == NT_UL11 ? 16 : 41;
        fake_nt_page(cfg + 1u)[0] = 1;
        memcpy(before, fake_nt.mem, sizeof before);
        go();
        CHECK(write_result() == WRITE_UNFINISHED && !memcmp(fake_nt.mem, before, kinds[k].kind == FAKE_UL5 ? 16 : sizeof before), "%s: %d\n%s",
              kinds[k].name, write_result(), lines());
        CHECK(fake_nt.auths == auths, "%s: a password to a tag that counts", kinds[k].name);
        uid_quiet(k, "swapped");
    }
}

/* after a fault: the copy is complete, or it is said that it is not */
static void told(uint32_t i, const char *what, int at)
{
    if (write_result() == WRITE_COMPLETE)
        CHECK(uid_copied(i) && user_copied((nt_type_t)kinds[i].card), "%s %s at %d: said to be copied", what, kinds[i].name,
              at);
    else
        CHECK(write_result() != WRITE_DATA_ONLY || !memcmp(fake_nt.mem, before, 10), "%s %s at %d: \"data only\"\n%s",
              what, kinds[i].name, at, lines());
}

void test_uid_faults(void)
{
    static const uint8_t some[] = {0, 3, 5, 7, 9, 11, 12};

    for (uint32_t s = 0; s < sizeof some; s++) {
        uint32_t i = some[s], half = 0;

        /* taken away at every exchange, for good or for a moment, and written once more */
        for (uint32_t back = 0; back < 2; back++) {
            for (int at = 0; at < (kinds[i].kind == FAKE_UL5 ? 240 : 110); at++) {
                changeable(i);
                look();
                fake_remove_after = at;
                fake_remove_late = at & 1;
                fake_return_ms = back ? 400 : 0;
                go();
                told(i, "removed", at);
                uid_quiet(i, "removed");
                fake_remove_after = -1;
                fake_card.present = true;
                /* pages 0 and 1 without 2: a wrong check byte, and no select finds it */
                if (fake_nt.mem[8] != (uint8_t)(fake_nt.mem[4] ^ fake_nt.mem[5] ^ fake_nt.mem[6] ^ fake_nt.mem[7])) {
                    half++;
                    CHECK(strstr(lines(), "half written") || write_result() == WRITE_UNFINISHED, "half at %d\n%s", at, lines());
                    continue;
                }
                look();
                CHECK(write_state() == WRITE_READY && write_allowed(), "%s: removed at %d, look\n%s", kinds[i].name, at,
                      lines());
                go();
                if (memcmp(fake_nt.mem, before, 10) == 0) /* a UID that is not told any more stays */
                    CHECK(write_result() == WRITE_DATA_ONLY || write_result() == WRITE_COMPLETE, "%s", lines());
                else if (kinds[i].kind != FAKE_UL5 || uid_copied(i))
                    CHECK(write_result() == WRITE_COMPLETE && uid_copied(i), "%s: removed at %d, again\n%s", kinds[i].name,
                          at, lines());
            }
        }
        CHECK(half < 20, "%s: half written %u times", kinds[i].name, (unsigned)half);

        /* stopped at every step */
        for (uint32_t at = 0; at < 600; at += 3) {
            changeable(i);
            look();
            CHECK(!write_go(fake_now, NULL), "go");
            for (uint32_t k = 0; k < at && (write_state() == WRITE_WRITING || write_state() == WRITE_ASKING); k++) {
                if (write_state() == WRITE_ASKING)
                    CHECK(!write_answer(fake_now, "04112233445566"), "answer");
                write_step(++fake_now);
            }
            write_stop();
            CHECK(settle(), "stop at %u", (unsigned)at);
            told(i, "stopped", (int)at);
            uid_quiet(i, "stopped");
        }

        /* wrong answers */
        for (uint32_t n = 2; n < 30; n++) {
            changeable(i);
            fake_nt.garble = n;
            look();
            if (write_state() == WRITE_READY && write_allowed()) {
                go();
                told(i, "garbled", (int)n);
            }
            uid_quiet(i, "garbled");
        }

        /* a UID page refused, or said to be taken and not stored */
        for (int page = 0; page < 3; page++) {
            for (int lie = 0; lie < 2; lie++) {
                changeable(i);
                if (lie)
                    fake_nt.lie_page = page;
                else
                    fake_nt.refuse_page = page;
                look();
                go();
                told(i, lie ? "lie" : "refused", page);
                /* page 2's lie: only what was to change there is missed */
                CHECK(write_result() == WRITE_UNFINISHED && strstr(lines(), "Not finished"), "%s: page %d %d\n%s",
                      kinds[i].name, page, lie, lines());
                if (kinds[i].kind != FAKE_UL5) /* whose data goes first */
                    CHECK(!memcmp(fake_nt.mem + 16, before + 16, 32), "%s: data after a failed UID", kinds[i].name);
                CHECK(fake_nt.used ? fake_nt.uid_writes <= 3 : 1, "%s: page 0 twice", kinds[i].name);
                uid_quiet(i, "refused UID");
            }
        }
    }
}

void test_write_faults(void)
{
    source(NT_213);
    blank(NT_213);
    fake_nt.refuse_page = 10;
    look();
    go();
    CHECK(write_result() == WRITE_UNFINISHED && strstr(lines(), "page 10 refused"), "refused\n%s", lines());
    write_quiet(NT_213, "refused page");

    source(NT_213);
    blank(NT_213);
    fake_nt.lie_page = 20;
    look();
    go();
    CHECK(write_result() == WRITE_UNFINISHED && strstr(lines(), "35 of 36 pages equal"), "lie\n%s", lines());
    write_quiet(NT_213, "lie");

    source(NT_213);
    blank(NT_213);
    fake_nt.tear_page = 12;
    look();
    go();
    CHECK(write_result() == WRITE_UNFINISHED, "torn\n%s", lines());
    write_quiet(NT_213, "torn");
    fake_card.present = true;
    look();
    go();
    CHECK(write_result() == WRITE_DATA_ONLY && user_copied(NT_213), "torn, again\n%s", lines());
    write_quiet(NT_213, "torn, again");

    /* taken away at every exchange, and written once more */
    for (uint32_t back = 0; back < 2; back++) {
        for (int at = 0; at < 100; at++) {
            source(NT_213);
            blank(NT_213);
            look();
            fake_remove_after = at;
            fake_remove_late = at & 1;
            fake_return_ms = back ? 400 : 0;
            go();
            write_quiet(NT_213, "removed");
            if (write_result() == WRITE_DATA_ONLY)
                CHECK(user_copied(NT_213), "removed at %d: said to be copied", at);
            else
                CHECK(!back, "removed at %d and back: %d\n%s", at, write_result(), lines());
            fake_remove_after = -1;
            fake_card.present = true;
            look();
            go();
            CHECK(write_result() == WRITE_DATA_ONLY && user_copied(NT_213), "removed at %d, again\n%s", at, lines());
        }
    }

    /* stopped at every step */
    for (uint32_t at = 0; at < 600; at += 5) {
        source(NT_213);
        blank(NT_213);
        look();
        CHECK(!write_go(fake_now, NULL), "go");
        for (uint32_t i = 0; i < at && write_state() == WRITE_WRITING; i++)
            write_step(++fake_now);
        write_stop();
        CHECK(settle(), "stop at %u", (unsigned)at);
        if (write_result() == WRITE_DATA_ONLY)
            CHECK(user_copied(NT_213), "stopped at %u: said to be copied", (unsigned)at);
        write_quiet(NT_213, "stopped");
    }

    /* wrong answers */
    for (uint32_t n = 2; n < 30; n++) {
        source(NT_213);
        blank(NT_213);
        fake_nt.garble = n;
        look();
        if (write_state() == WRITE_READY && write_allowed()) {
            go();
            if (write_result() == WRITE_DATA_ONLY)
                CHECK(user_copied(NT_213), "garble %u: said to be copied", (unsigned)n);
        }
        write_quiet(NT_213, "garbled");
    }
}

/* ---- the lowest layer ---- */

void test_lock(void)
{
    static const uint8_t d[4] = {1, 2, 3, 4};
    uint8_t f[2];
    uint32_t passed = 0;

    for (uint32_t a = 0; a < 256; a++) {
        for (uint32_t b = 0; b < 256; b++) {
            f[0] = (uint8_t)a;
            f[1] = (uint8_t)b;
            if (!iso_nt_allowed(f, 2))
                continue;
            passed++;
            CHECK((a == 0x39 && b <= 2) || (a == 0x3C && !b) || (a == 0x1A && !b) || (a == 0xE0 && b == 0x50),
                  "allowed %02X %02X", (unsigned)a, (unsigned)b);
        }
        f[0] = (uint8_t)a;
        CHECK(iso_nt_allowed(f, 1) == (a == 0x60), "one byte %02X", (unsigned)a);
    }
    CHECK(passed == 6, "%u pass", (unsigned)passed);

    fresh();
    fake_ntag(NT_213, 0);
    iso_plan_t plan;
    memset(&plan, 0, sizeof plan);
    plan.uid_len = 7;
    memcpy(plan.uid, fake_card.uid, 7);
    memset(plan.blocks, 0xFF, sizeof plan.blocks);
    iso_id_t id = {.uid_len = 7};
    memcpy(id.uid, fake_card.uid, 7);
    fm_power(0, true);
    fake_now += 10;
    fm_config(0);
    fake_now += 10;
    CHECK(iso_reselect(0, &id), "select");
    CHECK(iso_write_page(0, 4, d) == ISO_LOCKED, "no lock");
    iso_lock_pages(&plan, 39);
    for (uint32_t p = 0; p < 256; p++) {
        if (p < 4 || p > 39)
            CHECK(iso_write_page(0, p, d) == ISO_LOCKED, "page %u", (unsigned)p);
    }
    CHECK(iso_write(0, 4, plan.blocks) == ISO_LOCKED, "a Mifare write under this lock");
    iso_lock_pages(&plan, 255);
    CHECK(iso_write_page(0, 226, d) == ISO_LOCKED, "past the largest type");
    plan.uid[6] ^= 1;
    iso_lock_pages(&plan, 39);
    CHECK(iso_write_page(0, 4, d) == ISO_LOCKED, "another tag");
    iso_lock_close();
    /* pages 0..2: the armed bytes only, lock bytes 0, check bytes right */
    plan.uid[6] ^= 1;
    static const uint8_t head[12] = {0x04, 1, 2, 0x8F, 3, 4, 5, 6, 3 ^ 4 ^ 5 ^ 6, 0x48, 0, 0};
    uint8_t bad[12];
    CHECK(!iso_lock_uid(head, 0, false) || head[3] == 0x8F, "bytes");
    iso_lock_close();
    CHECK(!iso_lock_uid(head, 0, false), "no lock for pages");
    iso_lock_pages(&plan, 39);
    static const uint8_t wrong[] = {3, 8, 10, 11};
    for (uint32_t i = 0; i < sizeof wrong; i++) {
        memcpy(bad, head, 12);
        bad[wrong[i]] ^= 1;
        CHECK(!iso_lock_uid(bad, 0, false), "byte %u", (unsigned)wrong[i]);
    }
    CHECK(iso_write_page(0, 0, head) == ISO_LOCKED, "not armed");
    CHECK(iso_lock_uid(head, 0, false), "armed");
    CHECK(iso_write_page(0, 0, d) == ISO_LOCKED && iso_write_page(0, 3, head) == ISO_LOCKED, "other bytes");
    CHECK(iso_lock_uid(head, 1, false) && iso_write_page(0, 0, head) == ISO_LOCKED, "not woken");
    iso_lock_close();
    CHECK(!fake_writes && !fake_violations, "nothing left the antenna");
    fm_power(0, false);
}

/* ---- the commands, and a file on the drive ---- */

static void tick(void)
{
    fake_now += 5;
    app_step(fake_now, true);
}

static const char *say(const char *line)
{
    out_len = 0;
    out[0] = 0;
    while (*line)
        cmd_byte((uint8_t)*line++);
    cmd_byte('\n');
    for (uint32_t i = 0; i < 100000 && cmd_busy(); i++) {
        tick();
        cmd_step();
    }
    return out;
}

#define SAYS(line, part) CHECK(strstr(say(line), part) != NULL, "%s -> %s", line, out)

static void wait_ms(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 5)
        tick();
}

void test_commands(void)
{
    write_abort();
    memset(spi, 0xFF, sizeof spi);
    fake_rf_reset();
    fake_plat_reset();
    fake_usb = false;
    fake_now = 1000;
    app_init();
    app_setup();
    wait_ms(60000);
    cmd_init();

    fake_ntag(NT_213, 0);
    static const uint8_t ndef[] = {0x03, 0x0A, 0xD1, 0x01, 0x06, 'T', 0x02, 'e', 'n', 'H', 'i', '!', 0xFE};
    memcpy(fake_nt_page(4), ndef, sizeof ndef);
    SAYS("read", "ok");
    wait_ms(5000);
    SAYS("card", "type NTAG213\r\nuid 04112233445566\r\natqa 4400\r\nsak 00\r\nside back\r\npages 43 of 45 read");
    CHECK(strstr(out, "password none\r\nlocked no\r\nndef Text: Hi!") != NULL, "card: %s", out);
    SAYS("card data", "3 E1 10 12 00\r\n4 03 0A D1 01\r\n");
    CHECK(strstr(out, "43 ?? ?? ?? ??") != NULL, "data: %s", out);
    SAYS("card keys", "error");

    SAYS("edit page 10 01020304", "ok");
    SAYS("card data", "10 01 02 03 04");
    SAYS("edit page 2 00000000", "error lock bytes");
    SAYS("edit page 41 00000000", "error configuration");
    SAYS("edit uid 04010203040506", "error only pages");

    SAYS("save", "NTAG213 04112233445566.nfc");
    wait_ms(2000);
    SAYS("cards", "NTAG213 04112233445566.nfc NTAG");
    fake_ntag(NT_213, 0);
    SAYS("read ok", "ok"); /* another card in memory in between */
    wait_ms(5000);
    CHECK(!strncmp(say("load NTAG213 04112233445566.nfc ok"), "ok", 2), "load: %s", out);
    wait_ms(2000);
    SAYS("card", "type NTAG213");
    SAYS("card data", "10 01 02 03 04");

    CHECK(memcard()->data[40] == 1, "loaded: %s", say("card"));
    fake_card.uid[6] = 0x77;
    fake_may_write = true;
    for (uint32_t p = 4; p <= 39; p++)
        fake_plan[p / 8] |= (uint8_t)(1u << (p % 8));
    SAYS("write look", "ok");
    wait_ms(3000);
    SAYS("write", "state ready\r\nblank 04112233445577");
    CHECK(strstr(out, "Not copied") && strstr(out, "start possible"), "write: %s", out);
    SAYS("write go 04112233445577", "ok");
    wait_ms(3000);
    SAYS("write", "result data only");
    CHECK(fake_nt_page(10)[3] == 4 && !fake_violations, "written");
    write_abort();

    /* "nt magic": what a tag answers; nothing is written, no password is sent */
    static const struct {
        uint8_t kind;
        const char *part;
    } asked[] = {
        {FAKE_GENUINE, "rats none\r\n30 F0 refused\r\n30 FC refused\r\n"},
        {FAKE_DIRECT, "rats 0A 78 00 81 02 DB A0 C1 19 40\r\n"},
        {FAKE_USCUID, "kind USCUID-UL"},
        {FAKE_21X, "30 FC 00 00 00 00"},
        {FAKE_PWD, "kind not recognised"},
        {FAKE_GEN1A, "wake-up 40 and 43\r\nkind Gen1a"},
        {FAKE_GEN1B, "wake-up 40 alone\r\nkind Gen1b"},
    };
    for (uint32_t i = 0; i < sizeof asked / sizeof asked[0]; i++) {
        fake_changeable(NT_213, asked[i].kind, i & 1);
        fake_nt.kind = asked[i].kind;
        uint32_t writes = fake_writes;
        SAYS("nt magic", asked[i].part);
        CHECK(strstr(out, "version 00 04 04 02 01 00 0F 03") && strstr(out, "\r\nok\r\n"), "%s", out);
        CHECK(!fake_nt.auths && !fake_nt.page_writes && fake_writes == writes && !fake_violations, "kind %u: %s",
              asked[i].kind, out);
        CHECK(write_state() == WRITE_IDLE && !write_busy(), "still busy");
    }
    fake_changeable(NT_213, FAKE_GENUINE, 0); /* the longest ATS of E0 50 */
    char all[5 + 3 * 62 + 3] = "rats";
    for (uint32_t i = 0; i < 62; i++)
        sprintf(all + 4 + 3 * i, " %02X", fake_nt.rats[i] = (uint8_t)(0x3E - i));
    strcat(all, "\r\n");
    fake_nt.rats_len = 62;
    SAYS("nt magic", all);
    CHECK(strstr(out, "kind not recognised"), "long ATS: %s", out);
    fake_changeable(NT_MIKRON, FAKE_UL5, 0);
    SAYS("nt magic", "kind UL-5");
    fake_classic(16, 0, 4);
    fake_nt.on = false;
    SAYS("nt magic", "error This is not an Ultralight or NTAG.");
    fake_card.present = false;
    SAYS("nt magic", "error No blank found.");
    SAYS("nt", "error nt magic");
    CHECK(!fake_violations, "violations");
    write_abort();
}
