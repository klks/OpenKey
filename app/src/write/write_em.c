/* SPDX-License-Identifier: MIT */
/* Nothing is written before words 0 and 1 are those of step 1. A write is not answered for: words
 * 4 to 6 are read back. Words 6 and 5 go first, the setting last. docs/spec/em4305.md */
#include "write_em.h"

#include <string.h>

#include "em4305.h"
#include "lf_buffers.h"
#include "lf_edges.h"
#include "fm17580.h"
#include "plat.h"
#include "text.h"

#define GAP_MS    20u /* carrier off */
#define SETTLE_MS 100u
#define AFTER_MS  20u /* carrier after a frame */
#define PAUSE_MS  5u  /* after the end of an answer, as between reads */
#define SESSIONS  10u
#define BIT(w)    (1u << (w))
#define WORDS     (BIT(4) | BIT(5) | BIT(6))

typedef enum { W_OFF, W_SETTLE, W_WHO, W_LOGIN, W_LOGIN_SENT, W_WRITE, W_SENT, W_BACK } step_t;

static struct {
    step_t step;
    bool on, going, lost, wrote, blank;
    uint8_t round, at, sessions; /* round: which login is tried for the writes */
    uint8_t login;               /* step 1 needed this one */
    uint32_t t, lost_at;
    uint32_t id[2], config;      /* words 0, 1 and 4 of step 1 */
    uint32_t want[3], now[3];    /* words 4, 5, 6 */
} m;

/* in the reader's buffers (lf_buffers.h): begun again in each session */
static em4305_job_t *const job = &rd_lfm.em4305.job;

static void carrier(bool on, uint32_t now)
{
    if (on == m.on)
        return;
    if (on) {
        for (uint32_t r = 0; r < FM_READERS; r++)
            fm_power(r, false);
        plat_lf_on(125);
    } else {
        plat_lf_off();
        m.t = now;
    }
    m.on = on;
}

void write_em_abort(void)
{
    em4305_lock_close();
    if (m.on)
        plat_lf_off();
    m.on = false;
}

static void restart(uint32_t now)
{
    carrier(false, now);
    m.t = now;
    m.step = W_OFF;
}

void write_em_look(uint32_t now)
{
    memset(&m, 0, sizeof m);
    restart(now);
}

/* off, on, settled: true when the question may be asked */
static bool warm(uint32_t now)
{
    if (m.step == W_OFF) {
        if (now - m.t >= GAP_MS) {
            carrier(true, now);
            m.t = now;
            m.step = W_SETTLE;
        }
        return false;
    }
    lf_drain_all();
    return now - m.t >= SETTLE_MS;
}

int write_em_looked(uint32_t now)
{
    if (m.step != W_WHO) {
        if (warm(now)) {
            em4305_begin(job, BIT(1) | WORDS, true, 0, 0);
            m.step = W_WHO;
        }
        return 0;
    }
    if (!em4305_step(job, now))
        return 0;
    carrier(false, now);
    /* an EM4100 stream that happens to fit answers every question alike */
    if (!job->found || !(job->got & BIT(1)))
        return job->found || em4305_hint(job) ? 2 : -1;
    if (job->word[1] == job->word[0])
        return -1;
    m.login = job->login;
    m.id[0] = job->word[0];
    m.id[1] = job->word[1];
    m.config = job->got & BIT(4) ? job->word[4] : 0;
    m.blank = (job->got & WORDS) == WORDS && m.config == EM4305_CONFIG_FACTORY && !job->word[5] && !job->word[6];
    return 1;
}

uint32_t write_em_type(void)
{
    return em4305_type(m.id[0]);
}

uint32_t write_em_config(void)
{
    return m.config;
}

bool write_em_blank(void)
{
    return m.blank && write_em_type() == 9;
}

/* m.want holds words 4 to 6 */
static void go(uint32_t now)
{
    em4305_lock_open(m.want[0], m.want[1], m.want[2]);
    m.going = true;
    m.lost = m.wrote = false;
    m.round = m.sessions = 0;
    restart(now);
}

void write_em_go(uint32_t frame_high, uint32_t frame_low, uint32_t now)
{
    m.want[0] = EM4305_CONFIG_EM4100;
    em4305_em4100((uint64_t)frame_high << 32 | frame_low, &m.want[1], &m.want[2]);
    go(now);
}

