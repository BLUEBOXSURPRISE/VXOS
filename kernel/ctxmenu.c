#include "ctxmenu.h"
#include "gfx.h"
#include "font.h"

#define CTX_W      200
#define CTX_ROW_H  28
#define CTX_PAD    6
#define CTX_RAD    8
#define COL_BG     0xFFFFFF
#define COL_SEL    0xEAF1FF
#define COL_TEXT   0x28282E
#define COL_EDGE   0xD5D5DB

static const char *const *items;
static int n, up, sel = -1;
static int32_t cx, cy;

void ctx_bounds(int32_t *x, int32_t *y, int32_t *w, int32_t *h)
{
    *x = cx; *y = cy; *w = CTX_W; *h = n * CTX_ROW_H + 2 * CTX_PAD;
}

void ctx_open(int x, int y, const char *const *its, int count)
{
    items = its;
    n = count > CTX_MAX ? CTX_MAX : count;
    int32_t w, h, dx, dy;
    cx = x; cy = y;
    ctx_bounds(&dx, &dy, &w, &h);
    if (cx + w > (int32_t)gfx_width()) cx = (int32_t)gfx_width() - w - 4;
    if (cy + h > (int32_t)gfx_height() - 52) cy = (int32_t)gfx_height() - 52 - h;
    sel = -1;
    up = 1;
}

void ctx_close(void) { up = 0; }
int ctx_up(void) { return up; }

void ctx_paint(void)
{
    if (!up)
        return;
    int32_t x, y, w, h;
    ctx_bounds(&x, &y, &w, &h);
    gfx_shadow_r((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, CTX_RAD);
    gfx_fill_rect_r((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h,
                    CTX_RAD, COL_BG);
    for (int i = 0; i < n; i++) {
        uint32_t ry = (uint32_t)(y + CTX_PAD + i * CTX_ROW_H);
        if (i == sel)
            gfx_fill_rect_r((uint32_t)x + 4, ry, (uint32_t)w - 8, CTX_ROW_H,
                            6, COL_SEL);
        gfx_text_fg((uint32_t)x + 16, ry + (CTX_ROW_H - FONT_H) / 2, items[i],
                    COL_TEXT);
    }
    gfx_rect_r((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, CTX_RAD,
               COL_EDGE);
}

int ctx_hit(int mx, int my)
{
    int32_t x, y, w, h;
    ctx_bounds(&x, &y, &w, &h);
    return up && mx >= x && mx < x + w && my >= y && my < y + h;
}

static int index_at(int mx, int my)
{
    if (!ctx_hit(mx, my))
        return -1;
    int i = (my - cy - CTX_PAD) / CTX_ROW_H;
    return i >= 0 && i < n ? i : -1;
}

int ctx_hover(int mx, int my)
{
    int i = index_at(mx, my);
    if (i == sel)
        return 0;
    sel = i;
    return 1;
}

int ctx_pick(int mx, int my)
{
    return index_at(mx, my);
}
