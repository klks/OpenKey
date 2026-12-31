/* SPDX-License-Identifier: MIT */
/* What step 1 came to, and the lines and the question that say it. */
#include "write_mf.h"

#include <stdio.h>
#include <string.h>

#include "blank.h"
#include "iso14443a.h"
#include "mfc.h"
#include "settings.h"
#include "text.h"
#include "write_int.h"
#include "write_lfx.h"

/* ---- what step 1 came to ---- */

static uint32_t uid_len_of_memory(void)
{
    return mem()->id.uid_len == 7 ? 7 : 4;
}

/* the UID the copy would have: block 0, or the card's if that is unknown */
const uint8_t *wm_memory_uid(void)
{
    return planned(0) ? data_of(0) : mem()->id.uid;
}

bool wm_same_uid(void)
{
    return wm.id.uid_len == uid_len_of_memory() && !memcmp(wm.id.uid, wm_memory_uid(), wm.id.uid_len);
}

static bool bad_check_byte(void)
{
    const uint8_t *d = data_of(0);

    if (!planned(0))
        return false;
    if (uid_len_of_memory() == 7) /* no check byte: the UID has to be the card's */
        return memcmp(d, mem()->id.uid, 7) != 0;
    return (uint8_t)(d[0] ^ d[1] ^ d[2] ^ d[3]) != d[4];
}

/* why block 0 stays, apart from the blank refusing it */
uint32_t wm_block0_stays(void)
{
    if (!planned(0))
        return STAY_UNKNOWN;
    if (wm.id.uid_len != uid_len_of_memory())
        return STAY_LENGTH;
    if (uid_len_of_memory() == 7 && !blank_table[wm.kind].uid7)
        return STAY_SEVEN;
    /* a USCUID whose settings take the UID from elsewhere */
    uint32_t w = wm.w40 ? 0 : 1;
    if (wm.kind == BLANK_USCUID && wm.cfg[w] == CFG_BYTES && wm.id.uid_len == 4 &&
        (wm.config[w][9] == 0x69 || wm.config[w][9] == 0x87))
        return STAY_SETTINGS;
    if (wm.gen1a)
        return STAY_NOT;
    if (wm_data_slot(0, 0, true) < 0 && !wm_can_unlock(0))
        return STAY_ACCESS;
    for (uint32_t s = 0; s < wm.sectors; s++) {
        /* a sector that only the present UID's key opens has to get its trailer first */
        if (target(s) && wm_uid_bound(s) && !planned(trailer_of(s)))
            return STAY_BOUND;
    }
    return STAY_NOT;
}

/* is block 0 to be written? A Gen1a: whenever it differs. Others: only for the UID. */
bool wm_block0_wanted(void)
{
    bool differs = !bit(wm.equal, 0) && (wm.gen1a || !wm_same_uid());

    /* an M1-7B: the UID is apart from block 0 */
    differs |= wm.kind == BLANK_M17B && !wm_same_uid();
    return planned(0) && differs && wm_block0_stays() == STAY_NOT;
}

static bool sector_has_work(uint32_t s)
{
    for (uint32_t b = first_of(s); b <= trailer_of(s); b++) {
        if (planned(b) && b && !bit(wm.equal, b))
            return true;
    }
    return false;
}

bool wm_sector_opens(uint32_t s)
{
    return wm.gen1a || ((wm_has_key(s, 0) || wm_has_key(s, 1)) && (wm.flag[s] & F_ACCESS));
}

static bool bad_access(uint32_t s)
{
    uint8_t c[4];

    return planned(trailer_of(s)) && !mfc_access(data_of(trailer_of(s)) + 6, c);
}

/* step 1 for a phone: a UID that goes once is too dear for a minute's use */
static bool uid_spent(void)
{
    return !wm_same_uid() && blank_table[wm.kind].uid == UID_ONCE;
}

