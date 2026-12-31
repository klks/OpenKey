/* SPDX-License-Identifier: MIT */
/* Reading at 125 kHz and above: EM4100, tags without a number, carriers. */
#include "read_test.h"

/* ---- EM4100 ---- */

const uint8_t id1[5] = {0x12, 0x34, 0x56, 0x78, 0x90}, id2[5] = {0x0F, 0x03, 0x68, 0x56, 0x8B};

/* the levels and distances printed in lf_125k.md for the first ID */
static const char *const levels1 =
    "H2 L1 H1 L1 H1 L1 H1 L1 H1 L1 H1 L1 H1 L1 H1 L1 H1 L2 H1 L1 H1 L1 H2 L1 H1 L2 H1 L1 H2 L2 "
    "H2 L2 H1 L1 H2 L1 H1 L2 H1 L1 H2 L2 H1 L1 H2 L2 H2 L2 H2 L2 H1 L1 H2 L1 H1 L2 H1 L1 H1 L1 "
    "H2 L1 H1 L1 H1 L1 H1 L1 H1 L2 H1 L1 H1 L1 H2 L1 H1 L2 H1 L1 H2 L2 H1 L1 H1 L1 H1 L1 H1 L1 "
    "H1 L1 H1 L1 H1 L1 H1 L1 H2 L2";
static const char *const rising1 = "3222222232" "2332442332" "4244423322" "3222322332" "4222222224";
static const char *const rising2 = "3222222232" "2223223222" "2222332332" "4224442332" "4223332324" "2";

/* feeds repeats of a level string; true if it gave the ID */
static bool feed(const char *levels, uint32_t khz, uint32_t periods, uint32_t late, uint32_t jitter, bool invert,
                 uint32_t skip, uint32_t repeats, const uint8_t want[5], uint32_t *got_periods)
{
    em4100_t d;
    uint8_t id[5];
    uint64_t t = 0, last = 0;
    uint32_t seed = 7, edges = 0;
    char was = 0;

    em4100_init(&d, khz);
    for (uint32_t r = 0; r < repeats; r++) {
        for (const char *p = levels; *p;) {
            char level = (char)((*p == 'H') != invert ? 'H' : 'L');
            uint32_t halves = (uint32_t)(p[1] - '0');
            p += p[2] ? 3 : 2;
            if (was && level != was) {
                seed = seed * 1103515245u + 12345u;
                uint64_t at = t * periods * 500 / khz + (level == 'L' ? late : 0) + 100;
                if (jitter)
                    at += (seed >> 16) % (2 * jitter + 1) - (uint64_t)jitter;
                if (edges++ >= skip) {
                    if (em4100_edge(&d, (uint32_t)(at - last), id, got_periods))
                        return !memcmp(id, want, 5);
                    last = at;
                }
            }
            was = level;
            t += halves;
        }
    }
    return false;
}

/* the level string of an ID, from the public frame format */
static void levels_of(const uint8_t id[5], char *out)
{
    uint64_t frame = 0x1FF;
    uint32_t column = 0;

    for (uint32_t k = 0; k < 10; k++) {
        uint32_t v = (id[k / 2] >> (k & 1 ? 0 : 4)) & 15;
        frame = frame << 5 | v << 1 | ((v ^ v >> 1 ^ v >> 2 ^ v >> 3) & 1);
        column ^= v;
    }
    frame = frame << 5 | column << 1;
    char run = 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i <= 128; i++) {
        bool one = i < 128 && (frame >> (63 - i / 2) & 1);
        char level = i == 128 ? 0 : (i & 1 ? !one : one) ? 'H' : 'L';
        if (level == run) {
            n++;
        } else {
            if (run)
                out += sprintf(out, "%c%u ", run, n);
            run = level;
            n = 1;
        }
    }
    out[-1] = 0; /* the last space */
}

/* the distances from rising edge to rising edge of one frame, from half bit `from` on */
static void rising(const char *levels, uint32_t from, char *out)
{
    char half[128];
    uint32_t n = 0, since = 0, k = 0;

    for (const char *p = levels; *p && n < 128; p += p[2] ? 3 : 2) {
        for (int i = 0; i < p[1] - '0' && n < 128; i++)
            half[n++] = p[0];
    }
    for (uint32_t i = 1; i <= 128; i++) {
        since++;
        uint32_t at = (from + i) % 128;
        if (half[at] == 'H' && half[(at + 127) % 128] == 'L') {
            out[k++] = (char)('0' + since);
            since = 0;
        }
    }
    out[k] = 0;
}

