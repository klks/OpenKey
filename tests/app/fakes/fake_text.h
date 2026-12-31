/* SPDX-License-Identifier: MIT */
/* The texts section on the PC: fake_text.c */
#ifndef FAKE_TEXT_H
#define FAKE_TEXT_H

#include "text.h"

extern bool fake_texts_need_pack; /* texts only with the pack's section, the flash not busy; else always */
extern bool fake_texts_target;    /* addresses from TEXT_BASE read the pack, as on the unit */

/* s readable: a moved text resolved into one of a few buffers used in turn */
const char *fake_text(const char *s);
#define TX(s) fake_text(s)

void fake_text_crash_quietly(void); /* no window for a crash the test wants */

#endif
