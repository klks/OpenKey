/* SPDX-License-Identifier: MIT */
/* K8678: WRITE, other carriers and the lock. */
#include "hts_test.h"

/* ---- WRITE: an EM4100 number onto the blank ---- */

static const uint8_t old_id[5] = {0x00, 0x00, 0x00, 0x21, 0xE6}, new_id[5] = {0x12, 0x34, 0x56, 0x78, 0x90};
uint32_t before[64]; /* the pages as they were */

/* the tag shows this number; a factory K8678 or ID8211 */
static void blank_tag(bool id8211)
{
    uint64_t frame = em4100_frame(old_id);

    unit();
    hts_tag_new(&fake_hts);
    if (id8211) {
        fake_hts.page[1] = 0xCA240000u;
        fake_hts.page[43] = 0x680639E0u;
    }
    fake_hts.page[4] = (uint32_t)(frame >> 32);
    fake_hts.page[5] = (uint32_t)frame;
    for (uint32_t i = 8; i < 41; i++)
        fake_hts.page[i] = i & 1 ? 0x55555555u : 0xAAAAAAAAu;
    fake_hts.may_write = true;
    fake_hts_card = true;
}

static void keep_pages(void)
{
    memcpy(before, fake_hts.page, sizeof before);
}

/* in memory: the card to be written */
static void in_memory(uint32_t kind, uint32_t periods)
{
    static card_t c;

    memset(&c, 0, sizeof c);
    c.kind = (uint8_t)kind;
    c.khz = kind == CARD_FDXB ? LF_FDXB_KHZ : 125;
    c.periods = (uint16_t)periods;
    memcpy(c.em_id, new_id, 5);
    c.hid = 0x2006EC0C86ull;
    if (kind == CARD_T5577) {
        c.t55[T55_PAGE0] = 0x00148040u;
        c.t55_known = 0x7Fu << T55_PAGE0;
    }
    memcard_set(&c);
}

static void (*between)(void); /* done between two steps of the app */

static void one_step(void)
{
    uint64_t at = ++fake_now;

    app_step(fake_now, true);
    cmd_step();
    if (between)
        between();
    if (fake_now - at > longest_step)
        longest_step = (uint32_t)(fake_now - at);
    CHECK(!fake_offs && !fake_reboots ? true : !plat_lf_held(), "off with the field held");
}

static void settle(void)
{
    for (uint32_t i = 0; i < 30000 && write_busy(); i++)
        one_step();
    for (uint32_t i = 0; i < 50 && (cmd_busy() || plat_lf_held()); i++)
        one_step();
    CHECK(!write_busy() && !plat_lf_held(), "no end, state %u", write_state());
}

/* what every write has to leave as it was */
static void untouched(const char *what)
{
    for (uint32_t i = 0; i < 64; i++)
        CHECK(i == 4 || i == 5 || fake_hts.page[i] == before[i], "%s: page %u changed", what, i);
    CHECK(!fake_hts.wrong, "%s: %u frames that must not be", what, fake_hts.wrong);
    CHECK(!fake_hts_cut, "%s: field cut in the programming", what);
    CHECK(fake_all_off() && !fake_violations, "%s: %u violations", what, (unsigned)fake_violations);
}

static bool holds(const uint8_t *id)
{
    uint64_t frame = em4100_frame(id);

    return fake_hts.page[4] == (uint32_t)(frame >> 32) && fake_hts.page[5] == (uint32_t)frame;
}

static void look(void)
{
    say("write look");
    settle();
    say("write");
}

static void go(void)
{
    say("write go lf");
    settle();
    say("write");
}

/* taken as it is, written: complete */
static void copy(const char *what)
{
    look();
    CHECK(strstr(out, "Only its number is changed."), "%s: look\n%s", what, out);
    go();
    CHECK(write_result() == WRITE_COMPLETE && holds(new_id), "%s: %u\n%s", what, write_result(), out);
    untouched(what);
}