void test_em4100(void)
{
    static char levels[2][600];
    uint32_t periods = 0;

    CHECK(em4100_frame_ok(0xFF8CA64A98F8C802ull) && em4100_frame_ok(0xFF83C03322A646E4ull), "the two frames");
    for (uint32_t i = 0; i < 64; i++)
        CHECK(!em4100_frame_ok(0xFF8CA64A98F8C802ull ^ (1ull << i)), "one bit wrong: %u", i);

    levels_of(id1, levels[0]);
    levels_of(id2, levels[1]);

    /* the printed levels and distances: they start in the middle of the stop bit, one half before */
    char got[80];
    rising(levels1, 0, got);
    CHECK(!strcmp(got, rising1), "printed levels: %s", got);
    rising(levels[0], 127, got);
    CHECK(!strcmp(got, rising1), "first ID: %s", got);
    rising(levels[1], 127, got);
    CHECK(!strcmp(got, rising2), "second ID: %s", got);
    static const uint32_t rates[] = {64, 32, 16}, carriers[] = {125, 175, 250, 300, 375, 500};
    for (uint32_t c = 0; c < 6; c++) {
        /* 32 and 16 periods per bit only at 125 kHz */
        for (uint32_t r = 0; r < (c ? 1u : 3u); r++) {
            uint32_t khz = carriers[c], n = rates[r];
            /* the shift and the noise of the spec, smaller where the bits are shorter */
            uint32_t late = n == 16 ? 14 : c > 1 ? 20 : 22, jitter = n == 16 ? 3 : 5;
            for (uint32_t invert = 0; invert < 2; invert++) {
                for (uint32_t skip = 0; skip < 130; skip += 7) {
                    CHECK(feed(levels1, khz, n, late, jitter, invert, skip, 6, id1, &periods) && periods == n,
                          "printed levels, %u kHz, %u, inverted %u, from edge %u: %u", khz, n, invert, skip, periods);
                }
                CHECK(feed(levels[1], khz, n, late, jitter, invert, 0, 6, id2, &periods) && periods == n,
                      "second ID, %u kHz, %u, inverted %u", khz, n, invert);
                CHECK(feed(levels[0], khz, n, 0, 0, invert, 3, 6, id1, &periods), "clean, %u kHz, %u", khz, n);
            }
            CHECK(!feed(levels[0], khz, n, late, jitter, false, 0, 1, id1, &periods), "one frame is not enough");
        }
    }
    CHECK(feed(levels1, 125, 32, 45, 0, false, 0, 6, id1, &periods), "falling edges 45 us late");

    /* wrong parity: never */
    static char bad[600];
    strcpy(bad, levels1);
    char *p = strstr(bad + 150, "H2 L2");
    CHECK(p != NULL, "a place to damage");
    p[1] = '1';
    p[4] = '1';
    for (uint32_t c = 0; c < 6; c++) {
        CHECK(!feed(bad, carriers[c], 64, 20, 5, false, 0, 20, id1, &periods), "damaged frame");
        if (c) {
            CHECK(!feed(levels[0], carriers[c], 32, 0, 0, false, 0, 6, id1, &periods), "32 periods at %u", carriers[c]);
        }
    }

    /* noise only */
    em4100_t d;
    uint8_t id[5];
    uint32_t seed = 99, hits = 0;
    em4100_init(&d, 125);
    for (uint32_t i = 0; i < 2000000; i++) {
        seed = seed * 1103515245u + 12345u;
        uint32_t v = seed >> 16;
        uint32_t us = i & 1 ? 20 + v % 1100 : (1 + v % 2) * 256 + v % 30;
        hits += em4100_edge(&d, v % 5000 ? us : 0, id, &periods);
    }
    CHECK(!hits, "noise gave %u cards", hits);
}

/* ---- 125 kHz tags without a number ---- */

static uint32_t wr_seed;

