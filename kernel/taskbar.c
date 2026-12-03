#include "taskbar.h"
#include "gfx.h"
#include "font.h"
#include "wm.h"
#include "logo.h"
#include "rtc.h"

#define TB_BG          0x1E2433
#define TB_EDGE        0x3A4357
#define TB_TEXT        0xF2F4F8
#define TB_DIM         0x8C96AA
#define TB_HOVER       0x2C3446
#define TB_ACTIVE      0x3A4357

#define TB_START_X     6
#define TB_START_W     104
#define TB_BTN_Y       6
#define TB_BTN_H       (TASKBAR_H - 2 * TB_BTN_Y)
#define TB_WIN_X0      (TB_START_X + TB_START_W + 10)
#define TB_WIN_W       168
#define TB_WIN_GAP     6
#define TB_CLOCK_W     84

static int shown_min = -1;

static uint32_t bar_y(void) { return gfx_height() - TASKBAR_H; }

static void paint_clock(void)
{
    int hh, mm;
    rtc_time(&hh, &mm);
    shown_min = hh * 60 + mm;
    char t[6] = {
        (char)('0' + hh / 10), (char)('0' + hh % 10), ':',
        (char)('0' + mm / 10), (char)('0' + mm % 10), 0,
    };
    uint32_t x = gfx_width() - TB_CLOCK_W;
    gfx_fill_rect(x, bar_y() + 1, TB_CLOCK_W, TASKBAR_H - 1, TB_BG);
    gfx_text_fg(x + (TB_CLOCK_W - 5 * FONT_W) / 2,
                bar_y() + (TASKBAR_H - FONT_H) / 2, t, TB_TEXT);
}

int taskbar_clock_changed(void)
{
    int hh, mm;
    rtc_time(&hh, &mm);
    return hh * 60 + mm != shown_min;
}

static int max_buttons(void)
{
    int room = (int)gfx_width() - TB_WIN_X0 - TB_CLOCK_W;
    return room / (TB_WIN_W + TB_WIN_GAP);
}

void taskbar_paint(int start_open)
{
    uint32_t y = bar_y(), w = gfx_width();
    gfx_fill_rect(0, y, w, TASKBAR_H, TB_BG);
    gfx_fill_rect(0, y, w, 1, TB_EDGE);

    // Start: the TaskBoard board + label
    if (start_open)
        gfx_fill_rect_r(TB_START_X, y + TB_BTN_Y, TB_START_W, TB_BTN_H, 8,
                        TB_ACTIVE);
    logo_draw(TB_START_X + 10, y + (TASKBAR_H - 24) / 2, 24);
    gfx_text_fg(TB_START_X + 44, y + (TASKBAR_H - FONT_H) / 2, "Start",
                TB_TEXT);

    // one button per window, in opening order
    int slots[WM_MAX_WINDOWS], focused[WM_MAX_WINDOWS];
    enum app_id apps[WM_MAX_WINDOWS];
    int n = wm_enum(slots, apps, focused, WM_MAX_WINDOWS);
    if (n > max_buttons())
        n = max_buttons();
    for (int i = 0; i < n; i++) {
        uint32_t bx = TB_WIN_X0 + (uint32_t)i * (TB_WIN_W + TB_WIN_GAP);
        int mini = wm_is_minimised(slots[i]);
        if (focused[i])
            gfx_fill_rect_r(bx, y + TB_BTN_Y, TB_WIN_W, TB_BTN_H, 8, TB_ACTIVE);
        else if (!mini)
            gfx_fill_rect_r(bx, y + TB_BTN_Y, TB_WIN_W, TB_BTN_H, 8, TB_HOVER);
        uint32_t acc = app_accent(apps[i]);
        gfx_fill_circle(bx + 16, y + TASKBAR_H / 2, 5, acc);
        gfx_text_fg(bx + 30, y + (TASKBAR_H - FONT_H) / 2, app_name(apps[i]),
                    mini ? TB_DIM : TB_TEXT);
        if (focused[i])                       // accent underline = "you're here"
            gfx_fill_rect_r(bx + TB_WIN_W / 2 - 18, y + TASKBAR_H - 9, 36, 3,
                            1, acc);
    }
    paint_clock();
}

int taskbar_click(int mx, int my)
{
    uint32_t y = bar_y();
    if (my < (int)y)
        return TB_NOTHING;
    if (mx >= TB_START_X && mx < TB_START_X + TB_START_W)
        return TB_START;
    int slots[WM_MAX_WINDOWS], focused[WM_MAX_WINDOWS];
    enum app_id apps[WM_MAX_WINDOWS];
    int n = wm_enum(slots, apps, focused, WM_MAX_WINDOWS);
    if (n > max_buttons())
        n = max_buttons();
    for (int i = 0; i < n; i++) {
        int bx = TB_WIN_X0 + i * (TB_WIN_W + TB_WIN_GAP);
        if (mx >= bx && mx < bx + TB_WIN_W) {
            wm_taskbar_click(slots[i]);
            return TB_WINDOW;
        }
    }
    return TB_NOTHING;
}