static void refused(const char *what, const char *why)
{
    keep_pages();
    look();
    CHECK(strstr(out, why), "%s: no \"%s\" in\n%s", what, why, out);
    NOT("Only its number");
    say("write go lf");
    HAS("error");
    CHECK(!write_busy() && !fake_hts.programmed, "%s", what);
    untouched(what);
    CHECK(!memcmp(before, fake_hts.page, sizeof before), "%s: written", what);
}

static uint32_t at_frame, action, back_after;
static hts_tag_t saved;

static void take(uint32_t frame)
{
    if (frame == at_frame)
        fake_hts.present = false;
    if (back_after && frame == at_frame + back_after)
        fake_hts.present = true;
}

static bool wanted_action;

static void mark(uint32_t frame)
{
    wanted_action |= frame == at_frame;
}

/* outside the model's own step */
static void act(void)
{
    if (!wanted_action)
        return;
    wanted_action = false;
    if (action == 0)
        write_stop();
    else if (action == 1)
        reading_stop(); /* another job */
    else
        app_later(action == 2 ? ACTION_OFF : ACTION_REBOOT);
}

static void swap(uint32_t frame)
{
    if (frame == at_frame) {
        hts_tag_field(&fake_hts);
        fake_hts.page[0] ^= 0x01000000u;
    }
}

static void gone_after_one(uint32_t frame)
{
    if (frame == at_frame)
        fake_hts.present = false; /* it stays heard by itself */
}

void test_write_plain(void)
{
    between = NULL;
    for (uint32_t i = 0; i < 2; i++) {
        blank_tag(i);
        in_memory(CARD_EM4100, 64);
        keep_pages();
        look();
        HAS(i ? "ID8211, back\r\n" : "K8678, back\r\n");
        HAS("Now EM4100 00000021E6");
        HAS("New EM4100 1234567890");
        HAS("Only its number is changed.");
        CHECK(!fake_hts.programmed && write_state() == WRITE_READY, "look wrote");
        go();
        HAS("Copy complete.");
        HAS("Read back EM4100 1234567890");
        CHECK(holds(new_id) && fake_hts.programmed == 2, "%u pages", fake_hts.programmed);
        untouched("copy");
        look(); /* and again */
        HAS("It already has this number. Nothing to write.");
        say("write go lf");
        HAS("error");
        CHECK(fake_hts.programmed == 2, "written again");
    }

    /* one page is right already */
    blank_tag(false);
    in_memory(CARD_EM4100, 64);
    fake_hts.page[4] = (uint32_t)(em4100_frame(new_id) >> 32);
    keep_pages();
    copy("one page right");
    CHECK(fake_hts.programmed == 1, "%u pages", fake_hts.programmed);

    /* a blank that sends nothing by itself cannot be named a number, but is written */
    blank_tag(false);
    in_memory(CARD_EM4100, 64);
    fake_hts_quiet = true;
    keep_pages();
    look();
    HAS("No number on it");
    HAS("Only its number is changed.");

    /* the number of an interrupted write is no number: still completed */
    blank_tag(false);
    in_memory(CARD_EM4100, 64);
    fake_hts.page[5] = 0xFFFFFFFFu;
    keep_pages();
    copy("half written");

    /* the second password, and neither */
    blank_tag(false);
    in_memory(CARD_EM4100, 64);
    fake_hts.page[2] = 0xAAAAAAAAu;
    keep_pages();
    copy("second password");
    blank_tag(false);
    in_memory(CARD_EM4100, 64);
    fake_hts.page[2] = 0x12345678u;
    refused("password", "Its password is not known.");

    static const struct {
        uint32_t page, value;
        const char *why;
    } no[] = {
        {1, 0xDAA48000u, "Its pages 4 and 5 are locked."},
        {1, 0xDAA00000u, "Its settings do not send it."},  /* sends nothing */
        {1, 0xDAA80000u, "Its settings do not send it."},  /* pages 4 to 7 */
        {1, 0xDA840000u, "Its settings do not send it."},  /* 32 periods */
        {1, 0xDAB40000u, "Its settings do not send it."},  /* special 64 */
        {1, 0xDAE40000u, "Its settings do not send it."},  /* biphase */
        {1, 0xFAA40000u, "Its settings do not send it."},  /* FSK */
        {1, 0xDEA40000u, "Its settings do not send it."},  /* more pages */
        {1, 0xD9A40000u, "This Hitag tag cannot be written."},
        {43, 0x680739E0u, "This Hitag tag cannot be written."},
        {43, 0, "This Hitag tag cannot be written."},
    };
    for (uint32_t i = 0; i < sizeof no / sizeof no[0]; i++) {
        blank_tag(false);
        in_memory(CARD_EM4100, 64);
        fake_hts.page[no[i].page] = no[i].value;
        refused("setting", no[i].why);
    }

    static const struct {
        uint32_t kind, periods;
        const char *why;
    } cards[] = {{CARD_EM4100, 32, "Only 64 periods per bit fit it."},
                 {CARD_EM4100, 16, "Only 64 periods per bit fit it."},
                 {CARD_HID, 0, "Only EM4100 numbers fit this blank."},
                 {CARD_FDXB, 0, "Only EM4100 numbers fit this blank."},
                 {CARD_T5577, 64, "Only EM4100 numbers fit this blank."}};
    for (uint32_t i = 0; i < sizeof cards / sizeof cards[0]; i++) {
        blank_tag(i & 1);
        in_memory(cards[i].kind, cards[i].periods);
        refused("card", cards[i].why);
    }

    /* a page or its data refused */
    for (uint32_t i = 0; i < 3; i++) {
        blank_tag(false);
        in_memory(CARD_EM4100, 64);
        if (i < 2)
            fake_hts.refuse_page = 4 + i;
        else
            fake_hts.refuse_data = true;
        keep_pages();
        look();
        go();
        CHECK(write_result() == WRITE_UNFINISHED, "refused %u: %s", i, out);
        HAS("Not finished: the blank refused.");
        CHECK(fake_hts.programmed == (i == 1 ? 1u : 0u), "%u pages", fake_hts.programmed);
        untouched("page refused");
    }
}