/* it has the card's UID and something on it: step 1 would wipe the original */
static bool maybe_original(void)
{
    bool used = wm.holds_data;

    for (uint32_t s = 0; s < wm.sectors; s++)
        used |= (wm.flag[s] & F_DIFF) != 0;
    return wm_same_uid() && used;
}

static bool phone_forbidden(void)
{
    if (wr.phone == PHONE_CARD)
        return uid_spent() || maybe_original() || (!wm_same_uid() && wm_block0_stays() != STAY_NOT);
    for (uint32_t s = 0; wr.phone == PHONE_IMAGE && s < wm.sectors; s++) {
        if (!wm_sector_opens(s))
            return true;
    }
    /* bit 3 of the SAK says Classic 1K; a phone may add other bits */
    return wr.phone == PHONE_IMAGE && (!wm_same_uid() || !(wm.id.sak & 0x08));
}

/* a block that stays shut: the access bits forbid it, and they are not opened first */
static bool t_locked(uint32_t s)
{
    return (wm.flag[s] & F_LOCKED) || ((wm.flag[s] & F_SHUT) && !wm_unlocks(s));
}

bool wm_forbidden(void)
{
    if (phone_forbidden() || wm.smaller || bad_check_byte())
        return true;
    if (wr.uid_only && !wm_same_uid() && wm_block0_stays() != STAY_NOT) /* nothing else to write */
        return true;
    for (uint32_t s = 0; s < wm.sectors; s++) {
        if (target(s) && (bad_access(s) || t_locked(s) || (sector_has_work(s) && !wm_sector_opens(s))))
            return true;
    }
    return false;
}

static const char *type_name(void)
{
    return wm.smaller ? T("Smaller than the card") : mfc_types[wm_type()].name;
}

/* "3", "3, 5 to 7" of the sectors or blocks in the map */
void wm_ranges(const uint8_t *map, uint32_t n, char *to, size_t size, bool *several)
{
    size_t o = 0;
    uint32_t count = 0;

    to[0] = 0;
    for (uint32_t i = 0; i < n && o + 12 < size; i++) {
        if (!bit(map, i))
            continue;
        uint32_t k = i;
        while (k + 1 < n && bit(map, k + 1))
            k++;
        o += (size_t)ok_snprintf(to + o, size - o, k > i ? "%s%u to %u" : "%s%u", o ? ", " : "", (unsigned)i,
                              (unsigned)k);
        count += k - i + 1;
        i = k;
    }
    *several = count > 1;
}

typedef bool (*test_t)(uint32_t s);

static bool t_no_open(uint32_t s) { return sector_has_work(s) && !wm_sector_opens(s); }

static bool t_bad(uint32_t s) { return bad_access(s); }

static bool t_blind(uint32_t s) { return (wm.flag[s] & F_BLIND) && !wm_unlocks(s); }

/* read with the chip maker's key and no sector keys: the trailer is not made up */
static bool t_no_keys(uint32_t s) { return mfc_by_maker(mem(), s) && !planned(trailer_of(s)); }

static bool any_no_keys(void)
{
    for (uint32_t s = 0; s < wm.sectors; s++) {
        if (target(s) && t_no_keys(s))
            return true;
    }
    return false;
}

/* access bits that can never be changed again, and are not already so */
static bool t_final(uint32_t s)
{
    uint8_t c[4];

    if (wm_keep_access(s) || !planned(trailer_of(s)) || !mfc_access(data_of(trailer_of(s)) + 6, c) || bit(wm.equal, trailer_of(s)))
        return false;
    return !(c[3] == 1 || c[3] == 3 || c[3] == 5);
}

/* the card's trailer does not let its access bits be written again, or the lock would lose a block */
static bool t_no_lock(uint32_t s)
{
    uint8_t c[4];

    return planned(trailer_of(s)) && mfc_access(data_of(trailer_of(s)) + 6, c) &&
           ((c[3] != 1 && c[3] != 3 && c[3] != 5) || wm_lock_loses(s));
}

