#ifndef OPENOS_WM_H
#define OPENOS_WM_H

#include <stdint.h>
#include "apps.h"

#define WM_MAX_WINDOWS 8

struct window {
    uint8_t used;
    uint8_t minimised;
    uint8_t maximised;
    uint32_t rx, ry, rw, rh;          // restore geometry while maximised
    enum app_id app;
    struct console *con;
    uint32_t x, y, w, h;
};

// repaint_rect: the desktop redraws everything inside one screen rect
// (wallpaper, icons, windows, taskbar) -- the wm only ever asks for the
// area that changed, so drags and focus changes stay cheap.
void wm_init(void (*repaint_rect)(int32_t x, int32_t y, int32_t w, int32_t h),
             uint32_t work_h);              // work_h = screen minus taskbar
int  wm_open(enum app_id app, uint32_t x, uint32_t y,
             uint32_t w, uint32_t h);       // 0 = ok, -1 = full
void wm_close_focused(void);
void wm_close_slot(int slot);               // BoardManager: End task
int  wm_any_open(void);
int  wm_focused_app(void);                  // -1 if none
void wm_paint_all(void);                    // bg already painted by desktop
void wm_key(char c);                        // ESC closes focused, else route
int  wm_mouse(int mx, int my, uint8_t buttons); // 1 = a window took it
int  wm_hit(int mx, int my);                // is a visible window here?
void wm_freeze(int frozen);
void wm_tick(void);
void wm_cycle(void);                        // alt+tab: next window up                         // animate the focused app                 // menus up: no live text drawing

// the taskbar: open windows in opening order
int  wm_enum(int *slots, enum app_id *apps, int *focused, int max);
int  wm_is_minimised(int slot);
void wm_taskbar_click(int slot);            // focus / minimise / restore

// 2.2: right-click menus inside windows, the mouse wheel, repaints
int  wm_context(int mx, int my, const char *const **items); // items, 0 = none
void wm_context_pick(int idx);              // the menu row picked
void wm_wheel(int mx, int my, int dz);      // + = scroll down
void wm_repaint_con(struct console *con);   // an app's whole window again
int  wm_body(struct console *con, uint32_t *x, uint32_t *y,
             uint32_t *w, uint32_t *h);     // where the app may draw
int  wm_is_focused(struct console *con);    // on top + allowed to draw

#endif