void test_write_disturbed(void)
{
    uint32_t looking, writing;

    blank_tag(false);
    in_memory(CARD_EM4100, 64);
    keep_pages();
    look();
    looking = fake_hts_frames;
    go();
    writing = fake_hts_frames - looking;
    CHECK(looking == 5 && writing == 13, "%u and %u frames", looking, writing);

    /* any one answer lost */
    for (uint32_t k = 0; k < looking + writing; k++) {
        blank_tag(false);
        in_memory(CARD_EM4100, 64);
        keep_pages();
        fake_hts_lose = k;
        copy("lost");
    }

    /* another tag between the steps: nothing is written */
    static const struct {
        uint32_t page, flip;
    } other[] = {{0, 1}, {1, 1}, {43, 0x00020000u}};
    for (uint32_t i = 0; i < 3; i++) {
        blank_tag(false);
        in_memory(CARD_EM4100, 64);
        look();
        fake_hts.page[other[i].page] ^= other[i].flip;
        keep_pages();
        go();
        HAS("Not the blank looked at. Press WRITE again.");
        CHECK(!fake_hts.programmed, "written onto another");
        untouched("another tag");
    }

    /* another tag at any frame of the writing: what the other one holds stays */
    for (uint32_t k = 0; k < writing; k++) {
        blank_tag(false);
        in_memory(CARD_EM4100, 64);
        look();
        keep_pages();
        at_frame = fake_hts_frames + k;
        fake_hts_hook = swap;
        go();
        fake_hts_hook = NULL;
        before[0] = fake_hts.page[0];
        untouched("swapped");
        CHECK(write_result() == WRITE_COMPLETE ? holds(new_id) : true, "complete at %u", k);
    }

    /* taken away at any frame, in both steps; then once more */
    for (uint32_t k = 0; k < looking + writing; k++) {
        for (back_after = 0; back_after <= 40; back_after += 40) {
            blank_tag(false);
            in_memory(CARD_EM4100, 64);
            keep_pages();
            at_frame = k;
            fake_hts_hook = take;
            look();
            if (write_state() == WRITE_READY)
                go();
            fake_hts_hook = NULL;
            untouched("taken away");
            if (write_result() == WRITE_COMPLETE)
                CHECK(holds(new_id), "complete at %u", k);
            fake_hts.present = true;
            if (!holds(new_id))
                copy("once more");
        }
    }
    back_after = 0;

    /* stopped, another job, power off and reboot: at any frame, after the session */
    for (action = 0; action < 4; action++) {
        for (uint32_t k = 0; k < writing; k++) {
            blank_tag(false);
            in_memory(CARD_EM4100, 64);
            look();
            keep_pages();
            at_frame = fake_hts_frames + k;
            fake_hts_hook = mark;
            between = act;
            go();
            for (uint32_t i = 0; i < 3000 && action > 1 && !fake_offs && !fake_reboots; i++)
                one_step();
            fake_hts_hook = NULL;
            between = NULL;
            CHECK(action < 2 || fake_offs + fake_reboots == 1, "action %u at %u", action, k);
            CHECK(write_result() != WRITE_COMPLETE || holds(new_id), "action %u at %u", action, k);
            /* the session under way ran to its end */
            CHECK(k < 6 || holds(new_id), "action %u at %u: not to the end", action, k);
            untouched("cancel");
            if (action < 2 && !holds(new_id))
                copy("after a cancel");
        }
    }
}

