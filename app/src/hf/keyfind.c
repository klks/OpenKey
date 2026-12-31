/* SPDX-License-Identifier: MIT */
/* docs/spec/attacks.md sections 3 to 7 */
#include "keyfind.h"

#include <string.h>

#include "crypto1.h"
#include "fm17580.h"
#include "iso14443a.h"
#include "keymem.h"
#include "memcard.h"
#include "mfc.h"
#include "reading.h"
#include "text.h"

#define SELECT_FAILS   5u    /* in a row */
#define KIND_ROUNDS    16u
#define HARD_AFTER     5u    /* numbers not from the register */
#define SAMPLE_TRIES   4u
#define STATIC_STEP    160u  /* per login inside a login */
#define CALIBRATE      17u
#define CALIBRATE_FAIL 12u   /* in a row */
#define DIST_LEAST     100u
#define DIST_MOST      1200u
#define MARGIN         8u    /* beyond the least and most distance measured */
#define NESTED_FAIL    256u  /* in a row */
#define DARK_WAITS     3000u /* tries in a row without the first round's number */

enum { PH_OFF, PH_BOOT, PH_FIELD, PH_SELECT, PH_LOGIN, PH_INSIDE, PH_ASK };

static keys_result_t r;
static struct {
    uint8_t phase, reader, inside, select_fails, tries;
    uint16_t in_a_row;
    uint32_t t, started, sum;
    iso_id_t id;
    uint8_t key[6], target_key[6];
    crypto1_t c;
    /* KJ_ANY */
    uint8_t list[KEYS_LIST][6], count;
    bool refused; /* a login was refused: the next key once the card answers again */
    /* KJ_MAKER */
    uint8_t sector, slot, checks;
    bool works, have_clear; /* the maker's key is known; the clear number of this sample */
    uint32_t clear, first_enc;
    /* KJ_DARK */
    uint16_t par, waits;
    bool have_nt;
} k;

static uint8_t be(uint32_t word, uint32_t i)
{
    return (uint8_t)(word >> (24 - 8 * i));
}

static uint32_t uid_word(void)
{
    return (uint32_t)r.uid[0] << 24 | (uint32_t)r.uid[1] << 16 | (uint32_t)r.uid[2] << 8 | r.uid[3];
}

/* attacks.md section 5: the parity bits of bytes 0..2 against the next key stream bit */
static bool parity_fits(uint32_t nt, uint32_t ks, uint8_t par)
{
    for (uint32_t i = 0; i < 3; i++) {
        if ((odd_parity8(be(nt, i)) ^ (ks >> (16 - 8 * i) & 1u)) != (par >> i & 1u))
            return false;
    }
    return true;
}

/* nt of a login inside a login, with the key known */
static uint32_t decrypt_nt(const uint8_t key[6], uint32_t enc)
{
    crypto1_t c;
    uint32_t nt = 0, uid = uid_word();

    crypto1_init(&c, key);
    for (uint32_t i = 0; i < 4; i++)
        nt = nt << 8 | (uint8_t)(be(enc, i) ^ crypto1_byte(&c, (uint8_t)(be(uid, i) ^ be(enc, i)), true));
    return nt;
}

static void end(uint8_t state, const char *why)
{
    r.state = state;
    r.why = why;
}

/* power off and on again before the next select */
static void again(uint32_t now, bool power)
{
    k.t = now;
    k.inside = 0;
    if (power) {
        fm_power(k.reader, false);
        k.phase = PH_OFF;
    } else {
        k.phase = PH_SELECT;
    }
}

static void kind_done(uint32_t now)
{
    bool same = true;
    uint32_t valid = 0, first = 0;

    for (uint32_t i = 0; i < r.nts; i++) {
        if (!prng_valid(r.nt[i]))
            continue;
        if (!valid++)
            first = r.nt[i];
        same &= r.nt[i] == first;
    }
    if (r.off >= HARD_AFTER || valid < 2)
        r.kind = r.off >= HARD_AFTER ? KIND_HARD : KIND_UNKNOWN;
    else
        r.kind = same ? KIND_STATIC : KIND_WEAK;
    if (r.job != KJ_DARK)
        end(KEYS_DONE, NULL);
    else if (r.kind != KIND_WEAK)
        end(KEYS_FAILED, r.kind == KIND_STATIC ? T("static numbers: darkside needs changing ones")
                         : r.kind == KIND_HARD ? T("hard numbers: not from the register")
                                               : T("too few numbers to tell the kind"));
    else
        again(now, true);
}

