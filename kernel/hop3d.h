#ifndef VXOS_HOP3D_H
#define VXOS_HOP3D_H

#include <stdint.h>
#include "term.h"

// Hop 3D: the VXOS 3D test -- a small 3D platformer. Run and jump across
// floating platforms in the sky, grab the stars, reach the golden goal.
// W A S D / arrows move, Q E (or drag the mouse) turn, Space jumps.

#define HOP3D_W 800                     // window body: R3D_W x R3D_H at 2x
#define HOP3D_H 520

void hop3d_open(struct console *con);
void hop3d_close(void);
void hop3d_repaint(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void hop3d_input(char c);
void hop3d_pointer(int mx, int my, int left);
void hop3d_tick(void);

#endif