/* a UID answer as measured, its first rise hidden: 24 distances after the edge at 158 us */
void test_uid_cut(void)
{
    static const struct {
        char level;
        uint16_t us;
    } seen[24] = {{'H', 1711}, {'L', 10},  {'H', 199}, {'L', 60},  {'H', 187}, {'L', 70},  {'H', 178}, {'L', 79},
                  {'H', 172},  {'L', 88},  {'H', 165}, {'L', 92},  {'H', 162}, {'L', 95},  {'H', 158}, {'L', 98},
                  {'H', 280},  {'L', 233}, {'H', 152}, {'L', 107}, {'H', 148}, {'L', 110}, {'H', 268}, {'L', 245}};
    static uint16_t heard[256], cut[256], other[256];
    static uint32_t at[256];
    static bool high[256];
    hts_tag_t t = {.late_us = 22};
    uint32_t n = 0, last = 0, now = 158, uid = 0, m;

    n = put_edge(heard, n, &last, now, true);
    for (uint32_t i = 0; i < 24; i++) {
        now += seen[i].us;
        n = put_edge(heard, n, &last, now, seen[i].level == 'L');
    }
    m = times(e, answer(&t, true, 0xA65301C2u, 32), at, high);
    for (uint32_t i = 0; i < m; i++)
        if (at[i] > now + 60)
            n = put_edge(heard, n, &last, at[i], high[i]);
    CHECK(hts_decode_ac(heard, n, &uid) && uid == 0xA65301C2u, "measured: %08X", uid);
    CHECK(hts_ac_answered(heard, n), "measured: no answer");

    for (uint32_t k = 0; k < 2000; k++) {
        uint32_t want = k ? rnd() : 0xA65301C2u;
        t.delay_us = k % 4 == 1 ? 1592 : k % 4 == 2 ? 1652 : 1622;
        t.jitter_us = k % 4 == 3 ? 12 : 0;
        n = answer(&t, true, want, 32);
        for (uint32_t lost = 0; lost <= 5; lost++) {
            /* the fall before the first rise heard comes clear of the jitter */
            m = lost ? swallowed(e, n, t.delay_us + lost * 256 - 14, cut) : n;
            if (!lost)
                memcpy(cut, e, n * sizeof e[0]);
            bool got = hts_decode_ac(cut, m, &uid);
            CHECK(lost <= 4 ? got && uid == want : !got, "%u units lost of %08X: %d %08X", lost, want, got, uid);
            CHECK(hts_ac_answered(cut, m), "%u units lost: no answer", lost);
            /* units 0.6 % long, as measured */
            uint32_t c = times(cut, m, at, high), o = 0, l = 0;
            for (uint32_t i = 0; i < c; i++)
                o = put_edge(other, o, &l, at[i] < 1800 ? at[i] : at[i] + (at[i] - 1800) * 6 / 1000, high[i]);
            got = hts_decode_ac(other, o, &uid);
            CHECK(lost > 4 || (got && uid == want), "slow, %u lost of %08X: %d", lost, want, got);
        }
        /* a whole unit late: never another number */
        t.delay_us = 1622 + 256;
        t.jitter_us = 0;
        n = answer(&t, true, want, 32);
        CHECK(!hts_decode_ac(e, n, &uid) || uid == want, "late: %08X as %08X", want, uid);
        /* spoilt in the middle: heard, not decoded */
        t.delay_us = 1622;
        n = answer(&t, true, want, 32);
        e[n / 2] += 100;
        CHECK(!hts_decode_ac(e, n, &uid) && hts_ac_answered(e, n), "spoilt %08X", want);
    }

    /* a tag that sends EM4100 by itself is no answer: 64 and 32 periods, and noise */
    for (uint32_t k = 0; k < 3000; k++) {
        uint32_t half = k % 2 ? 128 : 256, l = 0, o = 0;
        uint64_t frame = em4100_frame((uint8_t[]){k % 3 ? (uint8_t)rnd() : 0, (uint8_t)rnd(), 0, (uint8_t)rnd(), 0xFF});
        uint32_t skip = rnd() % 128;
        bool level = false;
        for (uint32_t i = skip; o < 250 && (i - skip) * half < 22000; i++) {
            bool next = (frame >> (63 - i / 2 % 64) & 1) != (i & 1);
            if (next != level)
                o = put_edge(other, o, &l, (i - skip) * half + 40, level = next);
        }
        CHECK(!hts_ac_answered(other, o), "EM4100 at %u taken for an answer", half);
    }
    uint32_t taken = 0, heard_of = 0;
    for (uint32_t k = 0; k < 100000; k++) {
        n = 4 + rnd() % 90;
        for (uint32_t i = 0; i < n; i++)
            e[i] = (uint16_t)((40 + rnd() % 700) | (i & 1 ? 0 : LF_HIGH));
        taken += hts_decode_ac(e, n, &uid);
        heard_of += hts_ac_answered(e, n); /* wrong only the safe way, and rarely */
    }
    CHECK(!taken && heard_of < 20 && !hts_ac_answered(e, 0), "noise %u, heard %u", taken, heard_of);
}

