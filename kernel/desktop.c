#include "desktop.h"
#include "gfx.h"
#include "font.h"
#include "mouse.h"
#include "kb.h"
#include "wm.h"
#include "apps.h"
#include "menu.h"
#include "icons.h"
#include "taskbar.h"
#include "shell.h"
#include "gpu.h"
#include "timer.h"
#include "portio.h"
#include "version.h"
#include "pcsafe.h"

// The VXOS desktop: a modernised classic desktop. Wallpaper with icons,
// floating windows (wm.c), the taskbar with Start + window buttons + clock
// (taskbar.c), and the Start menu (menu.c). Everything is drawn into the
// back buffer and only the rectangle that changed is repainted; one
// gfx_present per loop puts it on screen.

#define WALL_TOP      0x3B5BDB        // wallpaper gradient
#define WALL_BOTTOM   0x101A3A
#define WALL_MARK     0x2A3D7A        // the faint wordmark, bottom right
#define CLOCK_POLL_MS 1000

static uint32_t work_h;               // screen height minus the taskbar

static int name_eq(const char *a, const char *b)
{
    for (int i = 0; ; i++) {
        if (a[i] != b[i])
            return 0;
        if (!a[i])
            return 1;
    }
}

static void launch(enum app_id app)
{
    if (app == APP_INTERNET)
        app_set_arg("");
    wm_open(app, 0, 0, 0, 0);         // the wm picks size + cascade spot
}

// launch a downloaded-app target: "app:<Name>" opens that built-in app,
// "file:/path" opens the file in whatever app fits it
static int launch_target(const char *t)
{
    if (t[0] == 'a' && t[1] == 'p' && t[2] == 'p' && t[3] == ':') {
        for (int id = 0; id < APP_COUNT; id++)
            if (name_eq(app_name((enum app_id)id), t + 4)) {
                launch((enum app_id)id);
                return 1;
            }
        return 0;
    }
    if (t[0] == 'f' && t[1] == 'i' && t[2] == 'l' && t[3] == 'e' &&
        t[4] == ':')
        return open_file_window(t + 5) == 0;
    return 0;
}

static uint32_t mix(uint32_t a, uint32_t b, uint32_t t)   // t = 0..255
{
    uint32_t r = (((a >> 16) & 0xFF) * (255 - t) + ((b >> 16) & 0xFF) * t) / 255;
    uint32_t g = (((a >> 8) & 0xFF) * (255 - t) + ((b >> 8) & 0xFF) * t) / 255;
    uint32_t bl = ((a & 0xFF) * (255 - t) + (b & 0xFF) * t) / 255;
    return (r << 16) | (g << 8) | bl;
}

static void wallpaper(void)
{
    uint32_t w = gfx_width();
    for (uint32_t y = 0; y < work_h; y++)
        gfx_fill_rect(0, y, w, 1, mix(WALL_TOP, WALL_BOTTOM, y * 255 / work_h));
    gfx_text_scaled(w - 4 * 8 * 5 - 40, work_h - 16 * 5 - 30, OS_NAME,
                    WALL_MARK, 5, 0);
}

// paint the whole scene, but only inside the current clip
static void scene(void)
{
    wallpaper();
    icons_paint();
    wm_paint_all();
    menu_paint();
}

void desktop_repaint_rect(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (!gfx_available())
        return;
    if (y < (int32_t)work_h) {
        int32_t hh = y + h > (int32_t)work_h ? (int32_t)work_h - y : h;
        gfx_set_clip(x, y, w, hh);
        scene();
    }
    // the taskbar always follows the windows (focus, new, closed, minimised)
    gfx_set_clip(0, (int32_t)work_h, (int32_t)gfx_width(),
                 (int32_t)(gfx_height() - work_h));
    taskbar_paint(menu_open());
    gfx_clear_clip();
}

void desktop_repaint(void)
{
    icons_refresh();
    desktop_repaint_rect(0, 0, (int32_t)gfx_width(), (int32_t)gfx_height());
}

static void repaint_menu_area(void)
{
    int32_t x, y, w, h;
    menu_bounds(&x, &y, &w, &h);
    desktop_repaint_rect(x - 12, y - 12, w + 24, h + 24);
}

