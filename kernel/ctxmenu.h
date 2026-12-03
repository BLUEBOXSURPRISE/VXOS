#ifndef VXOS_CTXMENU_H
#define VXOS_CTXMENU_H

#include <stdint.h>

// A right-click popup menu: a short list of items at the pointer. The
// desktop opens it and acts on the picked item's index.

#define CTX_MAX 8

void ctx_open(int x, int y, const char *const *items, int n);
void ctx_close(void);
int  ctx_up(void);
void ctx_paint(void);
void ctx_bounds(int32_t *x, int32_t *y, int32_t *w, int32_t *h);
int  ctx_hit(int mx, int my);
int  ctx_hover(int mx, int my);          // 1 = highlight changed
int  ctx_pick(int mx, int my);           // item index, -1 = none

#endif
