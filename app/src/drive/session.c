/* SPDX-License-Identifier: MIT */
#include "session.h"

#include "app.h"
#include "plat.h"
#include "update.h"

static struct {
    uint8_t who; /* session_t, still writing */
    bool hidden, told;
    uint32_t at; /* hidden since */
} s;

void session_init(void)
{
    s.who = 0;
    s.hidden = s.told = false;
}

bool session_quiet(void)
{
    return !plat_usb_power() || (app_pc_quiet(SESSION_QUIET_MS) && update_state() != UPDATE_RECEIVING);
}

void session_begin(session_t who, uint32_t now)
{
    s.who |= (uint8_t)who;
    s.hidden = true;
    s.told = false; /* once more, after this one's writes began */
    s.at = now;
}

void session_end(session_t who)
{
    s.who &= (uint8_t)~who;
}

void session_step(uint32_t now)
{
    if (s.hidden && !s.who && (!plat_usb_power() || (s.told && now - s.at >= SESSION_HIDE_MS)))
        s.hidden = false;
}

void session_show(void)
{
    if (!s.who)
        s.hidden = false;
}

bool session_hidden(void)
{
    return s.hidden;
}

void session_refused(void)
{
    if (s.hidden)
        s.told = true;
}