static uint32_t wr(uint32_t n)
{
    wr_seed = wr_seed * 1103515245u + 12345u;
    return (wr_seed >> 8) % n;
}

/* one distance from rising to rising edge as two edges, the falling one `high` after the first */
static void period(lf_rhythm_t *r, uint32_t us, uint32_t high)
{
    lf_rhythm_edge(r, high);
    lf_rhythm_edge(r, us - high);
}

/* The distances of spec/lf_125k.md "Nothing there": humps, scatter from 24 us to over 2 ms,
 * 100 of 3500 longer than 2 ms. */
static uint32_t noise_us(void)
{
    static const uint16_t hump[4] = {80, 208, 344, 488};
    uint32_t k = wr(3500);

    if (k < 100)
        return 2000 + wr(6000);
    if (k < 900)
        return 24 + wr(1976);
    return hump[wr(4)] - 30 + wr(61);
}

void test_rhythm_module(void)
{
    lf_rhythm_t r;
    uint32_t longest = 0, near32 = 0, near64 = 0, total = 0;

    /* noise: 1000 times a listening time's worth, each edge direction as it falls */
    for (uint32_t seed = 0; seed < 1000; seed++) {
        wr_seed = seed * 2654435761u + 7;
        lf_rhythm_init(&r);
        for (uint32_t i = 0; i < 900; i++) {
            uint32_t us = noise_us();
            total++;
            for (uint32_t k = 2; k <= 4; k++) {
                near32 += us + 12 >= 128 * k && us <= 128 * k + 12;
                near64 += us + 12 >= 256 * k && us <= 256 * k + 12;
            }
            period(&r, us, 8 + wr(us - 16));
        }
        longest = r.best > longest ? r.best : longest;
        CHECK(lf_rhythm_found(&r) == RHYTHM_NONE, "noise %u: a run of %u", seed, r.best);
    }
    /* the noise is as bad as measured, or worse */
    CHECK(near32 * 1000 / total >= 30 && near64 * 1000 / total >= 10, "noise too kind: %u %u of %u", near32, near64,
          total);
    printf("  read: noise %u.%u %% / %u.%u %% in the windows, longest run %u of 64\n", near32 * 100 / total,
           near32 * 1000 / total % 10, near64 * 100 / total, near64 * 1000 / total % 10, longest);

    /* the measured patterns, with their spread of 8 us, the falling edge early or late */
    for (uint32_t seed = 0; seed < 200; seed++) {
        for (uint32_t numbered = 0; numbered < 2; numbered++) {
            wr_seed = seed * 40503u + numbered;
            lf_rhythm_init(&r);
            uint32_t base = numbered ? 512 : 256, high = base / 2 + 22 - (seed & 1) * 44;
            uint32_t rise = 4;
            for (uint32_t i = 0; i < 300; i++) {
                uint32_t us = base;
                if (numbered) /* 512, 768 or 1024 */
                    us += 256 * (wr(4) < 2 ? 0 : wr(2) + 1);
                else if (wr(1000) >= 987) /* 98.7 % at 256 */
                    us += 128 * (1 + wr(2));
                /* each edge 0..8 us off: rising to rising and falling to falling within 8 */
                uint32_t fall = wr(9), next = wr(9);
                lf_rhythm_edge(&r, high + fall - rise);
                lf_rhythm_edge(&r, us - high + next - fall);
                rise = next;
            }
            CHECK(lf_rhythm_found(&r) == (numbered ? RHYTHM_OTHER : RHYTHM_BLANK), "pattern %u, seed %u: %d, %u of %u",
                  numbered, seed, lf_rhythm_found(&r), r.best_twos, r.best);
        }
    }

    /* every rate; 63 in a row are not enough, lost edges start again */
    static const uint32_t bit_us[3] = {512, 256, 128};
    for (uint32_t i = 0; i < 3; i++) {
        for (uint32_t off = 0; off < 2; off++) {
            uint32_t us = bit_us[i] + (off ? (i == 2 ? 9 : 13) : (i == 2 ? 8 : 12));
            lf_rhythm_init(&r);
            for (uint32_t k = 0; k < 200; k++)
                period(&r, us, us / 2);
            CHECK(lf_rhythm_found(&r) == (off ? RHYTHM_NONE : RHYTHM_BLANK), "%u us: %d", us, lf_rhythm_found(&r));
        }
        lf_rhythm_init(&r);
        for (uint32_t k = 0; k < 400; k++) {
            period(&r, bit_us[i], bit_us[i] / 2);
            if (k % 60 == 59)
                lf_rhythm_edge(&r, 0);
        }
        CHECK(lf_rhythm_found(&r) == RHYTHM_NONE, "lost edges, rate %u: %u", i, r.best);
    }
}