static bool t_lock(uint32_t s) { return wm_lock_data(s) && !t_no_lock(s); }

/* tail: begins with ":" or a space */
static void sector_line(write_line_t line, void *ctx, bool red, test_t test, const char *tail)
{
    uint8_t map[5] = {0};
    char list[48];
    bool several, any = false;

    for (uint32_t s = 0; s < wm.sectors; s++) {
        if (target(s) && test(s)) {
            set_bit(map, s, true);
            any = true;
        }
    }
    if (!any)
        return;
    wm_ranges(map, wm.sectors, list, sizeof list, &several);
    write_say(line, ctx, red, "%s %s%s", several ? T("Sectors") : T("Sector"), list, tail);
}

static void unknown_line(write_line_t line, void *ctx)
{
    uint8_t map[32] = {0};
    char list[48];
    bool several, any = false;
    uint32_t blocks = mfc_types[wm_type()].last_block + 1u;

    for (uint32_t b = 0; b < blocks; b++) {
        uint32_t s = sector_of(b);
        if (target(s) && !planned(b) && !(b == trailer_of(s) && t_no_keys(s))) {
            set_bit(map, b, true);
            any = true;
        }
    }
    if (!any)
        return;
    wm_ranges(map, blocks, list, sizeof list, &several);
    write_say(line, ctx, false, T("%s %s %s unknown and %s."), several ? T("Blocks") : T("Block"), list,
              several ? T("are") : "is", several ? T("stay as they are") : T("stays as it is"));
}

static void uid_stays_line(write_line_t line, void *ctx, uint32_t why, bool red)
{
    static const char *const text[] = {
        NULL,
        "The UID lengths differ: the UID stays.",
        "The UID stays: a sector would not open afterwards.",
        "The blank refused block 0.",
        NULL,
        "Block 0 is unknown: the UID stays.",
        "The blank's access bits keep its UID.",
        "No answer to block 0: the UID stays.",
        "No known way to set a 7-byte UID here.",
        "The blank's settings keep its UID."};

    if (why == STAY_LENGTH && uid_len_of_memory() == 7)
        write_say(line, ctx, red, T("This blank cannot take a 7-byte UID."));
    else if (why < sizeof text / sizeof text[0] && text[why])
        write_say(line, ctx, red, "%s", text[why]);
}

static uint32_t plan_count(uint32_t *data_only)
{
    uint32_t n = 0, blocks = mfc_types[wm_type()].last_block + 1u;

    *data_only = 0;
    for (uint32_t b = 0; b < blocks; b++) {
        if (target(sector_of(b)) && planned(b))
            n++;
    }
    *data_only = planned(0) && (wm_same_uid() || wm_block0_stays() != STAY_NOT);
    return n;
}

/* the access bits of the card would not let block 0 be written again */
static bool card_locks_uid(void)
{
    uint8_t c[4];

    if (!planned(trailer_of(0)) || !mfc_access(data_of(trailer_of(0)) + 6, c))
        return false;
    return !(c[0] == 0 || (c[3] > 2 && (c[0] == 3 || c[0] == 4 || c[0] == 6)));
}

static void key_b_lines(write_line_t line, void *ctx)
{
    uint8_t map[5] = {0};
    char list[48];
    bool several;

    for (uint32_t s = 0; s < wm.sectors; s++)
        set_bit(map, s, target(s) && wm_lock_shows_b(s));
    wm_ranges(map, wm.sectors, list, sizeof list, &several);
    if (!*list)
        return;
    write_say(line, ctx, false, T("Locking makes key B readable in %s %s;"), several ? T("sectors") : T("sector"), list);
    write_say(line, ctx, false, T("a reader that logs in with key B may refuse the copy."));
}

