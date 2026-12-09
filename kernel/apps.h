#ifndef OPENOS_APPS_H
#define OPENOS_APPS_H

#include "term.h"

enum app_id {
    APP_SHELL,
    APP_NOTEPAD,
    APP_FILES,
    APP_VIEWER,
    APP_RUNNER,
    APP_INTERNET,
    APP_PAINT,
    APP_SETTINGS,
    APP_MUSIC,
    APP_DOWNLOAD,
    APP_UPDATE,
    APP_CODE,
    APP_FILESAFE,
    APP_PCSAFE,
    APP_SKYHOP,
    APP_HOP3D,
    APP_BOARD,
    APP_COUNT
};

void app_open(enum app_id app, struct console *con);
void app_input(enum app_id app, struct console *con, char c);
void app_click(enum app_id app, struct console *con, int mx, int my, int dbl);
const char *app_name(enum app_id app);
uint32_t app_accent(enum app_id app);   // brand colour, 0x00RRGGBB
void app_set_arg(const char *arg);    // e.g. filename for APP_VIEWER/RUNNER
const char *app_get_arg(void);

// Pixel apps (Paint) render their own window body and want raw pointer
// events (press/drag/release) instead of text + clicks.
int  app_wants_pixels(enum app_id app);
void app_repaint_pixels(enum app_id app, struct console *con,
                        uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void app_pointer(enum app_id app, struct console *con,
                 int mx, int my, int left);
void app_after_paint(enum app_id app, struct console *con);
void app_tick(enum app_id app);         // focused window, every loop pass

// 2.2: pixel apps that reflow when resized, keep ESC for themselves,
// have right-click menus or scroll with the wheel (File Explorer)
int  app_pixel_resizable(enum app_id app);
int  app_wants_esc(enum app_id app, struct console *con);
int  app_context(enum app_id app, struct console *con, int mx, int my,
                 const char *const **items);    // menu rows, 0 = none
void app_context_pick(enum app_id app, struct console *con, int idx);
void app_wheel(enum app_id app, struct console *con, int mx, int my, int dz);
void app_close(enum app_id app, struct console *con);

// Open path (absolute) in the right app window: .js runs, anything text
// views. Returns 0 on success, -1 if no window/app matched it.
int  open_file_window(const char *path);

#endif
