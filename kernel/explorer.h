#ifndef VXOS_EXPLORER_H
#define VXOS_EXPLORER_H

#include <stdint.h>
#include "term.h"

// The File Explorer app (VXOS 2.2): a pixel app that draws its whole
// window body. app_set_arg("/some/folder") before opening starts it there.

void explorer_open(struct console *con);
void explorer_close(struct console *con);
void explorer_repaint(struct console *con, uint32_t x, uint32_t y,
                      uint32_t w, uint32_t h);
void explorer_input(struct console *con, char c);
void explorer_pointer(struct console *con, int mx, int my, int left);
void explorer_wheel(struct console *con, int dz);
int  explorer_wants_esc(struct console *con);
int  explorer_context(struct console *con, int mx, int my,
                      const char *const **items);
void explorer_context_pick(struct console *con, int idx);

#endif