static void unlock_line(write_line_t line, void *ctx)
{
    uint8_t map[5] = {0};
    char list[48];
    bool several;

    for (uint32_t s = 0; s < wm.sectors; s++)
        set_bit(map, s, wm_unlocks(s));
    wm_ranges(map, wm.sectors, list, sizeof list, &several);
    if (*list)
        write_say(line, ctx, false, T("Lock is undone first: %s %s."), several ? T("sectors") : T("sector"), list);
}

/* can the UID be changed later, and what cannot be undone */
static void later_lines(write_line_t line, void *ctx)
{
    uint32_t uid = blank_table[wm.kind].uid;
    bool written = wm_block0_wanted() && !wm_same_uid(), locks = !wm.gen1a && card_locks_uid();
    bool final = false;

    if (wm_forbidden()) /* nothing will be written */
        return;
    unlock_line(line, ctx);
    for (uint32_t s = 0; !wm.gen1a && s < wm.sectors; s++)
        final |= target(s) && t_final(s);
    if (wm_lock_due()) {
        write_say(line, ctx, false, T("M+ lock: block 0 read only."));
        sector_line(line, ctx, false, t_lock, T(" read only too."));
        if (!wr.uid_only)
            sector_line(line, ctx, false, t_no_lock, T(" cannot be locked."));
        key_b_lines(line, ctx);
        write_say(line, ctx, false, T("Locked blocks cannot be written."));
        write_say(line, ctx, false, T("Only their keys can unlock them."));
        return;
    }
    if (wm_lock_set())
        write_say(line, ctx, false, T("M+ lock: not set, not a full copy."));
    if (written && uid == UID_ONCE) {
        write_say(line, ctx, false, T("The UID can be set once only."));
        write_say(line, ctx, false, T("Setting it cannot be undone."));
    } else if (written && uid == UID_UNKNOWN) {
        write_say(line, ctx, false, T("May take a new UID only once."));
        write_say(line, ctx, false, T("Writing it cannot be undone."));
    } else if (uid == UID_AGAIN && (written || wm_same_uid())) {
        write_say(line, ctx, false, locks ? T("The card's access bits will block the UID.") : T("The UID can be changed again."));
    } else if (wm_same_uid()) {
        write_say(line, ctx, false, T("The UID is not written."));
    }
    if (wm_keep_access(0) && planned(trailer_of(0)))
        write_say(line, ctx, false, T("Sector 0 keeps its access bits."));
    if (!final && !(written && uid != UID_AGAIN))
        write_say(line, ctx, false, T("Nothing gets locked or sealed."));
}

/* of a CPU or SM7 card: the UID and nothing else */
static void uid_only_lines(write_line_t line, void *ctx)
{
    write_say(line, ctx, false, T("Only the UID is copied; the CPU part cannot be copied."));
    if (wm_same_uid())
        write_say(line, ctx, false, T("Is this the original?"));
    else
        uid_stays_line(line, ctx, wm_block0_stays(), true);
    later_lines(line, ctx);
}

