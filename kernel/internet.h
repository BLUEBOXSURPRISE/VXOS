#ifndef OPENOS_INTERNET_H
#define OPENOS_INTERNET_H

#include <stdint.h>
#include "term.h"

// The Internet app (VXOS 2.2): a real browser window. Back / forward /
// reload / home, one address bar that searches or opens addresses, a
// quick bar (News, Updates, Comments, Ideas + your bookmarks), and pages
// laid out by web.c. Real websites (HTTPS too) come through the VXOS
// server's /fetch, which tidies them for VXOS.

void internet_open(struct console *con);
void internet_close(struct console *con);
void internet_repaint(struct console *con, uint32_t x, uint32_t y,
                      uint32_t w, uint32_t h);
void internet_input(struct console *con, char c);
void internet_pointer(struct console *con, int mx, int my, int left);
void internet_wheel(struct console *con, int dz);
int  internet_wants_esc(struct console *con);

#endif