/* a tag without a number; periods 32 as the blank one has */
void blank_tag(uint32_t kind)
{
    fake_tag = (fake_tag_t){.present = true, .periods = 32, .at125 = true, .at175 = true, .late_us = 22,
                            .jitter_us = 4, .other = (uint8_t)kind};
}

void test_no_number(void)
{
    uint32_t sounds;
    bool played;

    for (uint32_t kind = 1; kind <= 2; kind++) {
        fresh();
        blank_tag(kind);
        CHECK(run(3000) && reading_end() == (kind == 1 ? END_BLANK : END_UNKNOWN) && memcard()->kind == CARD_NONE,
              "read %u: %d", kind, reading_end());
        CHECK(!strcmp(sound_last(&sounds, &played), "bad"), "sound of read %u", kind);
        CHECK(fake_now - 1000 < 1000, "175 kHz listened to as well: %u ms", fake_now - 1000);
        ended_well("no number");

        CHECK(detect(WHERE_ALL) && reading_end() == END_FOUND && reading_found_count() == 1 &&
                  reading_found(0)->kind == (kind == 1 ? FOUND_BLANK : FOUND_UNKNOWN) && reading_found(0)->side == 0,
              "detect %u: %u", kind, reading_found_count());
        CHECK(!strcmp(sound_last(&sounds, &played), "good"), "sound of detect %u", kind);
        char type[24], id[2 * ISO_UID_MAX + 1];
        reading_describe(reading_found(0), type, sizeof type, id);
        CHECK(!strcmp(type, kind == 1 ? "125 kHz blank?" : "125 kHz unknown") && !*id, "described: %s", type);

        /* chosen from the list: the text; gone, or with a number meanwhile: not found */
        CHECK(reading_read_found(fake_now, 0) && finish_within(3000) &&
                  reading_end() == (kind == 1 ? END_BLANK : END_UNKNOWN),
              "chosen %u: %d", kind, reading_end());
        fake_tag.present = false;
        CHECK(reading_read_found(fake_now, 0) && finish_within(3000) && reading_end() == END_NOT_FOUND, "gone: %d",
              reading_end());
        fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .late_us = 22};
        memcpy(fake_tag.id, id1, 5);
        CHECK(reading_read_found(fake_now, 0) && finish_within(3000) && reading_end() == END_NOT_FOUND &&
                  memcard()->kind == CARD_NONE,
              "a number meanwhile: %d", reading_end());
        ended_well("chosen");
    }

    /* the card in memory stays */
    fresh();
    fake_classic(16, 0, 4);
    CHECK(run(30000), "a card first");
    uint32_t gen = memcard_generation();
    fake_card.present = false;
    blank_tag(1);
    CHECK(run(3000) && reading_end() == END_BLANK && memcard_generation() == gen &&
              memcard()->kind == CARD_CLASSIC && reading_state() == READ_DONE,
          "memory: %d", reading_end());

    /* a number wins, at every rate and start */
    static const uint32_t rates[3] = {64, 32, 16};
    for (uint32_t i = 0; i < 3; i++) {
        for (uint32_t start = 0; start < 12; start++) {
            fresh();
            fake_tag = (fake_tag_t){.present = true, .periods = rates[i], .at125 = true, .late_us = 14,
                                    .jitter_us = 3, .start_half = start * 11};
            memcpy(fake_tag.id, start & 1 ? id2 : id1, 5);
            CHECK(run(3000) && reading_end() == END_CARD && memcard()->kind == CARD_EM4100 &&
                      !memcmp(memcard()->em_id, fake_tag.id, 5) && memcard()->periods == rates[i],
                  "number at %u, start %u: %d", rates[i], start, reading_end());
            CHECK(detect(WHERE_LF) && reading_found_count() == 1 && reading_found(0)->kind == FOUND_EM4100,
                  "detect at %u", rates[i]);
        }
    }

    /* comes or goes while it is listened to: nothing, or what it is, never a number */
    uint32_t seen = 0, missed = 0;
    for (uint32_t at = 0; at <= 400000; at += 4000) {
        for (uint32_t goes = 0; goes < 2; goes++) {
            fresh();
            blank_tag(1);
            fake_tag.at175 = false;
            if (goes)
                fake_tag.until_us = at;
            else
                fake_tag.from_us = at;
            CHECK(run(3000), "no end");
            CHECK(reading_end() == END_BLANK || reading_end() == END_NOTHING, "%s at %u us: %d",
                  goes ? "goes" : "comes", at, reading_end());
            seen += reading_end() == END_BLANK;
            missed += reading_end() == END_NOTHING;
            ended_well("comes or goes");
        }
    }
    CHECK(seen > 50 && missed > 20, "%u seen, %u missed", seen, missed);

    /* with a Mifare card: two chips in one */
    fresh();
    fake_classic(16, 0, 4);
    blank_tag(1);
    CHECK(detect(WHERE_ALL) && reading_found_count() == 2 && reading_found(0)->kind == FOUND_CARD &&
              reading_found(1)->kind == FOUND_BLANK,
          "both: %u", reading_found_count());
    CHECK(run(30000) && reading_end() == END_CARD && memcard()->kind == CARD_CLASSIC, "read takes the card");
    CHECK(detect(WHERE_LF) && reading_found_count() == 1 && reading_found(0)->kind == FOUND_BLANK, "lf only");
    CHECK(detect(WHERE_BACK) && reading_found_count() == 1 && reading_found(0)->kind == FOUND_CARD, "back only");
    ended_well("two chips");

    /* over the air as measured noise: nothing */
    fresh();
    fake_tag.noise_only = true;
    fake_tag.periods = 64;
    CHECK(run(3000) && reading_end() == END_NOTHING, "noise: %d", reading_end());

    fresh();
    unit();
    blank_tag(1);
    SAYS("detect", "ok");
    app_ms(2000);
    SAYS("found", "pass found\r\n1 125 kHz blank? back\r\nok");
    SAYS("read 1", "ok");
    app_ms(2000);
    SAYS("found", "pass blank");
    SAYS("card", "state none");
    blank_tag(2);
    SAYS("read lf", "ok");
    app_ms(2000);
    SAYS("found", "pass unknown");
}