/* a round failed: try again or give up */
static void round_failed(uint32_t now, const char *why)
{
    r.fails++;
    if (r.job == KJ_NESTED && r.measured < CALIBRATE ? ++k.in_a_row >= CALIBRATE_FAIL
        : r.job == KJ_NESTED                         ? ++k.in_a_row >= NESTED_FAIL
                                                     : ++k.tries >= SAMPLE_TRIES)
        end(KEYS_FAILED, why);
    else
        again(now, false);
}

/* ---- the chip maker's login: samples for a PC, attacks.md section 7 ---- */

static uint8_t first_of_sector(void)
{
    return (uint8_t)mfc_first_block(k.sector);
}

/* the next sample, or the end */
static void maker_next(uint32_t now)
{
    k.tries = 0;
    k.have_clear = false;
    if (++k.slot > 1) {
        k.slot = 0;
        k.sector++;
    }
    if (k.sector >= r.sectors)
        end(KEYS_DONE, NULL);
    else
        again(now, false);
}

static void maker_failed(uint32_t now)
{
    r.fails++;
    k.have_clear = false;
    if (++k.tries >= SAMPLE_TRIES)
        maker_next(now);
    else
        again(now, false);
}

/* the maker's login: first to find the key that reads block 0, then for each sample */
static void maker_login(uint32_t now)
{
    uint32_t nt = 0;
    uint8_t block0[16];
    iso_soft_t s = iso_soft_login(k.reader, &k.c, false, ISO_MAKER | (k.works ? k.slot : 0),
                                  k.works ? first_of_sector() : 0, mfc_maker_keys[r.maker], r.uid, &nt);

    if (!k.works) {
        if (s == ISO_SOFT_OK && iso_soft_read(k.reader, &k.c, 0, block0)) {
            k.works = true;
            r.chip = (uint8_t)mfc_chip(block0, k.id.sak);
        } else if (++r.maker >= MFC_MAKER_KEYS) {
            end(KEYS_FAILED, T("no key of the chip maker is taken"));
            return;
        }
        again(now, false);
        return;
    }
    if (s != ISO_SOFT_OK) {
        maker_failed(now);
        return;
    }
    k.phase = k.have_clear ? PH_ASK : PH_INSIDE;
}

/* the maker's login once more, inside: its number is the clear one of the next login inside */
static void maker_clear(uint32_t now)
{
    uint32_t enc;
    uint8_t par;

    if (!iso_soft_ask(k.reader, &k.c, ISO_MAKER | k.slot, first_of_sector(), &enc, &par)) {
        maker_failed(now);
        return;
    }
    k.clear = decrypt_nt(mfc_maker_keys[r.maker], enc);
    k.have_clear = true;
    again(now, false); /* the card waits for an answer: it gets none */
}

static void maker_take(uint32_t now)
{
    uint32_t enc, i = 2u * k.sector + k.slot;
    uint8_t par, err = 0;

    if (!iso_soft_ask(k.reader, &k.c, k.slot, first_of_sector(), &enc, &par)) {
        maker_failed(now);
        return;
    }
    /* the first is asked twice: only static encrypted numbers can be used */
    if (k.checks == 0) {
        k.checks = 1;
        k.first_enc = enc;
        again(now, false);
        return;
    }
    if (k.checks == 1) {
        if (enc != k.first_enc) {
            end(KEYS_FAILED, T("the encrypted number is not static"));
            return;
        }
        k.checks = 2;
    }
    for (uint32_t b = 0; b < 4; b++)
        err |= (uint8_t)(((par >> b) ^ odd_parity8(be(enc, b))) & 1u) << b;
    r.clear[i] = k.clear;
    r.inside[i] = enc;
    r.err[i] = err;
    r.have[i / 8] |= (uint8_t)(1u << (i % 8));
    r.samples++;
    maker_next(now);
}