static void mifare_lines(write_line_t line, void *ctx)
{
    char uid[3 * ISO_UID_MAX + 1];
    uint32_t stays, blocks = mfc_types[wm_type()].last_block + 1u;

    card_hex(uid, wm.id.uid, wm.id.uid_len, ' ');
    write_say(line, ctx, false, T("Mifare %s, %s"), wr.uid_only ? T("blank") : type_name(), card_side_name(wm.reader));
    write_say(line, ctx, false, "%s", blank_table[wm.kind].name);
    write_say(line, ctx, false, T("UID %s"), uid);
    if (wm.calc_line) {
        char key[13];
        card_hex(key, wm.calc[wm.calc_line - MFC_SOURCE_LINE], 6, 0);
        write_say(line, ctx, false, T("Key from UID: %s"), key);
    }
    if (wr.state != WRITE_READY)
        return;
    if (wr.uid_only) {
        uid_only_lines(line, ctx);
        return;
    }
    if (wm.smaller) {
        write_say(line, ctx, true, T("The blank is smaller than the card."));
        return;
    }
    write_say(line, ctx, false, wm.holds_data ? T("Its data will be replaced.") : T("Empty"));
    uint32_t data_only, n = plan_count(&data_only);
    if (data_only && !wm_same_uid())
        write_say(line, ctx, false, T("Data only, the UID stays"));
    else if (!wm_same_uid() && !wm.gen1a)
        write_say(line, ctx, false, T("UID and data"));
    else if (n == blocks)
        write_say(line, ctx, false, T("All %u blocks"), (unsigned)blocks);
    else
        write_say(line, ctx, false, T("%u of %u blocks"), (unsigned)n, (unsigned)blocks);
    if (bad_check_byte())
        write_say(line, ctx, true, uid_len_of_memory() == 7 ? T("UID and block 0 do not fit.") : T("UID and check byte in block 0 do not fit."));
    sector_line(line, ctx, true, t_no_open, T(" cannot be opened."));
    sector_line(line, ctx, true, t_bad, T(": access bits contradict themselves."));
    sector_line(line, ctx, true, t_locked, T(": the access bits forbid a block."));
    if (wm_same_uid())
        write_say(line, ctx, false, T("Is this the original?"));
    stays = wm_block0_stays();
    if (!wm_same_uid())
        uid_stays_line(line, ctx, stays, false);
    unknown_line(line, ctx);
    if (any_no_keys()) {
        sector_line(line, ctx, true, t_no_keys, T(": keys unknown."));
        write_say(line, ctx, true, T("The blank keeps its keys and access there."));
    }
    if (blank_table[wm.kind].keep17 && wm.sectors > 17)
        write_say(line, ctx, false, T("Sector 17 is not written."));
    if (!wm.gen1a)
        sector_line(line, ctx, false, t_final, T(" cannot be changed again afterwards."));
    sector_line(line, ctx, false, t_blind, T(" cannot be read back."));
    later_lines(line, ctx);
}

static void lock_lines(write_line_t line, void *ctx)
{
    char list[48];
    bool several;

    if (!wm.locking) {
        if (wm_lock_set())
            write_say(line, ctx, false, T("M+ lock: not set, not a full copy."));
        return;
    }
    if (wm.lock0)
        write_say(line, ctx, false, T("M+ lock: block 0 read only."));
    wm_ranges(wm.locked, wm.sectors, list, sizeof list, &several);
    if (*list)
        write_say(line, ctx, false, T("%s %s read only too."), several ? T("Sectors") : T("Sector"), list);
    wm_ranges(wm.unlocked, wm.sectors, list, sizeof list, &several);
    if (*list)
        write_say(line, ctx, true, T("%s %s not locked."), several ? T("Sectors") : T("Sector"), list);
}

static void seal_lines(write_line_t line, void *ctx)
{
    switch (wm.seal) {
    case SEALED_DONE:
        write_say(line, ctx, false, T("Sealed. It answers no wake-up."));
        write_say(line, ctx, false, T("%u of %u blocks read back equal."), wm.good, wm.total);
        break;
    case SEALED_DIFFERS:
        write_say(line, ctx, true, T("Sealed, but %u of %u blocks equal."), wm.good, wm.total);
        break;
    case SEALED_STILL:
        write_say(line, ctx, true, T("Not sealed: it still answers the wake-up."));
        break;
    case SEALED_UNCHECKED:
        write_say(line, ctx, true, T("The seal was sent, not checked."));
        break;
    default:
        if (wr.why)
            write_say(line, ctx, true, "%s", wr.why);
        break;
    }
}

