/* SPDX-License-Identifier: MIT */
#include "cmd_keys.h"

#include <stdio.h>
#include <string.h>

#include "app.h"
#include "cmd_int.h"
#include "crypto1.h"
#include "keyfind.h"
#include "keylist.h"
#include "keymem.h"
#include "settings.h"
#include "mfc.h"
#include "plat.h"
#include "text.h"

#define WORDS 6u
#define USAGE "keys [kind|check <block> <a|b>|try <block> <a|b> <key>|any <block> <a|b> <keys>|" \
              "static|nested <block> <a|b> <block> <a|b>|darkside <block> <a|b>|maker|stop|memory|forget ok]"

TEXTS static const char states[][TEXT_ROW(8)] = {"idle", "running", "done", "failed", "stopped"};
TEXTS static const char jobs[][TEXT_ROW(9)] = {"kind", "check", "try", "static", "nested", "any", "maker", "darkside"};
TEXTS static const char kinds[][TEXT_ROW(8)] = {"unknown", "static", "weak", "hard"};

static bool slot(const char *s, uint32_t *out)
{
    if (!s || s[1] || (*s != 'a' && *s != 'A' && *s != 'b' && *s != 'B'))
        return false;
    *out = *s == 'b' || *s == 'B';
    return true;
}

static void bits4(char out[5], uint8_t v)
{
    for (uint32_t i = 0; i < 4; i++)
        out[i] = (char)('0' + (v >> i & 1u));
    out[4] = 0;
}

/* "maker <sector> <a|b> nt enc err": nt in clear, enc and its parity error bits */
static void maker_status(const keys_result_t *r, void (*print)(const char *))
{
    char s[80], key[13], err[5];

    card_hex(key, mfc_maker_keys[r->maker < MFC_MAKER_KEYS ? r->maker : 0], 6, 0);
    ok_snprintf(s, sizeof s, T("backdoor %s"), key);
    print(s);
    if (r->chip) {
        ok_snprintf(s, sizeof s, T("chip %s"), mfc_chip_names[r->chip]);
        print(s);
    }
    for (uint32_t i = 0; i < 2u * r->sectors; i++) {
        if (!(r->have[i / 8] >> (i % 8) & 1))
            continue;
        bits4(err, r->err[i]);
        ok_snprintf(s, sizeof s, T("maker %lu %c nt %08lX enc %08lX err %s"), (unsigned long)(i / 2), i % 2 ? 'b' : 'a',
                 (unsigned long)r->clear[i], (unsigned long)r->inside[i], err);
        print(s);
    }
    ok_snprintf(s, sizeof s, T("samples %u of %u"), r->samples, 2u * r->sectors);
    print(s);
    ok_snprintf(s, sizeof s, T("fails %u"), r->fails);
    print(s);
}

/* "darkside nt par ks": the form of nonce2key, docs/spec/attacks.md section 11 */
static void dark_status(const keys_result_t *r, void (*print)(const char *))
{
    char s[80], par[2 * KEYS_ROUNDS + 1], ks[2 * KEYS_ROUNDS + 1], sent[17];

    ok_snprintf(s, sizeof s, T("target %u %c"), r->target_block, r->target_slot ? 'B' : 'A');
    print(s);
    ok_snprintf(s, sizeof s, T("rounds %u of %u"), r->rounds, KEYS_ROUNDS);
    print(s);
    if (r->state == KEYS_DONE) {
        card_hex(par, r->dark_par, KEYS_ROUNDS, 0);
        card_hex(ks, r->dark_ks, KEYS_ROUNDS, 0);
        card_hex(sent, r->sent, 8, 0);
        ok_snprintf(s, sizeof s, T("darkside nt %08lX par %s ks %s sent %s"), (unsigned long)r->dark_nt, par, ks, sent);
        print(s);
    }
    ok_snprintf(s, sizeof s, T("fails %u"), r->fails);
    print(s);
}