/* ---- carriers above 125 kHz ---- */

static const uint32_t all_khz[6] = {125, 175, 250, 300, 375, 500};

/* a tag of 64 periods a bit that answers at these carriers, bit 0: 125 kHz */
static void tag_at(uint32_t mask)
{
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = mask & 1, .at175 = mask & 2,
                            .at250 = mask & 4, .at300 = mask & 8, .at375 = mask & 16, .at500 = mask & 32,
                            .late_us = 20, .jitter_us = 4};
    memcpy(fake_tag.id, id1, 5);
}

static bool listed_tag(uint32_t khz)
{
    const read_found_t *f = reading_found(0);

    return reading_end() == END_FOUND && reading_found_count() == 1 && f->kind == FOUND_EM4100 && f->khz == khz &&
           f->periods == 64 && !memcmp(f->em_id, id1, 5);
}

/* a card with this range */
static bool read_card(uint32_t low, uint32_t high)
{
    const card_t *c = memcard();

    return reading_end() == END_CARD && c->kind == CARD_EM4100 && c->khz_low == low && c->khz_high == high &&
           c->khz == lf_made_for(low, high) && c->periods == 64 && !memcmp(c->em_id, id1, 5);
}

void test_carriers(void)
{
    uint32_t most_none = 0, most_tag = 0;

    for (uint32_t c = 0; c < 6; c++) {
        uint32_t khz = all_khz[c];
        for (uint32_t k = 0; k < 24; k++) {
            fresh();
            tag_at(1u << c);
            fake_tag.start_half = k * 11;
            fake_tag.inverted = k & 1;
            fake_tag.scatter = k < 12 ? 0 : 1500;
            fake_classic(16, 0, 4);
            fake_card.present = false;
            CHECK(detect(WHERE_ALL) && listed_tag(khz), "%u kHz, detect %u: %d, %u listed", khz, k, reading_end(),
                  reading_found_count());
            if (fake_now - 1000 > most_tag)
                most_tag = fake_now - 1000;
            ended_well("carrier detect");

            /* the listed one: straight to its carrier */
            uint32_t from = fake_now;
            reading_read_found(fake_now, 0);
            CHECK(finish_within(3000) && read_card(khz, khz), "%u kHz, the listed one %u: %d", khz, k, reading_end());
            CHECK(fake_now - from < 2000, "%u kHz: %u ms for the listed one", khz, fake_now - from);
            ended_well("carrier listed");

            fresh();
            tag_at(1u << c);
            fake_tag.start_half = k * 11;
            fake_tag.scatter = k < 12 ? 0 : 1500;
            CHECK(run(3000) && read_card(khz, khz), "%u kHz, read %u: %d", khz, k, reading_end());
            ended_well("carrier read");
        }
    }

    /* nothing there, and noise: the pass with every carrier */
    for (uint32_t noise = 0; noise < 2; noise++) {
        for (uint32_t detect_it = 0; detect_it < 2; detect_it++) {
            fresh();
            fake_tag.noise_only = noise;
            fake_tag.periods = 64;
            CHECK((detect_it ? detect(WHERE_ALL) : run(3000)) && reading_end() == END_NOTHING, "nothing: %d",
                  reading_end());
            if (fake_now - 1000 > most_none)
                most_none = fake_now - 1000;
            ended_well("nothing");
        }
    }
    CHECK(most_none > 1000 && most_none <= READ_PASS_MS && most_tag <= READ_PASS_MS, "%u ms, %u ms", most_none,
          most_tag);
    printf("  read: a pass without a card %u ms, with a tag above 125 kHz %u ms\n", most_none, most_tag);

    /* the six tags of spec/lf_125k.md section 4: bit 0 is 125 kHz */
    static const struct {
        uint32_t mask, low, high, made_for;
    } six[] = {{0x07, 125, 250, 125}, {0x07, 125, 250, 125}, {0x0F, 125, 300, 250},
               {0x1F, 125, 375, 300}, {0x3F, 125, 500, 375}, {0x20, 500, 500, 500}};
    uint32_t most_read = 0;
    for (uint32_t i = 0; i < 6; i++) {
        for (uint32_t k = 0; k < 8; k++) {
            fresh();
            tag_at(six[i].mask);
            fake_tag.start_half = k * 31;
            CHECK(run(3000) && read_card(six[i].low, six[i].high) && memcard()->khz == six[i].made_for,
                  "tag %u read %u: %u to %u", i, k, memcard()->khz_low, memcard()->khz_high);
            if (fake_now - 1000 > most_read)
                most_read = fake_now - 1000;
            ended_well("six, read");

            /* detect: as fast as before, one entry */
            fresh();
            tag_at(six[i].mask);
            fake_tag.start_half = k * 31;
            uint32_t khz = six[i].mask & 1 ? 125 : six[i].high;
            CHECK(detect(WHERE_ALL) && listed_tag(khz), "tag %u detect: %d", i, reading_end());
            CHECK(!(six[i].mask & 1) || fake_now - 1000 < 700, "tag %u: a detect of %u ms", i, fake_now - 1000);
            ended_well("six, detect");

            uint32_t from = fake_now;
            reading_read_found(fake_now, 0);
            CHECK(finish_within(3000) && read_card(six[i].low, six[i].high), "tag %u listed: %u to %u, %d", i,
                  memcard()->khz_low, memcard()->khz_high, reading_end());
            CHECK(fake_now - from <= READ_PASS_MS, "tag %u listed: %u ms", i, fake_now - from);
            ended_well("six, listed");
        }
    }
    CHECK(most_read <= READ_PASS_MS, "a read takes %u ms", most_read);
    printf("  read: a tag answering at all carriers is read in %u ms at most\n", most_read);

    /* another tag at another carrier is not mixed in */
    static const struct {
        uint32_t mask, other, low, high, listed;
    } two[] = {{0x07, 375, 125, 250, 1}, {0x07, 500, 125, 250, 1}, {0x06, 375, 175, 250, 2},
               {0x1E, 250, 175, 375, 2}, {0x30, 175, 175, 175, 2}};
    for (uint32_t i = 0; i < sizeof two / sizeof two[0]; i++) {
        fresh();
        tag_at(two[i].mask);
        fake_tag.id2_khz = two[i].other;
        memcpy(fake_tag.id2, id2, 5);
        CHECK(run(3000), "no end");
        const card_t *c = memcard();
        if (i < 4) {
            CHECK(read_card(two[i].low, two[i].high), "two tags %u: %u to %u", i, c->khz_low, c->khz_high);
        } else { /* the other one is met first */
            CHECK(c->kind == CARD_EM4100 && !memcmp(c->em_id, id2, 5) && c->khz_low == 175 && c->khz_high == 175,
                  "two tags %u: %u to %u", i, c->khz_low, c->khz_high);
        }
        ended_well("two tags, read");

        CHECK(detect(WHERE_LF) && reading_found_count() == two[i].listed, "two tags %u: %u listed", i,
              reading_found_count());
        if (two[i].listed == 2) {
            CHECK(reading_found(0)->khz != reading_found(1)->khz &&
                      memcmp(reading_found(0)->em_id, reading_found(1)->em_id, 5),
                  "two tags %u: the entries", i);
            for (uint32_t e = 0; e < 2; e++) {
                uint8_t want[5];
                memcpy(want, reading_found(e)->em_id, 5);
                reading_read_found(fake_now, e);
                CHECK(finish_within(3000) && reading_end() == END_CARD && !memcmp(memcard()->em_id, want, 5),
                      "two tags %u, entry %u", i, e);
                CHECK(detect(WHERE_LF) && reading_found_count() == 2, "again");
            }
        }
        ended_well("two tags, detect");
    }

    /* taken away while the other carriers are looked at: the card is kept, with what was seen */
    uint32_t kept = 0, lost = 0, shorter = 0, last_high = 0;
    for (uint32_t at = 1; at <= 1500; at += 5) {
        fresh();
        tag_at(0x3F);
        fake_tag.gone_at = 1000 + at;
        CHECK(run(3000), "no end");
        const card_t *c = memcard();
        if (reading_end() != END_CARD) { /* gone before the number: nothing, or a tag without one */
            CHECK(c->kind == CARD_NONE && (reading_end() == END_NOTHING || reading_end() == END_UNKNOWN),
                  "no number, but %d at %u", reading_end(), at);
            lost++;
        } else {
            CHECK(c->khz_low == 125 && read_card(125, c->khz_high), "gone at %u: %u to %u", at, c->khz_low,
                  c->khz_high);
            CHECK(c->khz_high >= last_high, "gone at %u: less than before", at);
            last_high = c->khz_high;
            shorter += c->khz_high < 500;
            kept++;
        }
        ended_well("taken away");
    }
    CHECK(lost > 5 && shorter > 50 && kept > shorter && last_high == 500, "%u lost, %u shorter, %u kept", lost,
          shorter, kept);

    /* comes or goes, the times counting from each carrier: nothing or the number */
    uint32_t seen = 0, missed = 0;
    for (uint32_t at = 0; at <= 1300000; at += 2000) {
        for (uint32_t goes = 0; goes < 2; goes++) {
            fresh();
            tag_at(8); /* 300 kHz */
            if (goes)
                fake_tag.until_us = at % 200000;
            else
                fake_tag.from_us = at % 200000;
            CHECK(run(3000), "no end");
            CHECK(read_card(300, 300) || (reading_end() == END_NOTHING && memcard()->kind == CARD_NONE),
                  "%s at %u us: %d", goes ? "goes" : "comes", at % 200000, reading_end());
            seen += reading_end() == END_CARD;
            missed += reading_end() == END_NOTHING;
            ended_well("comes or goes above 125");
        }
    }
    CHECK(seen > 100 && missed > 100, "%u seen, %u missed", seen, missed);

    /* cancelled while the other carriers are looked at: the card before stays */
    uint32_t cancelled = 0;
    for (uint32_t after = 500; after <= 1200; after += 100) {
        fresh();
        tag_at(0x3F);
        reading_read(fake_now, WHERE_ALL);
        bool ended = finish_within(after);
        reading_stop();
        CHECK(ended ? read_card(125, 500) : memcard()->kind == CARD_NONE && reading_end() == END_CANCELLED,
              "cancelled after %u ms: %d", after, reading_end());
        cancelled += !ended;
        CHECK(fake_all_off(), "cancelled after %u ms: left on", after);
        ended_well("cancelled");
    }

    CHECK(cancelled >= 3, "%u cancelled", cancelled);

    /* the carrier it is made for */
    static const struct {
        uint32_t low, high, is;
    } made[] = {{125, 125, 125}, {175, 175, 125}, {125, 250, 125}, {250, 250, 125}, {125, 300, 250},
                {125, 375, 300}, {125, 500, 375}, {375, 500, 375}, {500, 500, 500}};
    for (uint32_t i = 0; i < sizeof made / sizeof made[0]; i++)
        CHECK(lf_made_for(made[i].low, made[i].high) == made[i].is, "%u to %u", made[i].low, made[i].high);

    /* Mifare first */
    fresh();
    fake_classic(16, 0, 4);
    tag_at(32);
    CHECK(detect(WHERE_ALL) && reading_found_count() == 2 && reading_found(0)->kind == FOUND_CARD &&
              reading_found(1)->khz == 500,
          "both: %u", reading_found_count());
    uint32_t from = fake_now;
    CHECK(run(30000) && reading_end() == END_CARD && memcard()->kind == CARD_CLASSIC, "read takes the card %u",
          fake_now - from);
    ended_well("Mifare first");
    CHECK(detect(WHERE_LF) && listed_tag(500), "low frequencies only");
    CHECK(detect(WHERE_BACK) && reading_found_count() == 1 && reading_found(0)->kind == FOUND_CARD, "back only");

    /* stopped above 125 kHz: all off, nothing listed */
    for (uint32_t after = 400; after <= 1200; after += 100) {
        fresh();
        tag_at(32);
        reading_detect(fake_now, WHERE_ALL);
        finish_within(after);
        reading_stop();
        CHECK(!reading_active() && fake_all_off(), "stopped after %u ms", after);
        CHECK(detect(WHERE_ALL) && listed_tag(500), "again after %u ms", after);
        ended_well("stopped");
    }
}