static void result_lines(write_line_t line, void *ctx)
{
    char uid[3 * ISO_UID_MAX + 1];

    card_hex(uid, wm.id.uid, wm.id.uid_len, ' ');
    if (wm.sealing) {
        seal_lines(line, ctx);
        return;
    }
    if (wr.result == WRITE_COMPLETE && wr.uid_only) {
        write_say(line, ctx, false, T("UID copied."));
        write_say(line, ctx, false, T("The CPU part is not copied."));
    } else if (wr.result == WRITE_COMPLETE) {
        write_say(line, ctx, false, any_no_keys() ? T("Data copied, not the keys.") : T("Copy complete."));
        write_say(line, ctx, false, T("%u of %u blocks equal, same UID."), wm.good, wm.total);
    } else if (wr.result == WRITE_DATA_ONLY) {
        write_say(line, ctx, false, T("Data only."));
        write_say(line, ctx, false, T("The UID stays %s."), uid);
        write_say(line, ctx, false, T("%u of %u blocks equal."), wm.good, wm.total);
    } else {
        if (wm.refused_sector)
            write_say(line, ctx, true, T("Not finished: sector %u refused."), wm.refused);
        else
            write_say(line, ctx, true, "%s", wr.why ? wr.why : T("Not finished."));
        if (wm.compared && !wr.uid_only)
            write_say(line, ctx, false, T("%u of %u blocks equal. UID %s"), wm.good, wm.total, uid);
        if (write_cut_short())
            write_say(line, ctx, false, T("WRITE again to finish."));
    }
    if (wm.compared) {
        if (any_no_keys())
            write_say(line, ctx, true, T("Keys unknown: its reader may refuse this copy."));
        uid_stays_line(line, ctx, wm.stays, false);
        if (wm_keep_access(0) && planned(trailer_of(0)) && memcmp(data_of(trailer_of(0)) + 6, wm.acc[0], 3))
            write_say(line, ctx, false, T("Sector 0 keeps its access bits."));
        if (wm.anew == ANEW_SEEN && mem()->id.sak && mem()->id.sak != wm.id.sak)
            write_say(line, ctx, false, T("SAK is %02X, not %02X."), wm.id.sak, mem()->id.sak);
        if (wm.anew == ANEW_SEEN && mem()->id.atqa[0] && memcmp(mem()->id.atqa, wm.id.atqa, 2))
            write_say(line, ctx, false, T("ATQA is %02X%02X, not %02X%02X."), wm.id.atqa[1], wm.id.atqa[0],
                      mem()->id.atqa[1], mem()->id.atqa[0]);
    }
    lock_lines(line, ctx);
    if (write_seal_offered())
        write_say(line, ctx, false, T("Seal this blank? OK asks."));
}

void write_seal_question(char *to, size_t size)
{
    ok_snprintf(to, size, T("Seal this blank?\n\nThis cannot be undone: the blank stops answering the wake-up for good "
                       "and its UID can't be changed again."));
}

/* ---- onto a phone or wristband, docs/PHONE.md ---- */

static void phone_ready_lines(write_line_t line, void *ctx)
{
    char uid[3 * ISO_UID_MAX + 1];

    card_hex(uid, wm.id.uid, wm.id.uid_len, ' ');
    if (wr.phone == PHONE_CARD) {
        write_say(line, ctx, false, "%s, %s", blank_table[wm.kind].name, card_side_name(wm.reader));
        write_say(line, ctx, false, T("UID %s"), uid);
        if (wm.smaller)
            write_say(line, ctx, true, T("The card is smaller than 1K."));
        else if (maybe_original())
            write_say(line, ctx, true, T("Same UID and not empty: it may be the original."));
        else if (uid_spent())
            write_say(line, ctx, true, T("Its UID goes only once: use another card."));
        else if (!wm_same_uid())
            uid_stays_line(line, ctx, wm_block0_stays(), true);
        sector_line(line, ctx, true, t_no_open, T(" cannot be opened."));
        sector_line(line, ctx, true, t_locked, T(": the access bits forbid a block."));
        if (!wm_forbidden()) {
            write_say(line, ctx, false, T("Will be wiped: the card's UID, factory keys, no data."));
            later_lines(line, ctx);
        }
        return;
    }
    write_say(line, ctx, false, T("Found on the %s"), card_side_name(wm.reader));
    write_say(line, ctx, false, T("UID %s, SAK %02X"), uid, wm.id.sak);
    if (!wm_same_uid()) {
        if (wm.id.uid[0] == 0x08)
            write_say(line, ctx, true, T("Random UID: no stored card is chosen on the phone."));
        else
            write_say(line, ctx, true, T("Another UID: choose the new card on the phone."));
        return;
    }
    if (!(wm.id.sak & 0x08)) {
        write_say(line, ctx, true, T("This is not a Classic 1K card."));
        return;
    }
    sector_line(line, ctx, true, t_no_open, T(" refused the keys."));
    sector_line(line, ctx, true, t_locked, T(": the access bits forbid a block."));
    if (wm_forbidden()) {
        write_say(line, ctx, false, T("Written before, or other content. Nothing was changed."));
        return;
    }
    write_say(line, ctx, false, T("63 blocks to write. Block 0 is the phone's own."));
    sector_line(line, ctx, false, t_final, T(" cannot be changed again afterwards."));
    write_say(line, ctx, false, T("Not known: whether a phone takes them all."));
}

