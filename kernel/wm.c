#include "wm.h"
#include "term.h"
#include "gfx.h"
#include "font.h"
#include "timer.h"
#include "paint.h"
#include "filesafe.h"
#include "skyhop.h"
#include "hop3d.h"
#include "appbar.h"

// The VXOS window manager: floating windows on a classic desktop. Windows
// open instantly at a cascaded spot, drag by the title bar, stack in a
// z-order (click to raise), minimise to the taskbar and close from the
// title bar or ESC. Only the area that changed is ever repainted, through
// the desktop's repaint_rect, so everything stays fast.

#define WM_TITLE_H     30
#define WM_RAD         10
#define WM_BTN_R       7              // title-bar button circle radius
#define WM_BTN_GAP     22             // centre-to-centre between buttons
#define WM_BTN_EDGE    20             // last button centre from the right
#define WM_PLATE       0xFFFFFF
#define WM_TITLE_FOCUS 0xF3F3F6
#define WM_TITLE_BLUR  0xEBEBEF
#define WM_TEXT_FOCUS  0x28282E
#define WM_TEXT_BLUR   0x8A8A92
#define WM_BORDER      0xD5D5DB
#define WM_CLOSE_COL   0xE5484D
#define WM_MIN_COL     0xF5B83D
#define WM_MAX_COL     0x3CC46B
#define WM_BTN_IDLE    0xC4C4CC
#define WM_GLYPH       0x3A3A42
#define WM_INSET       2              // body inset so rounding shows
#define WM_SHADOW_PAD  12             // shadow reach outside a window

#define WM_DEF_W       880            // default text-app window
#define WM_DEF_H       580
#define WM_CASCADE_X0  150
#define WM_CASCADE_Y0  40
#define WM_CASCADE     28
#define WM_CASCADE_MAX 7
#define WM_DBL_MS      400
#define WM_GRIP        14             // bottom-right resize grip size
#define WM_MIN_W       360
#define WM_MIN_H       200
#define WM_GRIP_COL    0xB8B8C0

static struct window wins[WM_MAX_WINDOWS];
static int zord[WM_MAX_WINDOWS];      // bottom .. top, zcount entries
static int zcount;
static int focus = -1;                // the top visible window, or -1
static uint8_t prev_left;
static int ptr_win = -1;              // pixel app owning the pointer
static int drag_win = -1;
static int size_win = -1;             // window being resized by its corner
static int drag_dx, drag_dy;
static int frozen;
static uint32_t work_h;
static uint32_t cascade;
static void (*repaint)(int32_t x, int32_t y, int32_t w, int32_t h);

void wm_init(void (*repaint_rect)(int32_t, int32_t, int32_t, int32_t),
             uint32_t work_height)
{
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
        wins[i].used = 0;
    zcount = 0;
    focus = -1;
    prev_left = 0;
    drag_win = -1;
    ptr_win = -1;
    repaint = repaint_rect;
    work_h = work_height;
}

// --- z-order + focus ----------------------------------------------------------

static void z_remove(int slot)
{
    int j = 0;
    for (int i = 0; i < zcount; i++)
        if (zord[i] != slot)
            zord[j++] = zord[i];
    zcount = j;
}

static void z_raise(int slot)
{
    z_remove(slot);
    zord[zcount++] = slot;
}

// only the focused window may draw text as it arrives: everything else is
// (possibly) covered, and gets drawn whole on its next repaint
static void refocus(void)
{
    focus = -1;
    for (int i = zcount - 1; i >= 0; i--)
        if (!wins[zord[i]].minimised) {
            focus = zord[i];
            break;
        }
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
        if (wins[i].used)
            term_set_live(wins[i].con, i == focus && !frozen);
}

static void repaint_win(const struct window *w)
{
    if (repaint)
        repaint((int32_t)w->x - WM_SHADOW_PAD, (int32_t)w->y - WM_SHADOW_PAD,
                (int32_t)w->w + 2 * WM_SHADOW_PAD,
                (int32_t)w->h + 2 * WM_SHADOW_PAD);
}

