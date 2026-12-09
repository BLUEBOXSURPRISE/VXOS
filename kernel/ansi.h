#ifndef VXOS_ANSI_H
#define VXOS_ANSI_H

#include "term.h"

// Program output goes through here: the VT100 / xterm escape codes that
// Linux programs print (cursor moves, erasing, colours, scroll regions,
// the full-screen "alternate screen") are turned into console moves, and
// UTF-8 is turned into what the VXOS font can show.

void ansi_feed(struct console *con, const char *s, uint64_t n);
void ansi_reset(struct console *con);    // a program ended: plain text again

// answers to a program's terminal questions (cursor position, colours...)
// arrive as if typed: proc.c points this at the window's input
extern void (*ansi_reply)(struct console *con, const char *s, int n);

#endif
