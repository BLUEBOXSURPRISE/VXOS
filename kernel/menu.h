#ifndef OPENOS_MENU_H
#define OPENOS_MENU_H

#include <stdint.h>
#include "apps.h"

// The VXOS Start menu: a panel that pops up above the Start button with
// the TaskBoard logo, every built-in app, then downloaded software
// (/apps/*.app manifests), and Restart at the foot. Single click or
// arrows + Enter launches; ESC or a click outside closes it. The desktop
// owns the input loop and does the launching.

#define MENU_NONE     0      // menu_pick/menu_selected results
#define MENU_APP      1      // -> menu_app()
#define MENU_TARGET   2      // -> menu_target() ("app:Code", "file:/x.js")
#define MENU_RESTART  3

void menu_init(uint32_t work_h);
void menu_show(void);
void menu_hide(void);
int  menu_open(void);
void menu_paint(void);
void menu_bounds(int32_t *x, int32_t *y, int32_t *w, int32_t *h);
int  menu_hit(int mx, int my);           // is the pointer over the panel?
void menu_hover(int mx, int my);         // highlight the row under the mouse
int  menu_pick(int mx, int my);          // MENU_* for a click
void menu_move(int delta);               // arrows: -1 up, +1 down
int  menu_selected(void);                // MENU_* for Enter
int  menu_type(char c);                  // type-to-search; 1 = list changed
enum app_id menu_app(void);
const char *menu_target(void);

#endif