/* why the look found nothing, in the phone's terms */
static const char *phone_why(void)
{
    if (wr.code == WHY_NO_BLANK)
        return wr.phone == PHONE_IMAGE ? T("No answer. Screen on? The new card set as standard card?") : T("No card found.");
    return wr.why ? wr.why : "";
}

static void phone_result_lines(write_line_t line, void *ctx)
{
    if (wr.result == WRITE_COMPLETE && wr.phone == PHONE_CARD) {
        write_say(line, ctx, false, T("The card is ready."));
        write_say(line, ctx, false, T("UID, factory keys and no data, read back."));
    } else if (wr.result == WRITE_COMPLETE) {
        write_say(line, ctx, false, T("Written."));
        write_say(line, ctx, false, T("%u of %u blocks read back equal."), wm.good, wm.total);
        write_say(line, ctx, false, T("Not known: whether the phone keeps it. Try it where the card works."));
    } else if (wr.result == WRITE_DATA_ONLY) {
        write_say(line, ctx, true, T("Not ready: this card's UID does not change."));
        write_say(line, ctx, false, T("Its data is wiped. Take another card."));
    } else {
        if (wm.refused_sector)
            write_say(line, ctx, true, T("Not finished: sector %u refused."), wm.refused);
        else
            write_say(line, ctx, true, "%s", wr.why ? wr.why : T("Not finished."));
        if (uid_first() && !wm.block0_sent)
            write_say(line, ctx, false, T("Nothing was written."));
        else if (wm.compared)
            write_say(line, ctx, false, T("%u of %u blocks equal."), wm.good, wm.total);
        if (write_cut_short())
            write_say(line, ctx, false, T("WRITE again to finish."));
    }
}

/* ---- mf magic ---- */

static void config_line(write_line_t line, void *ctx, uint32_t w)
{
    char s[3 * 16 + 1];
    const char *after = w ? "20" : "40";

    switch (wm.cfg[w]) {
    case CFG_BYTES:
        card_hex(s, wm.config[w], 16, ' ');
        write_say(line, ctx, false, T("config after %s: %s"), after, s);
        break;
    case CFG_SWAPPED:
        write_say(line, ctx, false, T("config after %s: ACK, waits to be written (PFUID)"), after);
        break;
    default:
        write_say(line, ctx, false, T("config after %s: %s"), after, wm.cfg[w] == CFG_REFUSED ? T("NAK") : T("no answer"));
        break;
    }
}

