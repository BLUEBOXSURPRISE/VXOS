#ifndef VXOS_TOAST_H
#define VXOS_TOAST_H

#include <stdint.h>

// A little notification above the clock that fades out by itself.
void toast_show(const char *msg);
void toast_paint(void);                  // part of the desktop scene
int  toast_expired(void);                // 1 once when it should go away
void toast_bounds(int32_t *x, int32_t *y, int32_t *w, int32_t *h);

#endif