/* a K8678 whose UID answer does not decode never gets a T5577 frame */
void test_write_unclear(void)
{
    blank_tag(false);
    in_memory(CARD_EM4100, 64);
    fake_hts_card = true;
    fake_hts_garble = ~0u;
    keep_pages();
    uint32_t sessions = fake_hts_frames;
    look();
    HAS("Hitag tag, back");
    HAS("It did not answer clearly.");
    HAS("Move it a little and press WRITE again.");
    CHECK(!strstr(out, "T5577") && !strstr(out, "OK write"), "%s", out);
    /* and, not made out at 125, at the five other carriers */
    CHECK(fake_hts_frames - sessions == 3 * HTS_WRITE_REPEAT + 5 * 3 * HTS_REPEAT_MOST, "%u requests",
          fake_hts_frames - sessions);
    say("write go lf");
    HAS("error");
    settle();
    CHECK(!fake_writes && !fake_hts.wrong && !fake_hts.programmed, "wrote: %u", fake_writes);
    untouched("unclear");

    /* one session or two without a UID, then it is heard */
    for (uint32_t k = 1; k <= 2 * HTS_WRITE_REPEAT; k++) {
        blank_tag(false);
        in_memory(CARD_EM4100, 64);
        fake_hts_card = true;
        fake_hts_garble = k;
        keep_pages();
        copy("unclear at first");
    }

    /* an answer in one session only is enough */
    blank_tag(false);
    in_memory(CARD_EM4100, 64);
    fake_hts_card = true;
    fake_hts_garble = 1;
    fake_hts_hook = gone_after_one;
    at_frame = fake_hts_frames + 1;
    look();
    fake_hts_hook = NULL;
    HAS("It did not answer clearly.");
    CHECK(!fake_writes, "wrote");
}