// animate the focused window (games): only it is guaranteed on top
void wm_tick(void)
{
    if (focus >= 0 && !frozen)
        app_tick(wins[focus].app);
}

void wm_freeze(int f)
{
    frozen = f;
    refocus();
}

// --- painting -------------------------------------------------------------------

static uint32_t btn_cx(const struct window *w, int idx)   // 0 = close
{
    return w->x + w->w - WM_BTN_EDGE - (uint32_t)idx * WM_BTN_GAP;
}

// text apps resize (their console is re-cut); pixel apps have a fixed
// canvas, and a maximised window has nothing to grab
static int resizable(const struct window *w)
{
    return !w->maximised &&
           (!app_wants_pixels(w->app) || app_pixel_resizable(w->app));
}

static void paint_window(struct window *w, int focused)
{
    uint32_t title_bg = focused ? WM_TITLE_FOCUS : WM_TITLE_BLUR;
    gfx_shadow_r(w->x, w->y, w->w, w->h, WM_RAD);
    gfx_fill_rect_r(w->x, w->y, w->w, w->h, WM_RAD, WM_PLATE);
    gfx_fill_rect_top_r(w->x, w->y, w->w, WM_TITLE_H, WM_RAD, title_bg);
    if (focused)                          // accent strip along the title top
        gfx_fill_rect_top_r(w->x, w->y, w->w, 3, WM_RAD, app_accent(w->app));
    gfx_fill_rect(w->x, w->y + WM_TITLE_H - 1, w->w, 1, WM_BORDER);

    // app dot + name
    gfx_fill_circle(w->x + 18, w->y + WM_TITLE_H / 2, 5, app_accent(w->app));
    gfx_text(w->x + 32, w->y + (WM_TITLE_H - FONT_H) / 2, app_name(w->app),
             focused ? WM_TEXT_FOCUS : WM_TEXT_BLUR, title_bg);

    // close (x) + minimise (-) circles, colour-coded when focused
    uint32_t cy = w->y + WM_TITLE_H / 2;
    uint32_t cx = btn_cx(w, 0);
    gfx_fill_circle(cx, cy, WM_BTN_R, focused ? WM_CLOSE_COL : WM_BTN_IDLE);
    for (int d = -3; d <= 3; d++) {
        gfx_pixel(cx + (uint32_t)d, cy + (uint32_t)d, WM_GLYPH);
        gfx_pixel(cx + (uint32_t)d, cy - (uint32_t)d, WM_GLYPH);
    }
    cx = btn_cx(w, 1);                     // maximise / restore: a square
    gfx_fill_circle(cx, cy, WM_BTN_R, focused ? WM_MAX_COL : WM_BTN_IDLE);
    if (w->maximised) {
        gfx_rect(cx - 2, cy - 4, 6, 6, WM_GLYPH);
        gfx_rect(cx - 4, cy - 2, 6, 6, WM_GLYPH);
    } else
        gfx_rect(cx - 3, cy - 3, 7, 7, WM_GLYPH);
    cx = btn_cx(w, 2);
    gfx_fill_circle(cx, cy, WM_BTN_R, focused ? WM_MIN_COL : WM_BTN_IDLE);
    gfx_fill_rect(cx - 3, cy, 7, 1, WM_GLYPH);

    if (app_wants_pixels(w->app))
        app_repaint_pixels(w->app, w->con, w->x + WM_INSET,
                           w->y + WM_TITLE_H, w->w - 2 * WM_INSET,
                           w->h - WM_TITLE_H - WM_INSET);
    else {
        term_render(w->con);
        app_after_paint(w->app, w->con);   // pixel overlays get put back
    }
    gfx_rect_r(w->x, w->y, w->w, w->h, WM_RAD, WM_BORDER);
    if (resizable(w))                      // the corner grip: three dots
        for (uint32_t i = 0; i < 3; i++)
            for (uint32_t j = 0; j <= i; j++)
                gfx_fill_rect(w->x + w->w - 7 - (i - j) * 4,
                              w->y + w->h - 7 - j * 4, 2, 2, WM_GRIP_COL);
}