/* one key of the list a step; the card is selected */
static void any_step(uint32_t now)
{
    if (k.refused) {
        k.refused = false;
        if (++r.tried >= k.count) {
            end(KEYS_DONE, NULL);
            return;
        }
    }
    if (iso_login(k.reader, r.target_slot, r.target_block, k.list[r.tried], r.uid)) {
        r.good = true;
        memcpy(r.key, k.list[r.tried], 6);
        keymem_add(r.key, r.uid);
        end(KEYS_DONE, NULL);
        return;
    }
    k.refused = true;
    again(now, false);
}

static void kind_step(uint32_t now)
{
    uint32_t nt = 0;

    if (iso_nonce(k.reader, 0, 0, &nt)) {
        r.nt[r.nts++] = nt;
        r.off += !prng_valid(nt);
    } else {
        r.fails++;
    }
    if (r.nts >= KEYS_NONCES || r.off >= HARD_AFTER || r.fails >= KIND_ROUNDS)
        kind_done(now);
    else
        again(now, true);
}

/* darkside, one try: the first round's number, then 8 bytes; only a 4-bit answer counts */
static void dark_step(uint32_t now)
{
    uint32_t nt = 0, most = r.rounds ? 32u : 256u;
    uint8_t data[8] = {0, 0, 0, (uint8_t)(r.rounds << 5)}, nack = 0;
    /* round one: all 256; later: bytes 0..2 as found then */
    uint8_t par = (uint8_t)(r.rounds ? k.par << 3 | (r.dark_par[0] & 7u) : k.par);
    bool got = iso_nonce(k.reader, r.target_slot, r.target_block, &nt);

    r.fails += !got;
    if (got && !k.have_nt) {
        k.have_nt = true;
        r.dark_nt = nt;
    }
    if (!got || nt != r.dark_nt) {
        if (++k.waits >= DARK_WAITS)
            end(KEYS_FAILED, T("the card's number does not repeat"));
        else
            again(now, true);
        return;
    }
    k.waits = 0;
    if (iso_dark(k.reader, data, par, &nack)) {
        memcpy(r.sent, data, 8);
        r.dark_par[r.rounds] = par;
        r.dark_ks[r.rounds] = (uint8_t)(nack ^ 5u);
        k.par = 0;
        if (++r.rounds >= KEYS_ROUNDS) {
            end(KEYS_DONE, NULL);
            return;
        }
    } else if (++k.par >= most) {
        end(KEYS_FAILED, T("no 4-bit answer: darkside does not work on this card"));
        return;
    }
    again(now, true);
}

static void try_step(void)
{
    r.good = iso_login(k.reader, r.target_slot, r.target_block, r.key, r.uid);
    if (r.good)
        keymem_add(r.key, r.uid);
    end(KEYS_DONE, NULL);
}

/* the login in clear with the known key */
static void login_step(uint32_t now)
{
    if (r.job == KJ_MAKER) {
        maker_login(now);
        return;
    }
    uint32_t nt = 0;
    iso_soft_t s = iso_soft_login(k.reader, &k.c, false, r.known_slot, r.known_block, k.key, r.uid, &nt);

    if (r.job == KJ_CHECK) {
        r.nt[0] = nt;
        r.nts = s != ISO_SOFT_SILENT;
        r.good = s == ISO_SOFT_OK;
        end(KEYS_DONE, NULL);
        return;
    }
    if (s != ISO_SOFT_OK) {
        round_failed(now, s == ISO_SOFT_SILENT ? T("no number") : T("the known key was refused"));
        return;
    }
    r.sample[r.samples].first = nt;
    k.phase = r.job == KJ_STATIC && k.inside < r.samples ? PH_INSIDE : PH_ASK;
}

/* static nested: more logins inside with the known key */
static void inside_step(uint32_t now)
{
    uint32_t nt = 0;

    if (r.job == KJ_MAKER) {
        maker_clear(now);
        return;
    }
    if (iso_soft_login(k.reader, &k.c, true, r.known_slot, r.known_block, k.key, r.uid, &nt) != ISO_SOFT_OK) {
        round_failed(now, T("a login inside was refused"));
        return;
    }
    if (++k.inside >= r.samples)
        k.phase = PH_ASK;
}