void write_magic_lines(write_line_t line, void *ctx)
{
    char s[3 * ISO_UID_MAX + 1];

    if (!wr.magic)
        return;
    if (wr.state != WRITE_DONE) {
        write_say(line, ctx, false, T("Stopped."));
        return;
    }
    if (wr.why) {
        write_say(line, ctx, false, "%s", wr.why);
        return;
    }
    card_hex(s, wm.id.uid, wm.id.uid_len, ' ');
    write_say(line, ctx, false, T("UID %s, SAK %02X, ATQA %02X%02X, %s"), s, wm.id.sak, wm.id.atqa[1], wm.id.atqa[0],
              card_side_name(wm.reader));
    write_say(line, ctx, false, "40 43: %s", wm.w40 == 1 ? T("both answered") : wm.w40 ? T("40 alone") : T("no answer"));
    if (wm.w40 == 1)
        config_line(line, ctx, 0);
    write_say(line, ctx, false, "20 23: %s", wm.w20 == 1 ? T("both answered") : wm.w20 ? T("20 alone") : T("no answer"));
    if (wm.w20 == 1)
        config_line(line, ctx, 1);
    if (wm.has80) {
        card_hex(s, wm.nt80, 4, ' ');
        write_say(line, ctx, false, "80 00: %s", s);
    } else {
        write_say(line, ctx, false, T("80 00: no answer"));
    }
    /* by these alone: no key is tried */
    write_say(line, ctx, false, "%s", blank_table[wm.kind].name);
}

void write_lines(write_line_t line, void *ctx)
{
    if (wr.erase || wr.magic)
        return;
    switch (wr.state) {
    case WRITE_LOOKING:
        write_say(line, ctx, false, wr.phone == PHONE_IMAGE ? T("Hold the phone to the unit.")
                                    : wr.lf || wr.nsc      ? T("Hold the blank to the back.")
                                                           : T("Hold the blank to the unit."));
        break;
    case WRITE_READY:
    case WRITE_ASKING:
        if (wr.lf)
            lfx_lines(line, ctx);
        else if (wr.nt)
            write_nt_lines(line, ctx);
        else if (wr.nsc)
            write_nsc_lines(line, ctx);
        else if (wr.phone)
            phone_ready_lines(line, ctx);
        else
            mifare_lines(line, ctx);
        break;
    case WRITE_WRITING:
        write_say(line, ctx, false, write_stopping() ? T("Stopping...")
                                    : wm.sealing && !wr.lf && !wr.nt && !wr.nsc ? T("Sealing. Leave the blank.")
                                    : wr.phone == PHONE_IMAGE ? T("Writing. Leave the phone.")
                                                              : T("Writing. Leave the blank."));
        if (wm.lost || (wr.nt && write_nt_lost()) || (wr.nsc && write_nsc_lost()))
            write_say(line, ctx, false, wr.phone == PHONE_IMAGE ? T("Hold the phone there again.") : T("Put the blank back."));
        break;
    case WRITE_DONE:
        if (wr.lf)
            lfx_finish_lines(line, ctx);
        else if (wr.result == WRITE_NONE)
            write_say(line, ctx, false, "%s", wr.phone ? phone_why() : wr.why ? wr.why : "");
        else if (wr.nt)
            write_nt_finish_lines(line, ctx);
        else if (wr.nsc)
            write_nsc_finish_lines(line, ctx);
        else if (wr.phone)
            phone_result_lines(line, ctx);
        else
            result_lines(line, ctx);
        break;
    default:
        break;
    }
}

void write_question(char *to, size_t size)
{
    char uid[3 * ISO_UID_MAX + 1];
    uint32_t u = wr.nt ? UID_ONCE : blank_table[wm.kind].uid; /* only a UL-5 asks */
    const char *then = u == UID_ONCE ? T("This blank takes it\nonly once.")
                       : u == UID_AGAIN && !card_locks_uid() ? T("It can be changed\nagain.")
                                                             : T("Some blanks take this\nonly once.");

    card_hex(uid, wr.nt ? mem()->id.uid : wm_memory_uid(), wr.nt ? mem()->id.uid_len : wm.id.uid_len, ' ');
    ok_snprintf(to, size, T("Change the UID to\n%s?\n\n%s"), uid, then);
}