/* "khz": the frames of spec/k8678.md "Other carriers", the answers counted in periods */
void test_carriers(void)
{
    static const struct {
        uint32_t khz, gap, zero, one, wait;
    } want[] = {{125, 64, 96, 160, 400},  {175, 46, 57, 114, 438}, {250, 32, 40, 80, 450},
                {300, 27, 33, 67, 450},   {375, 21, 27, 53, 469},  {500, 16, 20, 40, 450}};

    for (uint32_t i = 0; i < 6; i++) {
        lf_timing_t t;
        char line[48], told[32];
        hts_carrier_timing(want[i].khz, HTS_BREAK, &t);
        CHECK(t.lead == want[i].gap && t.gap == want[i].gap && t.zero == want[i].zero && t.one == want[i].one,
              "%u: %u %u %u", want[i].khz, t.gap, t.zero, t.one);
        CHECK(hts_carrier_wait(want[i].khz) == want[i].wait, "%u: wait %u", want[i].khz, hts_carrier_wait(want[i].khz));
        hts_carrier_timing(want[i].khz, 6, &t);
        CHECK(t.gap < want[i].gap && t.gap + t.zero == want[i].gap + want[i].zero, "%u: break 6", want[i].khz);

        blank_tag(false);
        fake_hts.may_write = false;
        snprintf(line, sizeof line, "lf hts login page 43 khz %u", want[i].khz);
        say(line);
        snprintf(told, sizeof told, "wait %u, repeat %u", want[i].wait, want[i].khz == 500 ? 8u : 5u);
        HAS(told);
        HAS("pb3 low, pb4 low");
        HAS("uid A65301C2");
        HAS("data 680439E0, crc right");
        CHECK(!fake_hts.wrong && !fake_hts.programmed && !fake_violations, "%u: wrote", want[i].khz);
        snprintf(line, sizeof line, "lf hts khz %u wait 300 repeat 2 high", want[i].khz);
        say(line);
        HAS("wait 300, repeat 2");
        HAS("pb3 high");
        settle();
    }
    CHECK(hts_carrier_wait(134) == 0, "134");
    say("lf hts");
    CHECK(!strstr(out, " kHz"), "%s", out);
    settle();
}

/* SELECT answers of K8678s as "lf hts khz" printed them: the first edge, then the levels held. No
 * UID in them: the answer is the configuration. r and f: a rise and a fall at the first edge */
typedef struct {
    uint32_t khz, first;
    bool first_high;
    const char *held;
} far_seen_t;