void write_em_erase(uint32_t now)
{
    m.want[0] = EM4305_CONFIG_FACTORY;
    m.want[1] = m.want[2] = 0;
    go(now);
}

static int ended(write_result_t result, const char *why)
{
    write_end(result, why);
    return -1;
}

static int failed(const char *why)
{
    return ended(WRITE_UNFINISHED, why);
}

static int failed_for(write_why_t code)
{
    write_end_for(WRITE_UNFINISHED, code);
    return -1;
}

static bool all_right(void)
{
    return !memcmp(m.now, m.want, sizeof m.now);
}

static void take_words(void)
{
    for (uint32_t i = 0; i < 3; i++)
        m.now[i] = job->got & BIT(4 + i) ? job->word[4 + i] : ~m.want[i];
}

/* the next of words 6, 5, 4 that differs, or the read back */
static void next_write(void)
{
    while (m.at < 3 && m.now[2 - m.at] == m.want[2 - m.at])
        m.at++;
    if (m.at < 3) {
        m.step = W_WRITE;
    } else {
        em4305_begin(job, WORDS, false, 0, 0);
        m.step = W_BACK;
    }
}

/* words 0 and 1 have been asked */
static int who(uint32_t now)
{
    if (!job->found || !(job->got & BIT(1))) { /* it may come back */
        if (!m.lost) {
            m.lost = true;
            m.lost_at = now;
        }
        if (now - m.lost_at >= WRITE_REMOVED_MS)
            return failed_for(WHY_NF_TAKEN);
        restart(now);
        return 0;
    }
    if (job->word[0] != m.id[0] || job->word[1] != m.id[1]) {
        write_end_for(m.wrote ? WRITE_UNFINISHED : WRITE_NONE, m.wrote ? WHY_NF_NOT_LOOKED : WHY_NOT_LOOKED);
        return -1;
    }
    m.lost = false;
    m.t = now; /* the answer has just ended */
    take_words();
    if (all_right()) {
        carrier(false, now);
        return 1;
    }
    if (m.round >= EM4305_LOGINS)
        return failed_for(WHY_NF_REFUSED);
    if (++m.sessions > SESSIONS)
        return failed(T("Not finished: no steady answer."));
    m.at = 0;
    if (m.round)
        m.step = W_LOGIN;
    else
        next_write();
    return 0;
}

int write_em_step(uint32_t now)
{
    em4305_cmd_t c = {EM4305_LOGIN, 0, 0, EM4305_LEAD_US};

    /* a frame under way is not cut */
    if (wr.stop && m.step != W_SENT && m.step != W_LOGIN_SENT) {
        write_end_stopped();
        return -1;
    }
    switch (m.step) {
    case W_OFF:
    case W_SETTLE:
        if (warm(now)) {
            em4305_begin(job, BIT(1) | WORDS, true, m.login, 0);
            m.step = W_WHO;
        }
        break;
    case W_WHO:
        if (em4305_step(job, now))
            return who(now);
        break;
    case W_LOGIN:
        if (now - m.t < PAUSE_MS)
            break;
        c.data = em4305_passwords[m.round - 1u];
        if (!plat_lf_em4305(&c))
            return failed(T("Not finished."));
        m.t = now;
        m.step = W_LOGIN_SENT;
        break;
    case W_WRITE:
        if (now - m.t < PAUSE_MS)
            break;
        c.op = EM4305_WRITE;
        c.word = (uint8_t)(6 - m.at);
        c.data = m.want[2 - m.at];
        if (!plat_lf_em4305(&c))
            return failed(T("Not finished."));
        m.wrote = true;
        m.t = now;
        m.step = W_SENT;
        break;
    case W_LOGIN_SENT:
    case W_SENT:
        if (plat_lf_busy()) {
            m.t = now;
        } else if (now - m.t >= AFTER_MS) {
            if (m.step == W_SENT)
                m.at++;
            next_write();
        }
        break;
    default:
        if (!em4305_step(job, now))
            break;
        take_words();
        if (all_right()) {
            carrier(false, now);
            return 1;
        }
        if ((job->got & WORDS) == WORDS)
            m.round++;
        restart(now);
    }
    return 0;
}

bool write_em_sending(void)
{
    return m.step == W_SENT || m.step == W_LOGIN_SENT;
}

uint32_t write_em_percent(void)
{
    return 20u + m.round * 20u + (m.step >= W_WRITE ? 10u + m.at * 5u : 0u);
}