static void start_open(void)
{
    menu_show();
    wm_freeze(1);                     // no window text over the menu
    repaint_menu_area();
}

static void start_close(void)
{
    if (!menu_open())
        return;
    repaint_menu_area();              // bounds while still up...
    menu_hide();
    wm_freeze(0);
    repaint_menu_area();              // ...then paint what was under it
}

static void restart(void)
{
    outb(0x64, 0xFE);                 // 8042 pulse reset line
    for (;;)
        __asm__ volatile ("hlt");
}

static void menu_act(int what)
{
    enum app_id app = menu_app();
    char target[48];
    int i = 0;
    for (const char *t = menu_target(); t[i] && i < 47; i++)
        target[i] = t[i];
    target[i] = 0;
    if (what == MENU_NONE)
        return;
    start_close();
    if (what == MENU_APP)
        launch(app);
    else if (what == MENU_TARGET)
        launch_target(target);
    else if (what == MENU_RESTART)
        restart();
}

static int wm_owns;                   // the wm saw this button press

static void press(int mx, int my, uint8_t btn)
{
    wm_owns = 0;
    if (menu_open()) {
        if (menu_hit(mx, my)) {
            menu_act(menu_pick(mx, my));
            return;
        }
        int on_start = taskbar_click(mx, my) == TB_START;
        start_close();                // a click anywhere else closes it
        if (on_start)
            return;
        if (my >= (int)work_h)
            return;
    }
    if (my >= (int)work_h) {
        if (taskbar_click(mx, my) == TB_START)
            start_open();
        return;
    }
    wm_owns = 1;
    if (wm_mouse(mx, my, btn))
        return;
    icons_click(mx, my);              // bare desktop: icons
}

static void key(char c)
{
    if (c == KEY_SWITCH) {
        start_close();
        wm_cycle();
        return;
    }
    if (c == KEY_CLOSE) {
        start_close();
        wm_close_focused();
        return;
    }
    if (c == KEY_START) {
        if (menu_open()) start_close(); else start_open();
        return;
    }
    if (menu_open()) {
        if (c == 27)
            start_close();
        else if (c == KEY_UP)
            menu_move(-1);
        else if (c == KEY_DOWN)
            menu_move(1);
        else if (c == '\n')
            menu_act(menu_selected());
        return;
    }
    wm_key(c);
}

void desktop_run(void)
{
    if (!gfx_available()) {
        shell_run();                  // no framebuffer: plain shell
        return;
    }

    work_h = gfx_height() - TASKBAR_H;
    wm_init(desktop_repaint_rect, work_h);
    menu_init(work_h);
    icons_init(work_h);
    desktop_repaint();

    int hw = gpu_hw_cursor();
    int32_t last_mx = -1, last_my = -1;
    uint8_t prev_btn = 0;
    uint64_t last_clock = 0;
    for (;;) {
        int32_t mx, my;
        uint8_t btn;
        mouse_get(&mx, &my, &btn);

        if (mx != last_mx || my != last_my) {
            last_mx = mx;
            last_my = my;
            if (hw)
                gpu_cursor_move(mx, my);
            else
                gfx_cursor(mx, my, 1);
            if (menu_open())
                menu_hover(mx, my);
        }

        if ((btn & 1) && !(prev_btn & 1))
            press(mx, my, btn);
        else if (wm_owns && ((btn & 1) || (prev_btn & 1))) {
            wm_mouse(mx, my, btn);    // drags, pixel-app strokes, releases
            if (!(btn & 1))
                wm_owns = 0;
        }
        prev_btn = btn;

        while (kb_haschar())
            key(kb_getchar());

        uint64_t now = timer_uptime_ms();
        if (now - last_clock >= CLOCK_POLL_MS) {
            last_clock = now;
            if (taskbar_clock_changed())
                desktop_repaint_rect(0, (int32_t)work_h, 0, 0);
        }

        wm_tick();                    // games animate

        if (pcsafe_take_alert()) {    // PCsafe killed something: show it
            icons_refresh();
            desktop_repaint();
            launch(APP_PCSAFE);
        }

        gfx_present();
        __asm__ volatile ("hlt");
    }
}