static void status(void (*print)(const char *))
{
    const keys_result_t *r = keys_result();
    char s[120];

    ok_snprintf(s, sizeof s, T("state %s"), states[r->state]);
    print(s);
    if (r->state == KEYS_IDLE)
        return;
    ok_snprintf(s, sizeof s, T("job %s"), jobs[r->job]);
    print(s);
    ok_snprintf(s, sizeof s, T("uid %02X%02X%02X%02X"), r->uid[0], r->uid[1], r->uid[2], r->uid[3]);
    print(s);
    if (r->state == KEYS_FAILED) {
        ok_snprintf(s, sizeof s, T("why %s"), r->why);
        print(s);
    }
    if (r->job == KJ_KIND || r->job == KJ_CHECK) {
        for (uint32_t i = 0; i < r->nts; i++) {
            ok_snprintf(s, sizeof s, "nt %08lX%s", (unsigned long)r->nt[i], prng_valid(r->nt[i]) ? "" : T(" off"));
            print(s);
        }
    }
    if (r->job == KJ_DARK) {
        ok_snprintf(s, sizeof s, T("kind %s"), kinds[r->kind]);
        print(s);
        dark_status(r, print);
        return;
    }
    if (r->state != KEYS_DONE && r->job != KJ_STATIC && r->job != KJ_NESTED)
        return;
    switch (r->job) {
    case KJ_MAKER:
        maker_status(r, print);
        return;
    case KJ_ANY:
        if (r->good) {
            char key[13];
            card_hex(key, r->key, 6, 0);
            ok_snprintf(s, sizeof s, T("any good %s"), key);
        } else {
            ok_snprintf(s, sizeof s, T("any none"));
        }
        print(s);
        ok_snprintf(s, sizeof s, T("tried %u"), r->tried + r->good);
        print(s);
        return;
    case KJ_KIND:
        ok_snprintf(s, sizeof s, T("kind %s"), kinds[r->kind]);
        print(s);
        return;
    case KJ_CHECK:
    case KJ_TRY:
        ok_snprintf(s, sizeof s, "%s %s", jobs[r->job], r->good ? T("good") : T("refused"));
        print(s);
        return;
    default:
        break;
    }
    ok_snprintf(s, sizeof s, T("known %u %c"), r->known_block, r->known_slot ? 'B' : 'A');
    print(s);
    ok_snprintf(s, sizeof s, T("target %u %c"), r->target_block, r->target_slot ? 'B' : 'A');
    print(s);
    if (r->job == KJ_NESTED && r->measured) {
        ok_snprintf(s, sizeof s, T("distances %u %u mid %u from %u, window %u %u"), r->low, r->high, r->mid, r->measured,
                 r->from, r->to);
        print(s);
    }
    for (uint32_t i = 0; i < r->samples; i++) {
        const keys_sample_t *m = &r->sample[i];
        uint8_t err = 0;
        char par[5], errs[5];
        for (uint32_t b = 0; b < 4; b++)
            err |= (uint8_t)(((m->par >> b) ^ odd_parity8((uint8_t)(m->enc >> (24 - 8 * b)))) & 1u) << b;
        bits4(par, m->par);
        bits4(errs, err);
        int n = ok_snprintf(s, sizeof s, T("sample %lu first %08lX enc %08lX par %s err %s nt %08lX ks %08lX fits %s"),
                         (unsigned long)i, (unsigned long)m->first, (unsigned long)m->enc, par, errs,
                         (unsigned long)m->nt, (unsigned long)m->ks, m->fits ? T("yes") : "no");
        if (r->job == KJ_NESTED)
            ok_snprintf(s + n, sizeof s - (size_t)n, T(" cands %u"), m->cands);
        print(s);
    }
    ok_snprintf(s, sizeof s, T("fails %u"), r->fails);
    print(s);
}

static const char *start(char *word[], uint32_t n)
{
    uint32_t kb = 0, ks = 0, tb = 0, ts = 0;
    uint8_t key[6];
    const char *w = word[1];

    if (app_busy())
        return T("busy");

    if (!strcmp(w, "kind"))
        return n == 2 ? keys_start(plat_millis(), KJ_KIND, 0, 0, 0, 0, NULL) : USAGE;
    if (!strcmp(w, "check"))
        return n == 4 && cmd_number(word[2], 255, &kb) && slot(word[3], &ks)
                   ? keys_start(plat_millis(), KJ_CHECK, kb, ks, kb, ks, NULL) : USAGE;
    if (!strcmp(w, "try"))
        return n == 5 && cmd_number(word[2], 255, &tb) && slot(word[3], &ts) && cmd_hex(word[4], key, 6, 6)
                   ? keys_start(plat_millis(), KJ_TRY, 0, 0, tb, ts, key) : USAGE;
    if (!strcmp(w, "maker"))
        return n == 2 ? keys_start(plat_millis(), KJ_MAKER, 0, 0, 0, 0, NULL) : USAGE;
    if (!strcmp(w, "any")) {
        uint8_t list[KEYS_LIST][6];
        size_t len = n == 5 ? strlen(word[4]) : 0;
        if (n != 5 || !cmd_number(word[2], 255, &tb) || !slot(word[3], &ts) || !len || len % 12 || len > 12 * KEYS_LIST)
            return USAGE;
        for (uint32_t i = 0; i < len / 12; i++) {
            char one[13] = {0};
            memcpy(one, word[4] + 12 * i, 12);
            if (!cmd_hex(one, list[i], 6, 6))
                return USAGE;
        }
        return keys_start_any(plat_millis(), tb, ts, list[0], (uint32_t)len / 12);
    }
    if (!strcmp(w, "darkside"))
        return n == 4 && cmd_number(word[2], 255, &tb) && slot(word[3], &ts)
                   ? keys_start(plat_millis(), KJ_DARK, 0, 0, tb, ts, NULL) : USAGE;
    bool st = !strcmp(w, "static");
    if (!st && strcmp(w, "nested") != 0)
        return USAGE;
    if (n != 6 || !cmd_number(word[2], 255, &kb) || !slot(word[3], &ks) || !cmd_number(word[4], 255, &tb) || !slot(word[5], &ts))
        return USAGE;
    return keys_start(plat_millis(), st ? KJ_STATIC : KJ_NESTED, kb, ks, tb, ts, NULL);
}