void wm_paint_all(void)
{
    for (int i = 0; i < zcount; i++) {
        struct window *w = &wins[zord[i]];
        if (!w->minimised)
            paint_window(w, zord[i] == focus);
    }
}

// --- open / close -------------------------------------------------------------

int wm_open(enum app_id app, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    // callers still pass 800x600-era sizes: VXOS picks real ones
    (void)x; (void)y;
    int slot = -1;
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
        if (!wins[i].used) { slot = i; break; }
    if (slot < 0)
        return -1;

    uint32_t sw = gfx_width();
    if (app == APP_PAINT) {               // fixed canvas: wrap it exactly
        w = PAINT_W + 2 + 2 * WM_INSET;
        h = WM_TITLE_H + PAINT_H + PAINT_BAR_H + 2 + WM_INSET;
    } else if (app == APP_HOP3D) {        // the 3D view: fixed, drawn at 2x
        w = HOP3D_W + 2 * WM_INSET;
        h = WM_TITLE_H + HOP3D_H + WM_INSET;
    } else if (app == APP_SKYHOP) {       // the game's fixed play field
        w = SKYHOP_W + 2 * WM_INSET;
        h = WM_TITLE_H + SKYHOP_H + WM_INSET;
    } else {
        if (w < WM_DEF_W) w = WM_DEF_W;
        if (h < WM_DEF_H) h = WM_DEF_H;
    }
    if (w > sw) w = sw;
    if (h > work_h) h = work_h;

    uint32_t wx = WM_CASCADE_X0 + cascade * WM_CASCADE;
    uint32_t wy = WM_CASCADE_Y0 + cascade * WM_CASCADE;
    cascade = (cascade + 1) % WM_CASCADE_MAX;
    if (wx + w > sw) wx = sw - w;
    if (wy + h > work_h) wy = work_h - h;

    struct console *con = term_open(wx + WM_INSET, wy + WM_TITLE_H,
                                    w - 2 * WM_INSET,
                                    h - WM_TITLE_H - WM_INSET);
    if (!con)
        return -1;
    wins[slot].used = 1;
    wins[slot].minimised = 0;
    wins[slot].maximised = 0;
    wins[slot].app = app;
    wins[slot].con = con;
    wins[slot].x = wx;
    wins[slot].y = wy;
    wins[slot].w = w;
    wins[slot].h = h;
    z_raise(slot);
    refocus();
    repaint_win(&wins[slot]);        // chrome first, then app output on top
    app_open(app, con);
    return 0;
}

static void close_slot(int slot)
{
    struct window *w = &wins[slot];
    struct window old = *w;
    app_close(w->app, w->con);
    appbar_forget(w->con);
    term_close(w->con);
    w->used = 0;
    z_remove(slot);
    if (ptr_win == slot) ptr_win = -1;
    if (drag_win == slot) drag_win = -1;
    if (size_win == slot) size_win = -1;
    refocus();
    if (!old.minimised)
        repaint_win(&old);
    else if (repaint)                // taskbar button goes away
        repaint(0, (int32_t)work_h, (int32_t)gfx_width(),
                (int32_t)(gfx_height() - work_h));
}

void wm_close_slot(int slot)
{
    if (slot >= 0 && slot < WM_MAX_WINDOWS && wins[slot].used)
        close_slot(slot);
}

void wm_close_focused(void)
{
    if (focus >= 0)
        close_slot(focus);
}

int wm_any_open(void)
{
    return zcount > 0;
}

int wm_focused_app(void)
{
    return focus < 0 ? -1 : (int)wins[focus].app;
}

// --- taskbar --------------------------------------------------------------------

