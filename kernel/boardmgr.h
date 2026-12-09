#ifndef VXOS_BOARDMGR_H
#define VXOS_BOARDMGR_H

#include <stdint.h>
#include "term.h"

// BoardManager: the task manager (open apps + running programs, End task)
void boardmgr_open(struct console *con);
void boardmgr_close(struct console *con);
void boardmgr_repaint(struct console *con, uint32_t x, uint32_t y,
                      uint32_t w, uint32_t h);
void boardmgr_tick(void);
void boardmgr_input(struct console *con, char c);
void boardmgr_pointer(struct console *con, int mx, int my, int left);
void boardmgr_wheel(struct console *con, int dz);

#endif
