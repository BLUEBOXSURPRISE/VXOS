#include "toast.h"
#include "gfx.h"
#include "font.h"
#include "timer.h"
#include "taskbar.h"

#define TOAST_MS   3000
#define TOAST_H    40
#define TOAST_PAD  16
#define TOAST_GAP  12
#define COL_BG     0x1E2433
#define COL_TEXT   0xF2F4F8
#define COL_DOT    0x4F8CFF

static char text[64];
static int up;
static uint64_t shown_ms;

void toast_bounds(int32_t *x, int32_t *y, int32_t *w, int32_t *h)
{
    int n = 0;
    while (text[n]) n++;
    *w = n * FONT_W + 2 * TOAST_PAD + 16;
    *h = TOAST_H;
    *x = (int32_t)gfx_width() - *w - TOAST_GAP;
    *y = (int32_t)gfx_height() - TASKBAR_H - TOAST_H - TOAST_GAP;
}

void toast_show(const char *msg)
{
    int i = 0;
    for (; msg[i] && i < 63; i++)
        text[i] = msg[i];
    text[i] = 0;
    up = 1;
    shown_ms = timer_uptime_ms();
}

void toast_paint(void)
{
    if (!up)
        return;
    int32_t x, y, w, h;
    toast_bounds(&x, &y, &w, &h);
    gfx_shadow_r((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, 10);
    gfx_fill_rect_r((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, 10,
                    COL_BG);
    gfx_fill_circle((uint32_t)x + TOAST_PAD + 3, (uint32_t)y + TOAST_H / 2, 4,
                    COL_DOT);
    gfx_text_fg((uint32_t)x + TOAST_PAD + 16, (uint32_t)y + (TOAST_H - FONT_H) / 2,
                text, COL_TEXT);
}

int toast_expired(void)
{
    if (!up || timer_uptime_ms() - shown_ms < TOAST_MS)
        return 0;
    up = 0;
    return 1;
}
