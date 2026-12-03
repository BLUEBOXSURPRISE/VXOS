#ifndef VXOS_LOGO_H
#define VXOS_LOGO_H

#include <stdint.h>

// The TaskBoard logo: a rounded dark board with three columns of coloured
// task cards (a kanban board). Drawn from shapes, so it scales to any size:
// 18px on the Start button, 32px in the Start menu, 160px on the boot screen.
void logo_draw(uint32_t x, uint32_t y, uint32_t size);

#endif