int wm_enum(int *slots, enum app_id *apps, int *focused, int max)
{
    int n = 0;
    for (int i = 0; i < WM_MAX_WINDOWS && n < max; i++)
        if (wins[i].used) {
            slots[n] = i;
            apps[n] = wins[i].app;
            focused[n] = (i == focus);
            n++;
        }
    return n;
}

int wm_is_minimised(int slot)
{
    return slot >= 0 && slot < WM_MAX_WINDOWS && wins[slot].used &&
           wins[slot].minimised;
}

static void minimise(int slot)
{
    wins[slot].minimised = 1;
    refocus();
    repaint_win(&wins[slot]);
}

// alt+tab: bring the window at the bottom of the stack to the top, so
// pressing it again and again walks through every window (minimised too)
void wm_cycle(void)
{
    if (zcount < 2 && !(zcount == 1 && wins[zord[0]].minimised))
        return;
    int slot = zord[0];
    wins[slot].minimised = 0;
    z_raise(slot);
    refocus();
    repaint_win(&wins[slot]);
}

void wm_taskbar_click(int slot)
{
    if (slot < 0 || slot >= WM_MAX_WINDOWS || !wins[slot].used)
        return;
    if (slot == focus) {               // the classic toggle: hide it
        minimise(slot);
        return;
    }
    wins[slot].minimised = 0;
    z_raise(slot);
    refocus();
    repaint_win(&wins[slot]);
}

// --- maximise -------------------------------------------------------------------

// the classic toggle: fill the work area above the taskbar, or go back to
// where it was. The console is re-cut to the new size and keeps its text.
static void toggle_max(int slot)
{
    struct window *w = &wins[slot];
    struct window old = *w;
    uint32_t nx, ny, nw, nh;
    if (w->maximised) {
        nx = w->rx; ny = w->ry; nw = w->rw; nh = w->rh;
    } else {
        w->rx = w->x; w->ry = w->y; w->rw = w->w; w->rh = w->h;
        nx = 0; ny = 0; nw = gfx_width(); nh = work_h;
    }
    if (app_wants_pixels(w->app) && !app_pixel_resizable(w->app)) {
        term_move(w->con, nx + WM_INSET, ny + WM_TITLE_H);  // fixed canvas
    } else if (!term_resize(w->con, nx + WM_INSET, ny + WM_TITLE_H,
                            nw - 2 * WM_INSET, nh - WM_TITLE_H - WM_INSET)) {
        return;                            // out of memory: stay as we are
    }
    w->x = nx; w->y = ny; w->w = nw; w->h = nh;
    w->maximised = (uint8_t)!w->maximised;
    repaint_win(&old);                     // uncover what the old size hid
    repaint_win(w);
}

// --- input ----------------------------------------------------------------------

void wm_key(char c)
{
    if (focus < 0)
        return;
    if (c == 27 && !app_wants_esc(wins[focus].app, wins[focus].con)) {
                                      // ESC closes the focused window
        wm_close_focused();
        return;
    }
    app_input(wins[focus].app, wins[focus].con, c);
}

static int inside(const struct window *w, int mx, int my)
{
    return mx >= (int)w->x && mx < (int)(w->x + w->w) &&
           my >= (int)w->y && my < (int)(w->y + w->h);
}

static int window_at(int mx, int my)
{
    for (int i = zcount - 1; i >= 0; i--) {
        struct window *w = &wins[zord[i]];
        if (!w->minimised && inside(w, mx, my))
            return zord[i];
    }
    return -1;
}

int wm_hit(int mx, int my)
{
    return window_at(mx, my) >= 0;
}

static int on_button(const struct window *w, int idx, int mx, int my)
{
    int32_t dx = mx - (int32_t)btn_cx(w, idx);
    int32_t dy = my - (int32_t)(w->y + WM_TITLE_H / 2);
    return dx * dx + dy * dy <= (WM_BTN_R + 3) * (WM_BTN_R + 3);
}