static const far_seen_t far_seen[] = {
    {175, 97, true, "L1970 L4 H174 L14 H166 L19 H161 L114 H253 L21 H154 L121 H246 L121 H242 L126 H236 L130 H139 L44 "
                    "H231 L136 H133 L49"},
    {175, 98, true, "H1969 L4 H175 L13 H166 L19 H161 L114 H253 L21 H154 L122 H246 L120 H242 L126 H237 L129 H139 L44 "
                    "H231 L136 H133 L50"},
    {250, 41, true, "H1147 L12 H112 L17 H108 L21 H104 L25 H101 L27 H99 L94 H158 L34 H94 L98 H154 L103 H152 L104 H151 "
                    "L105 H87 L41"},
    {300, 1, false, "L15 H46 L623 H58 L49 H58 L48 H59 L48 H59 L47 H59 L48 H58 L49 H58 L49 H57 L103 H108 L52 H58 "
                    "L102 H108"},
    {375, 552, true, "H504 L5 H79 L7 H78 L53 H116 L10 H75 L55 H114 L57 H112 L58 H112 L59 H70 L14 H112 L60 H68 L16 H69 "
                     "L17"},
    {375, 552, true, "L420 L3 H81 L5 H79 L7 H78 L53 H116 L10 H75 L55 H114 L57 H112 L58 H112 L59 H70 L14 H112 L60 H68 "
                     "L17"},
    {500, 431, true, "H505 L39 H155 L37 H103 L24 H103 L25 H102 L27 H53 L8 H103 L28 H51 L11 H55 L8 H55 L9 H55 L10 "
                     "H54 L10"},
    {500, 432, true, "H504 L38 H156 L36 H104 L24 H103 L25 H102 L26 H54 L8 H103 L28 H52 L10 H55 L8 H55 L9 H55 L10 "
                     "H54 L10"},
    {500, 432, true, "H504 L39 H155 L37 H103 L24 H103 L26 H101 L27 H53 L8 H103 L28 H52 L10 H55 L8 H55 L10 H54 L10 "
                     "H54 L10"},
    {500, 432, true, "H504 L39 H155 L37 H103 L24 H103 L26 H101 L27 H52 L9 H103 L28 H52 L10 H54 L9 H55 L10 H54 L10 "
                     "H54 L10"},
};

/* the edges of the text, then those of the model behind them */
static uint32_t far_edges(const far_seen_t *seen, uint32_t config, uint16_t *to)
{
    static uint32_t at[256];
    static bool high[256];
    hts_tag_t t = {.late_us = 22};
    uint32_t n = 0, last = 0, now = seen->first;

    n = put_edge(to, n, &last, now, seen->first_high);
    for (const char *p = seen->held; *p;) {
        bool rise = *p == 'L';
        now += (uint32_t)strtoul(p + 1, (char **)&p, 10);
        n = put_edge(to, n, &last, now, rise);
        while (*p == ' ')
            p++;
    }
    uint32_t m = times(e, page_answer(&t, config), at, high);
    for (uint32_t i = 0; i < m; i++) {
        uint32_t real = (at[i] - 26u) * 125u / seen->khz + 26u;
        if (real > now + 200u / (seen->khz / 25u)) /* beyond what the last one stands for */
            n = put_edge(to, n, &last, real, high[i]);
    }
    return n;
}

void test_far_answers(void)
{
    static uint16_t edges[256];
    static const uint32_t khz[] = {175, 250, 300, 375, 500}, uid_at[] = {1165, 820, 683, 550, 427};

    for (uint32_t i = 0; i < sizeof far_seen / sizeof far_seen[0]; i++) {
        hts_run_t r;
        hts_opt_t o = HTS_OPT_USUAL;
        uint32_t n = far_edges(&far_seen[i], 0xDAA40000u, edges);
        o.khz = (uint16_t)far_seen[i].khz;
        hts_begin(&r, &o);
        r.step = HTS_SELECT;
        hts_answer(&r, edges, n);
        CHECK(r.heard[HTS_SELECT].good && r.config == 0xDAA40000u && r.config_right, "seen %u, %u: %d %08X", i,
              far_seen[i].khz, r.heard[HTS_SELECT].good, r.config);
    }

    /* a UID answer of the model, its first rise where it was measured */
    for (uint32_t i = 0; i < 5; i++) {
        hts_tag_t t = {.late_us = 22};
        for (uint32_t k = 0; k < 200; k++) {
            uint32_t want = rnd(), o = 0, last = 0;
            static uint32_t at[256];
            static bool high[256];
            uint32_t m = times(e, answer(&t, true, want, 32), at, high);
            for (uint32_t j = 0; j < m; j++)
                o = put_edge(edges, o, &last, uid_at[i] + (at[j] - at[0]) * 125u / khz[i], high[j]);
            hts_run_t r;
            hts_opt_t opt = HTS_OPT_USUAL;
            opt.khz = (uint16_t)khz[i];
            hts_begin(&r, &opt);
            hts_answer(&r, edges, o);
            CHECK(r.heard[HTS_UID].good && r.uid == want, "UID at %u kHz: %d %08X of %08X", khz[i],
                  r.heard[HTS_UID].good, r.uid, want);
        }
    }
}

