/* SPDX-License-Identifier: MIT */
/* The K8678 of fake_rf.c: sessions and timed writes. */
#include "fake_rf_int.h"

static bool hts_hears(uint32_t khz)
{
    return khz == (fake_hts_khz ? fake_hts_khz : 125) || khz == fake_hts_also;
}

/* the model counts in periods of 8 us; elsewhere a bit is 0 or 1 by its length */
static void far_bits(uint32_t *on, uint32_t *off, uint32_t n, uint32_t khz, uint32_t breaks)
{
    for (uint32_t i = 0; khz != 125 && i < n; i++) {
        bool one_bit = (on[i] + off[i]) * khz > 23000u;
        off[i] = breaks * 8u;
        on[i] = (one_bit ? 28u : 20u) * 8u - off[i];
    }
}

/* its answer comes as much sooner as the carrier is faster; 26: the unit's own. fixed: not the
 * wait before it */
static void far_edges(uint16_t *e, uint32_t edges, uint32_t khz, bool fixed)
{
    uint32_t sum = 0, was = 0, base = 0, first = 0;

    for (uint32_t i = 0; khz != 125 && i < edges; i++) {
        sum += e[i] & ~LF_HIGH;
        uint32_t now = sum > 26u ? (sum - 26u) * 125u / khz + 26u : sum;
        if (!i) {
            base = now;
            first = fixed ? sum : now;
        }
        now = now - base + first;
        e[i] = (uint16_t)((now - was) | (e[i] & LF_HIGH));
        was = now;
    }
}

/* the edges of the first 2.9 ms are not there: how many are left */
static uint32_t blinded(uint16_t *e, uint32_t n)
{
    uint32_t sum = 0, kept = 0;

    for (uint32_t i = 0; i < n; i++) {
        sum += e[i] & ~LF_HIGH;
        if (sum < 2900u)
            continue;
        e[kept] = kept ? e[i] : (uint16_t)(sum | (e[i] & LF_HIGH));
        kept++;
    }
    return kept;
}

/* what has happened by now */
void hts_advance(void)
{
    while (hw.running && now_us() >= hw.due) {
        lf_frame_t f;
        lf_timing_t timing;
        uint32_t listen, on[LF_BITS_MAX], off[LF_BITS_MAX], n = 0, us = 0;

        if (hw.pending)
            hts_write_answer(hw.w, hw.e, hw.n);
        hw.pending = false;
        if (!hts_write_next(hw.w, &f, &listen)) {
            hw.running = hw.held = false;
            break;
        }
        hts_carrier_timing(hw.w->khz, HTS_BREAK, &timing);
        for (uint32_t i = 0; i < lf_segments(&f); i++)
            us += lf_segment_us(&f, &timing, i);
        for (uint32_t i = 1; i + 1 < lf_segments(&f); i += 2, n++) {
            on[n] = lf_segment_us(&f, &timing, i);
            off[n] = lf_segment_us(&f, &timing, i + 1);
        }
        if (fake_hts_hook)
            fake_hts_hook(fake_hts_frames);
        hw.data = fake_hts.writing != 0;
        bool prog = hw.data || fake_hts.asked_login; /* this answer comes after the programming time */
        far_bits(on, off, n, hw.w->khz, HTS_BREAK);
        fake_hts.at_us = 0;
        fake_hts.deaf_us = 0;
        hw.n = hw.restarted && hts_hears(hw.w->khz) ? hts_tag_frame(&fake_hts, on, off, n, hw.e, 256) : 0;
        far_edges(hw.e, hw.n, hw.w->khz, prog && fake_hts_fixed);
        if (fake_hts_poor == 1 || fake_hts_poor == hw.w->khz) {
            if (fake_hts_mangle && hw.w->step == HTW_UID && hw.n > 30)
                hw.e[hw.n / 2] += 300;
            else if (!fake_hts_mangle && hw.w->step != HTW_UID)
                hw.n = 0;
        }
        if (hw.w->step == HTW_LOGIN && fake_hts_nologin)
            hw.n = 0;
        if (hw.w->step == HTW_PASS && fake_hts_nopass)
            hw.n = 0;
        if (hw.w->step == HTW_PASS)
            blind_left = fake_hts_blind;
        else if (blind_left && hw.w->khz != 125 &&
                 (hw.w->step == HTW_PROOF || hw.w->step == HTW_OLD || hw.w->step == HTW_BACK)) {
            blind_left--;
            hw.n = blinded(hw.e, hw.n);
        }
        if (!hw.data && fake_hts.writing && fake_hts_nocmd)
            hw.n = 0;
        if (hw.data) {
            if (fake_hts_noack)
                hw.n = 0;
            noread_left = fake_hts_noread;
        } else if (hw.w->step == HTW_BACK && noread_left) {
            noread_left--;
            hw.n = 0;
        }
        if (!fake_hts.present && fake_tag.present) /* a tag that is not asked sends on */
            hw.n = t55_stream(hw.e, 256, listen);
        if (hw.w->step == HTW_UID && fake_hts_garble && hw.n > 30) {
            fake_hts_garble--;
            hw.e[hw.n / 2] += 100;
        }
        if (fake_hts_frames++ == fake_hts_lose)
            hw.n = 0;
        hw.pending = true;
        if (hw.data && fake_hts.present && listen < 5800u && fake_hts.programmed)
            violation("field left while programming");
        hw.due += us + listen;
    }
}