static void drag_to(int mx, int my)
{
    struct window *w = &wins[drag_win];
    int32_t sw = (int32_t)gfx_width();
    int32_t nx = mx - drag_dx, ny = my - drag_dy;
    // windows stay whole on screen and never slide under the taskbar
    if (nx + (int32_t)w->w > sw) nx = sw - (int32_t)w->w;
    if (ny + (int32_t)w->h > (int32_t)work_h) ny = (int32_t)work_h - (int32_t)w->h;
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    if (nx == (int32_t)w->x && ny == (int32_t)w->y)
        return;
    struct window old = *w;
    w->x = (uint32_t)nx;
    w->y = (uint32_t)ny;
    term_move(w->con, w->x + WM_INSET, w->y + WM_TITLE_H);
    // one repaint covering where it was and where it is now
    int32_t x0 = (int32_t)(old.x < w->x ? old.x : w->x);
    int32_t y0 = (int32_t)(old.y < w->y ? old.y : w->y);
    int32_t x1 = (int32_t)((old.x > w->x ? old.x : w->x) + w->w);
    int32_t y1 = (int32_t)((old.y > w->y ? old.y : w->y) + w->h);
    if (repaint)
        repaint(x0 - WM_SHADOW_PAD, y0 - WM_SHADOW_PAD,
                x1 - x0 + 2 * WM_SHADOW_PAD, y1 - y0 + 2 * WM_SHADOW_PAD);
}

static void resize_to(int mx, int my)
{
    struct window *w = &wins[size_win];
    int32_t nw = mx - (int32_t)w->x + 4, nh = my - (int32_t)w->y + 4;
    if (nw < WM_MIN_W) nw = WM_MIN_W;
    if (nh < WM_MIN_H) nh = WM_MIN_H;
    if ((int32_t)w->x + nw > (int32_t)gfx_width())
        nw = (int32_t)gfx_width() - (int32_t)w->x;
    if ((int32_t)w->y + nh > (int32_t)work_h)
        nh = (int32_t)work_h - (int32_t)w->y;
    // only re-cut the console when the text grid actually changes size
    if ((nw - (int32_t)w->w) / FONT_W == 0 && (nh - (int32_t)w->h) / FONT_H == 0)
        return;
    if (!term_resize(w->con, w->x + WM_INSET, w->y + WM_TITLE_H,
                     (uint32_t)nw - 2 * WM_INSET,
                     (uint32_t)nh - WM_TITLE_H - WM_INSET))
        return;
    struct window old = *w;
    w->w = (uint32_t)nw;
    w->h = (uint32_t)nh;
    struct window big = *w;                // repaint the larger of the two
    if (old.w > big.w) big.w = old.w;
    if (old.h > big.h) big.h = old.h;
    repaint_win(&big);
}

static int on_grip(const struct window *w, int mx, int my)
{
    return resizable(w) && mx >= (int)(w->x + w->w) - WM_GRIP &&
           my >= (int)(w->y + w->h) - WM_GRIP;
}

