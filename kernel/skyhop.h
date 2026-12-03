#ifndef VXOS_SKYHOP_H
#define VXOS_SKYHOP_H

#include <stdint.h>
#include "term.h"

// SkyHop: VXOS's first game. A flap-through-the-gaps game: space, up or
// a click flaps; each pair of towers you get through is a point.

#define SKYHOP_W 400                   // play field in pixels
#define SKYHOP_H 480

void skyhop_open(struct console *con);
void skyhop_repaint(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void skyhop_input(char c);
void skyhop_pointer(int left);
void skyhop_tick(void);                // called every desktop loop pass

#endif
