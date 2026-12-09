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
#include "wallpaper.h"
#include "ctxmenu.h"
#include "toast.h"
#include "shot.h"
#include "proc.h"

// The VXOS desktop: a modernised classic desktop. Wallpaper with icons,
// floating windows (wm.c), the taskbar with Start + window buttons + clock
// (taskbar.c), and the Start menu (menu.c). Everything is drawn into the
// back buffer and only the rectangle that changed is repainted; one
// gfx_present per loop puts it on screen.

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
int desktop_launch_target(const char *t)
{
    if (t[0] == 'a' && t[1] == 'p' && t[2] == 'p' && t[3] == ':') {
        if (name_eq(t + 4, "Files")) {   // 1.x manifests: the old name
            launch(APP_FILES);
            return 1;
        }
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

// paint the whole scene, but only inside the current clip
static void scene(void)
{
    wallpaper_paint(gfx_width(), work_h);
    icons_paint();
    wm_paint_all();
    menu_paint();
    ctx_paint();
    toast_paint();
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
        desktop_launch_target(target);
    else if (what == MENU_RESTART)
        restart();
}

// --- the desktop's right-click menu ---------------------------------------

static const char *const desk_items[] = {
    "Open Shell", "File Explorer", "New note", "Next wallpaper", "Refresh",
    "Lock files", "Scan for viruses", "BoardManager",
};
#define N_DESK (int)(sizeof desk_items / sizeof desk_items[0])

static void repaint_ctx_area(void)
{
    int32_t x, y, w, h;
    ctx_bounds(&x, &y, &w, &h);
    desktop_repaint_rect(x - 12, y - 12, w + 24, h + 24);
}

static void ctx_close_now(void)
{
    if (!ctx_up())
        return;
    ctx_close();
    wm_freeze(0);
    repaint_ctx_area();
}

static void desk_act(int i)
{
    if (i == 0) launch(APP_SHELL);
    else if (i == 1) launch(APP_FILES);
    else if (i == 2) launch(APP_NOTEPAD);
    else if (i == 3) {
        wallpaper_next();
        desktop_repaint();
    } else if (i == 4) desktop_repaint();
    else if (i == 5) launch(APP_FILESAFE);
    else if (i == 6) {
        pcsafe_scan();
        launch(APP_PCSAFE);
    } else if (i == 7) launch(APP_BOARD);
}

static int ctx_from_window;           // the popup belongs to a window

static void right_press(int mx, int my)
{
    ctx_close_now();
    start_close();
    if (my >= (int)work_h)
        return;                       // the taskbar: no menu (yet)
    if (wm_hit(mx, my)) {             // a window's own menu, if it has one
        const char *const *items;
        int n = wm_context(mx, my, &items);
        if (n <= 0)
            return;
        ctx_from_window = 1;
        ctx_open(mx, my, items, n);
    } else {
        ctx_from_window = 0;
        ctx_open(mx, my, desk_items, N_DESK);
    }
    wm_freeze(1);
    repaint_ctx_area();
}

static int wm_owns;                   // the wm saw this button press

static void press(int mx, int my, uint8_t btn)
{
    wm_owns = 0;
    if (ctx_up()) {                   // a click picks from / closes the popup
        int i = ctx_pick(mx, my);
        ctx_close_now();
        if (i >= 0 && ctx_from_window)
            wm_context_pick(i);
        else if (i >= 0)
            desk_act(i);
        return;
    }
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

static void repaint_toast_area(void)
{
    int32_t x, y, w, h;
    toast_bounds(&x, &y, &w, &h);
    desktop_repaint_rect(x - 12, y - 12, w + 24, h + 24);
}

void desktop_toast(const char *msg)
{
    repaint_toast_area();             // clear an older, wider toast
    toast_show(msg);
    repaint_toast_area();
}

static void screenshot(void)
{
    const char *nm = shot_take();
    if (!nm) {
        desktop_toast("screenshot failed (out of memory?)");
        return;
    }
    char msg[48] = "screenshot saved: ";
    int k = 18;
    for (int i = 1; nm[i] && k < 47; i++)
        msg[k++] = nm[i];
    msg[k] = 0;
    desktop_repaint();                // its icon appears
    desktop_toast(msg);
}

static void key(char c)
{
    if (c == KEY_PRINT) {
        screenshot();
        return;
    }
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
    if (ctx_up()) {
        if (c == 27)
            ctx_close_now();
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
        else {
            int32_t x, y, w, h;           // the panel shrinks / grows:
            menu_bounds(&x, &y, &w, &h);  // repaint where it was, then
            if (menu_type(c)) {           // where it is now
                desktop_repaint_rect(x - 12, y - 12, w + 24, h + 24);
                repaint_menu_area();
            }
        }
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
    wallpaper_load();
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
            if (ctx_up() && ctx_hover(mx, my))
                repaint_ctx_area();
        }

        int dz = mouse_wheel();
        if (dz && !menu_open() && !ctx_up())
            wm_wheel(mx, my, dz);

        if ((btn & 2) && !(prev_btn & 2))
            right_press(mx, my);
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

        if (toast_expired())
            repaint_toast_area();

        if (pcsafe_take_alert()) {    // PCsafe killed something: show it
            icons_refresh();
            desktop_repaint();
            launch(APP_PCSAFE);
        }

        proc_net_poll();              // packets for programs' sockets
        proc_schedule();              // programs (ring 3) get the rest of the tick

        gfx_present();
        if (!proc_busy())
            __asm__ volatile ("hlt"); // nothing to run: sleep till an interrupt
    }
}