// returns 1 if a window owns this pointer event
int wm_mouse(int mx, int my, uint8_t buttons)
{
    int left = buttons & 1;

    if (size_win >= 0) {                       // mid-resize
        if (left)
            resize_to(mx, my);
        else
            size_win = -1;
        prev_left = (uint8_t)left;
        return 1;
    }
    if (drag_win >= 0) {                       // mid-drag
        if (left)
            drag_to(mx, my);
        else
            drag_win = -1;
        prev_left = (uint8_t)left;
        return 1;
    }

    if (left && !prev_left) {                  // fresh press
        prev_left = 1;
        int hit = window_at(mx, my);
        if (hit < 0)
            return 0;
        struct window *w = &wins[hit];
        if (my < (int)(w->y + WM_TITLE_H)) {   // title bar
            if (on_button(w, 0, mx, my)) {
                close_slot(hit);
                return 1;
            }
            if (on_button(w, 1, mx, my)) {
                toggle_max(hit);
                return 1;
            }
            if (on_button(w, 2, mx, my)) {
                minimise(hit);
                return 1;
            }
            static uint64_t title_ms;           // double-click the title bar
            static int title_win = -1;
            uint64_t now = timer_uptime_ms();
            if (hit == title_win && now - title_ms < WM_DBL_MS) {
                title_win = -1;
                toggle_max(hit);
                return 1;
            }
            title_ms = now;
            title_win = hit;
        }
        if (hit != focus) {                    // click to raise
            z_raise(hit);
            refocus();
            repaint_win(w);
        }
        if (on_grip(w, mx, my)) {             // grab the resize corner
            size_win = hit;
            return 1;
        }
        if (my < (int)(w->y + WM_TITLE_H)) {   // grab the title bar
            if (w->maximised)
                return 1;
            drag_win = hit;
            drag_dx = mx - (int)w->x;
            drag_dy = my - (int)w->y;
        } else if (app_wants_pixels(w->app)) {
            ptr_win = hit;                     // pixel app: press/drag/release
            app_pointer(w->app, w->con, mx, my, 1);
        } else {
            static uint64_t last_ms;
            static int last_win = -1;
            uint64_t now = timer_uptime_ms();
            int dbl = hit == last_win && now - last_ms < WM_DBL_MS;
            last_ms = now;
            last_win = hit;
            app_click(w->app, w->con, mx, my, dbl);
        }
        return 1;
    }
    if (ptr_win >= 0) {                        // pixel app drag / release
        if (!wins[ptr_win].used)
            ptr_win = -1;
        else if (left)
            app_pointer(wins[ptr_win].app, wins[ptr_win].con, mx, my, 1);
        else {
            app_pointer(wins[ptr_win].app, wins[ptr_win].con, mx, my, 0);
            ptr_win = -1;
        }
        prev_left = (uint8_t)left;
        return 1;
    }
    prev_left = (uint8_t)left;
    return 0;
}

// --- 2.2: right-click menus, the wheel, app-asked repaints ---------------------

static int ctx_win = -1;                  // window whose menu is up

int wm_context(int mx, int my, const char *const **items)
{
    int hit = window_at(mx, my);
    ctx_win = -1;
    if (hit < 0)
        return 0;
    struct window *w = &wins[hit];
    if (hit != focus) {
        z_raise(hit);
        refocus();
        repaint_win(w);
    }
    if (my < (int)(w->y + WM_TITLE_H))
        return 0;
    int n = app_context(w->app, w->con, mx, my, items);
    if (n > 0)
        ctx_win = hit;
    return n;
}

void wm_context_pick(int idx)
{
    int slot = ctx_win;
    ctx_win = -1;
    if (slot >= 0 && wins[slot].used)
        app_context_pick(wins[slot].app, wins[slot].con, idx);
}

void wm_wheel(int mx, int my, int dz)
{
    int hit = window_at(mx, my);
    if (hit < 0 || !dz)
        return;
    struct window *w = &wins[hit];
    if (app_wants_pixels(w->app))
        app_wheel(w->app, w->con, mx, my, dz);
    else if (hit == focus)               // text apps: the scrollback
        term_scroll_by(w->con, -dz * 3);
}

void wm_repaint_con(struct console *con)
{
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
        if (wins[i].used && wins[i].con == con && !wins[i].minimised) {
            repaint_win(&wins[i]);
            return;
        }
}

int wm_body(struct console *con, uint32_t *x, uint32_t *y, uint32_t *w,
            uint32_t *h)
{
    for (int i = 0; i < WM_MAX_WINDOWS; i++)
        if (wins[i].used && wins[i].con == con) {
            *x = wins[i].x + WM_INSET;
            *y = wins[i].y + WM_TITLE_H;
            *w = wins[i].w - 2 * WM_INSET;
            *h = wins[i].h - WM_TITLE_H - WM_INSET;
            return !wins[i].minimised;
        }
    return 0;
}

int wm_is_focused(struct console *con)
{
    return focus >= 0 && wins[focus].con == con && !frozen;
}
