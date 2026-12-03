#ifndef OPENOS_DESKTOP_H
#define OPENOS_DESKTOP_H

#include <stdint.h>

void desktop_run(void);
void desktop_repaint(void);   // redraw everything (e.g. new files on disk)
void desktop_repaint_rect(int32_t x, int32_t y, int32_t w, int32_t h);
void desktop_toast(const char *msg);   // a notification above the clock

#endif