/* the lock and the frames behind it */
void test_lock(void)
{
    const uint64_t frame = em4100_frame(new_id);
    const uint32_t a = (uint32_t)(frame >> 32), b = (uint32_t)frame, k8678 = 0x680439E0u;

    CHECK(hts_lock_open(1, 0xDAA40000u, k8678, a, b, 125), "open");
    CHECK(hts_lock_open(1, 0xCA240000u, 0x680639E0u, a, b, 125), "open ID8211");
    for (uint32_t i = 0; i < 64; i++) {
        uint64_t bad = frame ^ 1ull << i;
        CHECK(!hts_lock_open(1, 0xDAA40000u, k8678, (uint32_t)(bad >> 32), (uint32_t)bad, 125), "bit %u", i);
    }
    CHECK(!hts_lock_open(1, 0xDAA48000u, k8678, a, b, 125) && !hts_lock_open(1, 0xDAA00000u, k8678, a, b, 125) &&
              !hts_lock_open(1, 0xDAA40000u, 0x680739E0u, a, b, 125) && !hts_lock_open(1, 0xDAA40000u, k8678, 0, 0, 125),
          "conditions");

    /* closed, or opened for another tag: a writing session sends no write frame */
    for (uint32_t open = 0; open < 2; open++) {
        static uint16_t e[1024];
        hts_tag_t t;
        hts_write_t w;
        lf_frame_t f;
        lf_timing_t timing;
        uint32_t listen;
        hts_tag_new(&t);
        t.may_write = true;
        t.delay_us = 0;
        hts_lock_close();
        if (open)
            CHECK(hts_lock_open(t.page[0] ^ 1, t.page[1], k8678, a, b, 125), "open");
        hts_write_begin(&w, true, false);
        hts_timing(HTS_BREAK, &timing);
        while (hts_write_next(&w, &f, &listen)) {
            uint32_t on[64], off[64], n = 0;
            for (uint32_t i = 1; i + 1 < lf_segments(&f); i += 2, n++) {
                on[n] = lf_segment_us(&f, &timing, i);
                off[n] = lf_segment_us(&f, &timing, i + 1);
            }
            hts_write_answer(&w, e, hts_tag_frame(&t, on, off, n, e, 1024));
        }
        CHECK(w.end == HTW_OTHER && !t.programmed && t.frames == 1, "lock %u: end %u", open, w.end);
    }
    hts_lock_close();

    /* the measuring command cannot write, whatever it is given, also while a lock is open */
    static const char *const all[] = {"lf hts login page 4", "lf hts login page 0-63", "lf hts login page 5 high load warm",
                                      "lf hts write page 4", "lf hts login page 4 write"};
    blank_tag(false);
    keep_pages();
    fake_hts.may_write = false; /* any write frame counts as wrong */
    CHECK(hts_lock_open(fake_hts.page[0], 0xDAA40000u, k8678, a, b, 125), "open");
    for (uint32_t i = 0; i < sizeof all / sizeof all[0]; i++)
        say(all[i]);
    hts_lock_close();
    CHECK(!fake_hts.wrong && !memcmp(before, fake_hts.page, sizeof before), "lf hts wrote");
    in_memory(CARD_EM4100, 64);
    say("write look");
    say("lf hts");
    HAS("error busy");
    settle();
}