static void calibrate(uint32_t now, uint32_t enc)
{
    uint32_t first = r.sample[0].first, nt = decrypt_nt(k.key, enc);
    int32_t d = prng_distance(prng_next(first, DIST_LEAST), nt, DIST_MOST - DIST_LEAST);

    if (d < 0) {
        round_failed(now, T("no distance found"));
        return;
    }
    uint32_t dist = (uint32_t)d + DIST_LEAST;
    k.in_a_row = 0;
    k.sum += dist;
    if (!r.measured || dist < r.low)
        r.low = (uint16_t)dist;
    if (!r.measured || dist > r.high)
        r.high = (uint16_t)dist;
    if (++r.measured >= CALIBRATE) {
        r.mid = (uint16_t)((k.sum + CALIBRATE / 2) / CALIBRATE);
        r.from = (uint16_t)(r.low - MARGIN < DIST_LEAST ? DIST_LEAST : r.low - MARGIN);
        r.to = (uint16_t)(r.high + MARGIN);
    }
    again(now, false);
}

/* nested: the numbers of the window whose parity fits go to the PC; none, the round does not count */
static void collect(uint32_t now, uint32_t enc, uint8_t par)
{
    keys_sample_t *s = &r.sample[r.samples];
    uint32_t nt = prng_next(s->first, r.from), found = 0, hit = 0, off = ~0u;

    for (uint32_t d = r.from; d <= r.to; d++, nt = prng_next(nt, 1)) {
        uint32_t from_mid = d > r.mid ? d - r.mid : r.mid - d;
        if (parity_fits(nt, enc ^ nt, par)) {
            found++;
            if (from_mid < off) {
                off = from_mid;
                hit = nt;
            }
        }
    }
    if (!found) {
        round_failed(now, T("no number in the window fits"));
        return;
    }
    s->enc = enc;
    s->par = par;
    s->nt = hit;
    s->ks = enc ^ hit;
    s->fits = true;
    s->cands = (uint8_t)(found < 255 ? found : 255);
    k.in_a_row = 0;
    if (++r.samples >= KEYS_SAMPLES)
        end(KEYS_DONE, NULL);
    else
        again(now, false);
}

static void ask_step(uint32_t now)
{
    uint32_t enc;
    uint8_t par;

    if (r.job == KJ_MAKER) {
        maker_take(now);
        return;
    }
    bool calibrating = r.job == KJ_NESTED && r.measured < CALIBRATE;
    uint8_t block = calibrating ? r.known_block : r.target_block;
    uint8_t slot = calibrating ? r.known_slot : r.target_slot;

    if (!iso_soft_ask(k.reader, &k.c, slot, block, &enc, &par)) {
        round_failed(now, T("no answer to the login on the target"));
        return;
    }
    if (calibrating) {
        calibrate(now, enc);
        return;
    }
    if (r.job == KJ_NESTED) {
        collect(now, enc, par);
        return;
    }
    keys_sample_t *s = &r.sample[r.samples];
    s->enc = enc;
    s->par = par;
    s->nt = prng_next(s->first, STATIC_STEP * (r.samples + 1u)); /* the last login is the (n + 1)th */
    s->ks = enc ^ s->nt;
    s->fits = parity_fits(s->nt, s->ks, par);
    k.tries = 0;
    if (++r.samples >= 2)
        end(KEYS_DONE, NULL);
    else
        again(now, false);
}