/* the user's keys, docs/KEYS.md */
static void list(void (*print)(const char *))
{
    const keylist_info_t *k = keylist_info();
    char s[80];

    ok_snprintf(s, sizeof s, T("files %u"), (unsigned)k->files);
    print(s);
    ok_snprintf(s, sizeof s, T("keys %u of %u"), (unsigned)(k->count - k->memory), (unsigned)KEYLIST_MOST);
    print(s);
    ok_snprintf(s, sizeof s, T("bad lines %lu"), (unsigned long)k->bad);
    print(s);
    ok_snprintf(s, sizeof s, T("duplicates %lu"), (unsigned long)k->dup);
    print(s);
    ok_snprintf(s, sizeof s, T("limit%s%s%s%s"), k->over ? "" : T(" none"), k->over & KEYLIST_OVER_KEYS ? T(" keys") : "",
             k->over & KEYLIST_OVER_FILES ? T(" files") : "", k->over & KEYLIST_OVER_SIZE ? T(" size") : "");
    print(s);
    print(keylist_stale() ? T("drive not looked at yet") : keylist_error() ? keylist_error() : T("up to date"));
}

#define MEMORY_LINES 10u

static void memory(void (*print)(const char *))
{
    uint32_t n = keylist_info()->memory;
    char s[80];
    uint8_t key[6];

    print(settings_get(SET_KEYMEM) ? T("memory on") : T("memory off"));
    ok_snprintf(s, sizeof s, T("keys %u of %u"), (unsigned)n, (unsigned)KEYMEM_MOST);
    print(s);
    for (uint32_t i = 0; i < n && i < MEMORY_LINES && keylist_key(i, key); i++) {
        card_hex(s, key, 6, 0);
        print(s);
    }
    if (keymem_error())
        print(keymem_error());
    else if (keymem_forgetting())
        print(T("being forgotten"));
    else if (keylist_stale())
        print(T("drive not looked at yet"));
    else if (keymem_writing() || keymem_pending())
        print(T("new keys not written yet"));
    else
        print(keylist_error() ? keylist_error() : T("up to date"));
}

bool cmd_keys(char *line, void (*print)(const char *), const char **why, bool *changed)
{
    char *word[WORDS + 1] = {0};

    if (strncmp(line, "keys", 4) != 0 || (line[4] && line[4] != ' ' && line[4] != '\t'))
        return false;
    *why = NULL;
    *changed = false;
    uint32_t n = cmd_words(line, word, WORDS + 1); /* cut up in place: the line is ours */
    if (n > WORDS) {
        *why = T("too many words");
        return true;
    }
    if (n == 1) {
        status(print);
        return true;
    }
    if (!strcmp(word[1], "list") && n == 2) {
        list(print);
        return true;
    }
    if (!strcmp(word[1], "memory") && n == 2) {
        memory(print);
        return true;
    }
    if (!strcmp(word[1], "forget")) {
        *why = n == 3 && !strcmp(word[2], "ok") ? keymem_forget() : T("needs ok: it forgets");
        *changed = !*why;
        return true;
    }
    if (!strcmp(word[1], "stop") && n == 2)
        keys_stop();
    else
        *why = start(word, n);
    *changed = !*why;
    return true;
}
