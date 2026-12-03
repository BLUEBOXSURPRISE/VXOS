#ifndef VXOS_FILESAFE_H
#define VXOS_FILESAFE_H

#include "term.h"

void filesafe_open(struct console *con);
void filesafe_input(struct console *con, char c);
void filesafe_repaint(struct console *con);
int  filesafe_wants_esc(void);         // a password prompt is open

#endif