bool keys_job_step(uint32_t now)
{
    if (r.state != KEYS_RUNNING)
        return false;
    if (now - k.started >= (r.job == KJ_DARK ? KEYS_DARK_MS : KEYS_LIMIT_MS)) {
        end(KEYS_FAILED, T("time is up"));
        return false;
    }
    switch (k.phase) {
    case PH_OFF:
        if (now - k.t >= FM_OFF_MS) {
            fm_power(k.reader, true);
            k.t = now;
            k.phase = PH_BOOT;
        }
        break;
    case PH_BOOT:
        if (now - k.t >= FM_BOOT_MS) {
            fm_config(k.reader); /* field on */
            k.t = now;
            k.phase = PH_FIELD;
        }
        break;
    case PH_FIELD:
        if (now - k.t >= FM_FIELD_MS)
            k.phase = PH_SELECT;
        break;
    case PH_SELECT:
        if (!iso_reselect(k.reader, &k.id)) {
            k.refused = false; /* it may only have left: the same key again */
            if (++k.select_fails >= SELECT_FAILS)
                end(KEYS_FAILED, T("the card does not answer"));
            else
                again(now, true);
            break;
        }
        k.select_fails = 0;
        if (r.job == KJ_KIND || (r.job == KJ_DARK && r.kind != KIND_WEAK))
            kind_step(now);
        else if (r.job == KJ_DARK)
            dark_step(now);
        else if (r.job == KJ_TRY)
            try_step();
        else if (r.job == KJ_ANY)
            any_step(now);
        else
            k.phase = PH_LOGIN;
        break;
    case PH_LOGIN:
        login_step(now);
        break;
    case PH_INSIDE:
        inside_step(now);
        break;
    default:
        ask_step(now);
    }
    return r.state == KEYS_RUNNING;
}

static bool key_known(const card_t *c, uint32_t block, uint32_t slot, uint8_t key[6])
{
    uint32_t s = block < 128 ? block / 4 : 32 + (block - 128) / 16;

    if (!(c->found[s] >> slot & 1u))
        return false;
    memcpy(key, c->key[s][slot], 6);
    return true;
}

const char *keys_start(uint32_t now, keys_job_t job, uint32_t known_block, uint32_t known_slot,
                       uint32_t target_block, uint32_t target_slot, const uint8_t key[6])
{
    const card_t *c = memcard();

    if (keys_busy())
        return T("busy");
    if (c->kind != CARD_CLASSIC || c->id.uid_len < 4)
        return T("no Mifare Classic in memory: read one first");
    uint32_t last = mfc_types[c->type].last_block;
    if (known_block > last || target_block > last || known_slot > 1 || target_slot > 1)
        return T("no such block");
    uint8_t known[6] = {0};
    if ((job == KJ_CHECK || job == KJ_STATIC || job == KJ_NESTED) && !key_known(c, known_block, known_slot, known))
        return T("no key for that block in memory");
    if (!reading_keys(now)) /* the last result stays until here */
        return T("busy");
    memset(&r, 0, sizeof r);
    memset(&k, 0, sizeof k);
    memcpy(k.key, known, 6);
    r.job = (uint8_t)job;
    r.known_block = (uint8_t)known_block;
    r.known_slot = (uint8_t)known_slot;
    r.target_block = (uint8_t)target_block;
    r.target_slot = (uint8_t)target_slot;
    if (key)
        memcpy(r.key, key, 6);
    if (job == KJ_MAKER)
        r.sectors = mfc_types[c->type].sectors;
    memcpy(r.uid, c->id.uid + c->id.uid_len - 4, 4);
    k.id = c->id;
    k.reader = c->side < FM_READERS ? c->side : 0;
    r.state = KEYS_RUNNING;
    k.started = k.t = now;
    k.phase = PH_OFF;
    return NULL;
}

const char *keys_start_any(uint32_t now, uint32_t block, uint32_t slot, const uint8_t *keys, uint32_t n)
{
    if (!n || n > KEYS_LIST)
        return T("1 to 23 keys");
    const char *why = keys_start(now, KJ_ANY, 0, 0, block, slot, NULL);
    if (why)
        return why;
    memcpy(k.list, keys, 6 * n);
    k.count = (uint8_t)n;
    k.t = now - FM_OFF_MS; /* nothing to wait for: tries are a job each few keys */
    return NULL;
}

void keys_stop(void)
{
    if (keys_busy()) {
        end(KEYS_STOPPED, NULL);
        reading_stop(); /* fields off */
    }
}

bool keys_busy(void)
{
    if (r.state == KEYS_RUNNING && !reading_keys_on())
        end(KEYS_STOPPED, NULL);
    return r.state == KEYS_RUNNING;
}

const keys_result_t *keys_result(void)
{
    keys_busy();
    return &r;
}