/* ---- lf em ---- */

void test_lf_em(void)
{
    char want[24];

    for (uint32_t c = 0; c < 6; c++) {
        uint32_t khz = all_khz[c];
        char line[24];
        unit();
        fake_freq_reset();
        tag_at(1u << c);
        snprintf(line, sizeof line, "lf em %u", khz);
        SAYS(line, "khz ");
        snprintf(want, sizeof want, "khz %u\r\n", khz);
        CHECK(strstr(out, want) && strstr(out, "id 56A1B2C3D4") == NULL && strstr(out, "periods 64") &&
                  strstr(out, "misfit ") && strstr(out, "high ") && strstr(out, "low ") && strstr(out, "level ") &&
                  ends_with_ok(out),
              "%s -> %s", line, out);
        CHECK(!reading_active() && fake_all_off() && fake_freq_idle() && !fake_violations && !fake_freq_violations,
              "%s: left on", line);
        printf("  %u kHz: %s", khz, strstr(out, "frames "));
    }
    unit();
    fake_freq_reset();
    fake_tag = (fake_tag_t){0};
    SAYS("lf em 500", "id none\r\nframes 0\r\nmisfit 0\r\nhigh none\r\nlow none");
    SAYS("lf em 134", "lf em 125|175|250|300|375|500");
    SAYS("lf em", "lf em 125|");
    SAYS("lf em x", "lf em 125|");
    CHECK(fake_all_off() && fake_freq_idle(), "left on");
    SAYS("detect", "ok");
    SAYS("lf em 125", "busy");
    app_ms(3000);

    /* stopped half way: everything back */
    unit();
    fake_freq_reset();
    tag_at(4);
    reading_measure_em(fake_now, 250);
    app_ms(500);
    CHECK(reading_checking() && !fake_all_off() && !fake_freq_idle(), "measuring");
    reading_stop();
    CHECK(!reading_checking() && fake_all_off() && fake_freq_idle() && !reading_em(), "stopped");
}
