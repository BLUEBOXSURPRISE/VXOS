#ifndef VXOS_TASKBAR_H
#define VXOS_TASKBAR_H

#include <stdint.h>

// The VXOS taskbar along the bottom: the Start button (TaskBoard logo),
// one button per open window, and the wall clock.

#define TASKBAR_H 48

#define TB_NOTHING 0
#define TB_START   1                  // the Start button was pressed
#define TB_WINDOW  2                  // a window button was handled

void taskbar_paint(int start_open);
int  taskbar_click(int mx, int my);   // TB_* (window clicks act on the wm)
int  taskbar_clock_changed(void);     // minute rolled over since last paint

#endif