void plat_lf_hts_write(hts_write_t *w)
{
    hts_advance();
    if (hw.held)
        violation("a session under a session");
    if (chip[0].npd || chip[1].npd)
        violation("carrier on with a reader awake");
    if (lf.on || (lf.off_at && now_us() - lf.off_at < 19800))
        violation("no restart of the tag");
    memset(&hw, 0, sizeof hw);
    hw.w = w;
    hw.running = true;
    hw.held = w->write;
    hw.restarted = true;
    hw.due = now_us() + hts_carrier_wait(w->khz) * 1000u / w->khz;
    hts_tag_field(&fake_hts);
    lf.on = true;
    lf.khz = w->khz;
    fake_far_fields += w->khz > 134;
    lf.next_at = UINT64_MAX;
}

bool plat_lf_held(void)
{
    hts_advance();
    return hw.held;
}

/* the tag of the K8678 model as the decoders of a listening hear it */
void hts_as_card(void)
{
    uint64_t frame = (uint64_t)fake_hts.page[4] << 32 | fake_hts.page[5];
    uint8_t id[5] = {0};

    for (uint32_t i = 0; i < 10; i++)
        id[i / 2] = (uint8_t)(id[i / 2] << 4 | (frame >> (51 - 5 * i) & 0xFu));
    memset(&fake_tag, 0, sizeof fake_tag);
    fake_tag.present = fake_hts.present && !fake_hts_quiet;
    fake_tag.periods = 64;
    fake_tag.at125 = fake_tag.at175 = fake_tag.at250 = true; /* lf_125k.md section 4 */
    if (fake_hts_khz) {
        fake_tag.at125 = hts_hears(125);
        fake_tag.at175 = hts_hears(175);
        fake_tag.at250 = hts_hears(250);
        fake_tag.at300 = hts_hears(300);
        fake_tag.at375 = hts_hears(375);
        fake_tag.at500 = hts_hears(500);
        if (fake_hts_sends == 1) /* everywhere */
            fake_tag.at125 = fake_tag.at175 = fake_tag.at250 = fake_tag.at300 = fake_tag.at375 = fake_tag.at500 = true;
        fake_tag.at300 |= fake_hts_sends == 300;
        fake_tag.at375 |= fake_hts_sends == 375;
    }
    memcpy(fake_tag.id, id, sizeof id);
    if (em4100_frame(id) != frame)
        fake_tag.other = 2;
}

/* the frames are timed by hardware: the whole session at once, its time afterwards */
void plat_lf_hts(hts_run_t *r)
{
    const hts_opt_t *o = &r->opt;
    uint64_t on_at = now_us() + (o->warm ? HTS_WARM_US + HTS_GAP_US : 0); /* the carrier as it is now */
    uint64_t t = now_us() + (o->warm ? HTS_WARM_US + HTS_GAP_US : 0) + (o->none ? HTS_NONE_US : o->wait * 1000u / o->khz);
    lf_frame_t f;
    lf_timing_t timing;
    uint32_t listen;

    if (chip[0].npd || chip[1].npd)
        violation("carrier on with a reader awake");
    if (lf.on || (lf.off_at && now_us() - lf.off_at < 4800))
        violation("no restart of the field");
    fake_hts_sessions++;
    lf.on = true;
    lf.khz = o->khz;
    lf.next_at = UINT64_MAX;
    fake_pb3_low = !o->high;
    fake_pb4_high = o->load;
    hts_tag_field(&fake_hts);
    hts_carrier_timing(o->khz, o->breaks, &timing);
    if (o->none) { /* a tag that is not asked says nothing; one that always sends does */
        static uint16_t e[1024];
        hts_answer(r, e, fake_tag.present && fake_tag.t55 ? t55_stream(e, 1023, HTS_NONE_US) : 0);
    }
    while (hts_next(r, &f, &listen)) {
        bool prog = fake_hts.asked_login;
        static uint16_t e[1024];
        uint32_t on[LF_BITS_MAX], off[LF_BITS_MAX], n = 0;
        for (uint32_t i = 1; i + 1 < lf_segments(&f); i += 2, n++) {
            on[n] = lf_segment_us(&f, &timing, i);
            off[n] = lf_segment_us(&f, &timing, i + 1);
        }
        for (uint32_t i = 0; i < lf_segments(&f); i++)
            t += lf_segment_us(&f, &timing, i);
        fake_hts.at_us = (uint32_t)(t - on_at);
        far_bits(on, off, n, o->khz, o->breaks);
        uint32_t edges = fake_tag.present && fake_tag.t55 ? t55_stream(e, 1023, listen)
                                                          : hts_tag_frame(&fake_hts, on, off, n, e, 1023);
        t += listen;
        far_edges(e, edges, o->khz, prog && fake_hts_fixed);
        if (r->step == HTS_PASS && fake_hts_nopass)
            edges = 0;
        if (r->step == HTS_PASS)
            blind_left = fake_hts_blind;
        else if (r->step == HTS_PAGE && blind_left && o->khz != 125) {
            blind_left--;
            edges = blinded(e, edges);
        }
        hts_answer(r, e, edges);
    }
    lf.busy_until = fake_hts_stuck ? UINT64_MAX : t;
}

bool plat_lf_hts_busy(void)
{
    spend(20);
    hts_advance();
    return hw.running || (lf.on && now_us() < lf.busy_until);
}
