#include "gfx.h"
#include "font.h"

// VXOS display engine (TaskBoard kernel). Every drawing call lands in a
// back buffer in plain RAM (0x00RRGGBB, one uint32 per pixel) and only
// marks a dirty rectangle; gfx_present() then streams just that rectangle
// out to the framebuffer in one pass. Framebuffer memory is slow to touch
// (reads above all -- the old shadows read VRAM per pixel), RAM is not, so
// windows open, drag and repaint instantly. The software cursor lives
// here too: it is composited on the way out, never into the back buffer,
// so it needs no save/restore.
//
// multiboot2 framebuffer tag layout:
//   +8  u64 addr      +16 u32 pitch   +20 u32 width   +24 u32 height
//   +28 u8 bpp        +29 u8 type (1 = direct RGB)
//   +32 u8 red_pos    +34 u8 green_pos +36 u8 blue_pos

#define GFX_MAX_PIXELS (1600u * 1200u)   // back buffer size (bss)

struct mb2_tag {
    uint32_t type;
    uint32_t size;
};

static volatile uint8_t *fb;
static uint32_t fb_w, fb_h, fb_pitch, fb_bpp;
static uint32_t bpp_bytes;
static uint8_t r_pos, g_pos, b_pos;
static int ok;
static int native32;                     // 32bpp with RGB at 16/8/0: raw copy

static uint32_t back[GFX_MAX_PIXELS] __attribute__((aligned(64)));

static int32_t clip_x0, clip_y0, clip_x1, clip_y1;   // drawing clip
static int32_t dirty_x0, dirty_y0, dirty_x1, dirty_y1; // pending present

static uint8_t dbg_found, dbg_type;

void gfx_dbg(uint8_t *found, uint8_t *type, uint8_t *bpp)
{
    *found = dbg_found;
    *type = dbg_type;
    *bpp = (uint8_t)fb_bpp;
}

// --- fast row primitives ---------------------------------------------------

static inline void fill_u32(uint32_t *p, uint32_t v, uint32_t n)
{
    __asm__ volatile ("rep stosl" : "+D"(p), "+c"(n) : "a"(v) : "memory");
}

static inline void copy_u32(void *dst, const void *src, uint32_t n)
{
    __asm__ volatile ("rep movsl" : "+D"(dst), "+S"(src), "+c"(n)
                      :: "memory");
}

static inline uint32_t *row(int32_t y)
{
    return back + (uint32_t)y * fb_w;
}

// --- clip + damage ------------------------------------------------------------

// 2.2: apps narrow the clip to their own panes (a scrolled list must not
// spill over its toolbar). push intersects, pop puts the old one back.
#define CLIP_STACK 4
static int32_t clip_stack[CLIP_STACK][4];
static int clip_depth;

void gfx_clip_push(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (clip_depth < CLIP_STACK) {
        clip_stack[clip_depth][0] = clip_x0;
        clip_stack[clip_depth][1] = clip_y0;
        clip_stack[clip_depth][2] = clip_x1;
        clip_stack[clip_depth][3] = clip_y1;
    }
    clip_depth++;
    if (x > clip_x0) clip_x0 = x;
    if (y > clip_y0) clip_y0 = y;
    if (x + w < clip_x1) clip_x1 = x + w;
    if (y + h < clip_y1) clip_y1 = y + h;
    if (clip_x1 < clip_x0) clip_x1 = clip_x0;
    if (clip_y1 < clip_y0) clip_y1 = clip_y0;
}

void gfx_clip_pop(void)
{
    if (clip_depth <= 0)
        return;
    clip_depth--;
    if (clip_depth < CLIP_STACK) {
        clip_x0 = clip_stack[clip_depth][0];
        clip_y0 = clip_stack[clip_depth][1];
        clip_x1 = clip_stack[clip_depth][2];
        clip_y1 = clip_stack[clip_depth][3];
    }
}

void gfx_clear_clip(void)
{
    clip_x0 = 0;
    clip_y0 = 0;
    clip_x1 = (int32_t)fb_w;
    clip_y1 = (int32_t)fb_h;
}

void gfx_set_clip(int32_t x, int32_t y, int32_t w, int32_t h)
{
    gfx_clear_clip();
    if (x > clip_x0) clip_x0 = x;
    if (y > clip_y0) clip_y0 = y;
    if (x + w < clip_x1) clip_x1 = x + w;
    if (y + h < clip_y1) clip_y1 = y + h;
    if (clip_x1 < clip_x0) clip_x1 = clip_x0;
    if (clip_y1 < clip_y0) clip_y1 = clip_y0;
}

static void damage(int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    if (x0 >= x1 || y0 >= y1)
        return;
    if (dirty_x0 >= dirty_x1) {
        dirty_x0 = x0; dirty_y0 = y0; dirty_x1 = x1; dirty_y1 = y1;
        return;
    }
    if (x0 < dirty_x0) dirty_x0 = x0;
    if (y0 < dirty_y0) dirty_y0 = y0;
    if (x1 > dirty_x1) dirty_x1 = x1;
    if (y1 > dirty_y1) dirty_y1 = y1;
}

void gfx_damage(int32_t x, int32_t y, int32_t w, int32_t h)
{
    int32_t x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > (int32_t)fb_w) x1 = (int32_t)fb_w;
    if (y1 > (int32_t)fb_h) y1 = (int32_t)fb_h;
    damage(x, y, x1, y1);
}

// clip a rect (signed: callers pass x - grow for shadows) and damage it.
// Returns 0 when nothing is left to draw.
static int clip_rect(int32_t *x, int32_t *y, int32_t *w, int32_t *h)
{
    int32_t x0 = *x, y0 = *y, x1 = *x + *w, y1 = *y + *h;
    if (x0 < clip_x0) x0 = clip_x0;
    if (y0 < clip_y0) y0 = clip_y0;
    if (x1 > clip_x1) x1 = clip_x1;
    if (y1 > clip_y1) y1 = clip_y1;
    if (x0 >= x1 || y0 >= y1)
        return 0;
    damage(x0, y0, x1, y1);
    *x = x0; *y = y0; *w = x1 - x0; *h = y1 - y0;
    return 1;
}

static inline int in_clip(int32_t x, int32_t y)
{
    return x >= clip_x0 && x < clip_x1 && y >= clip_y0 && y < clip_y1;
}

// --- init ---------------------------------------------------------------------

int gfx_init(unsigned long mb2_addr)
{
    uint32_t total = *(volatile uint32_t *)mb2_addr;
    uint64_t p = mb2_addr + 8;
    while (p < mb2_addr + total) {
        volatile struct mb2_tag *tag = (volatile struct mb2_tag *)p;
        if (tag->type == 0)
            break;
        if (tag->type == 8) {
            uint64_t addr = *(volatile uint64_t *)(p + 8);
            fb_pitch = *(volatile uint32_t *)(p + 16);
            fb_w     = *(volatile uint32_t *)(p + 20);
            fb_h     = *(volatile uint32_t *)(p + 24);
            fb_bpp   = *(volatile uint8_t *)(p + 28);
            uint8_t fb_type = *(volatile uint8_t *)(p + 29);
            dbg_found = 1;
            dbg_type = fb_type;
            if ((fb_bpp == 24 || fb_bpp == 32) && fb_type == 1) {
                r_pos = *(volatile uint8_t *)(p + 32);
                g_pos = *(volatile uint8_t *)(p + 34);
                b_pos = *(volatile uint8_t *)(p + 36);
                bpp_bytes = fb_bpp / 8;
                native32 = fb_bpp == 32 && r_pos == 16 && g_pos == 8 &&
                           b_pos == 0;
                fb = (volatile uint8_t *)addr;
                if (fb_w * fb_h > GFX_MAX_PIXELS)   // huge mode: use the top
                    fb_h = GFX_MAX_PIXELS / fb_w;   // part we can buffer
                gfx_clear_clip();
                ok = 1;
            }
            return ok;
        }
        p = (p + tag->size + 7) & ~(uint64_t)7;
    }
    return 0;
}

int gfx_available(void) { return ok; }
uint32_t gfx_width(void) { return fb_w; }
uint32_t gfx_height(void) { return fb_h; }

// The VRAM takeover (1.7 part 2) redraws through the aperture we own:
// same physical pixels, our own mapping. Everything goes out again.
uint64_t gfx_fb_addr(void) { return (uint64_t)fb; }
void gfx_remap_fb(volatile uint8_t *new_fb)
{
    fb = new_fb;
    damage(0, 0, (int32_t)fb_w, (int32_t)fb_h);
}

// The back buffer is always 0x00RRGGBB, so "raw" and rgb are the same
// value now; conversion to the card's layout happens in gfx_present.
uint32_t gfx_rgb(uint32_t rgb) { return rgb & 0xFFFFFF; }

void gfx_write_pixel(uint32_t x, uint32_t y, uint32_t raw)
{
    if (!ok || !in_clip((int32_t)x, (int32_t)y))
        return;
    row((int32_t)y)[x] = raw;
    damage((int32_t)x, (int32_t)y, (int32_t)x + 1, (int32_t)y + 1);
}

uint32_t gfx_read_pixel(uint32_t x, uint32_t y)
{
    if (!ok || x >= fb_w || y >= fb_h)
        return 0;
    return row((int32_t)y)[x];
}

uint32_t gfx_read_rgb(uint32_t x, uint32_t y)
{
    return gfx_read_pixel(x, y);
}

void gfx_pixel(uint32_t x, uint32_t y, uint32_t rgb)
{
    gfx_write_pixel(x, y, rgb & 0xFFFFFF);
}

void gfx_fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb)
{
    int32_t X = (int32_t)x, Y = (int32_t)y, W = (int32_t)w, H = (int32_t)h;
    if (!ok || !clip_rect(&X, &Y, &W, &H))
        return;
    for (int32_t r = Y; r < Y + H; r++)
        fill_u32(row(r) + X, rgb & 0xFFFFFF, (uint32_t)W);
}

void gfx_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb)
{
    if (!w || !h)
        return;
    gfx_fill_rect(x, y, w, 1, rgb);
    gfx_fill_rect(x, y + h - 1, w, 1, rgb);
    gfx_fill_rect(x, y, 1, h, rgb);
    gfx_fill_rect(x + w - 1, y, 1, h, rgb);
}

// --- text ---------------------------------------------------------------------

static const unsigned char *glyph_of(char c)
{
    if (c < FONT_FIRST || c >= FONT_FIRST + FONT_COUNT)
        c = '?';
    return font8x16[(uint8_t)c - FONT_FIRST];
}

static void draw_char(int32_t x, int32_t y, char c, uint32_t fg, uint32_t bg,
                      int opaque)
{
    if (!ok)
        return;
    const unsigned char *g = glyph_of(c);
    int32_t X = x, Y = y, W = FONT_W, H = FONT_H;
    if (!clip_rect(&X, &Y, &W, &H))
        return;
    fg &= 0xFFFFFF;
    bg &= 0xFFFFFF;
    if (W == FONT_W && H == FONT_H) {            // fast path: fully visible
        for (int r = 0; r < FONT_H; r++) {
            uint32_t *p = row(y + r) + x;
            unsigned char bits = g[r];
            for (int col = 0; col < FONT_W; col++) {
                if (bits & (0x80 >> col))
                    p[col] = fg;
                else if (opaque)
                    p[col] = bg;
            }
        }
        return;
    }
    for (int32_t r = Y; r < Y + H; r++) {
        unsigned char bits = g[r - y];
        uint32_t *p = row(r);
        for (int32_t c2 = X; c2 < X + W; c2++) {
            if (bits & (0x80 >> (c2 - x)))
                p[c2] = fg;
            else if (opaque)
                p[c2] = bg;
        }
    }
}

void gfx_char(uint32_t x, uint32_t y, char c, uint32_t fg, uint32_t bg)
{
    draw_char((int32_t)x, (int32_t)y, c, fg, bg, 1);
}

void gfx_char_fg(uint32_t x, uint32_t y, char c, uint32_t fg)
{
    draw_char((int32_t)x, (int32_t)y, c, fg, 0, 0);
}

void gfx_text(uint32_t x, uint32_t y, const char *s, uint32_t fg, uint32_t bg)
{
    while (*s) {
        gfx_char(x, y, *s++, fg, bg);
        x += FONT_W;
    }
}

void gfx_text_fg(uint32_t x, uint32_t y, const char *s, uint32_t fg)
{
    while (*s) {
        gfx_char_fg(x, y, *s++, fg);
        x += FONT_W;
    }
}

// big text for logos/splash art: each font pixel becomes a scale x scale
// block, and rows shear right toward the top for italics
void gfx_text_scaled(uint32_t x, uint32_t y, const char *s, uint32_t rgb,
                     int scale, int shear)
{
    for (int i = 0; s[i]; i++) {
        int gi = (uint8_t)s[i] - FONT_FIRST;
        if (gi < 0 || gi >= FONT_COUNT)
            continue;
        const unsigned char *g = font8x16[gi];
        for (int r = 0; r < FONT_H; r++) {
            if (!g[r])
                continue;
            int off = shear * (FONT_H - 1 - r) / (FONT_H - 1);
            for (int b = 0; b < 8; b++) {
                if (!(g[r] & (0x80 >> b)))
                    continue;
                gfx_fill_rect((uint32_t)(x + i * 8 * scale + b * scale + off),
                              (uint32_t)(y + r * scale),
                              (uint32_t)scale, (uint32_t)scale, rgb);
            }
        }
    }
}

void gfx_copy(uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
              uint32_t w, uint32_t h)
{
    if (!ok)
        return;
    if (sx + w > fb_w) w = fb_w - sx;
    if (dx + w > fb_w) w = fb_w - dx;
    int down = dy > sy;              // copy bottom-up when moving down
    for (uint32_t i = 0; i < h; i++) {
        uint32_t r = down ? h - 1 - i : i;
        if (sy + r >= fb_h || dy + r >= fb_h)
            continue;
        uint32_t *src = row((int32_t)(sy + r)) + sx;
        uint32_t *dst = row((int32_t)(dy + r)) + dx;
        if (dst < src || dst >= src + w)
            copy_u32(dst, src, w);
        else
            for (uint32_t c = w; c-- > 0;)
                dst[c] = src[c];
    }
    gfx_damage((int32_t)dx, (int32_t)dy, (int32_t)w, (int32_t)h);
}

// --- chrome: alpha blending, rounded rects, soft shadows -----------------------

static inline uint32_t blend(uint32_t dst, uint32_t src, uint32_t a)
{
    a += a >> 7;                                   // 255 -> 256
    uint32_t na = 256 - a;
    uint32_t rb = ((src & 0xFF00FF) * a + (dst & 0xFF00FF) * na) >> 8;
    uint32_t g  = ((src & 0x00FF00) * a + (dst & 0x00FF00) * na) >> 8;
    return (rb & 0xFF00FF) | (g & 0x00FF00);
}

void gfx_blend_pixel(uint32_t x, uint32_t y, uint32_t rgb, uint32_t alpha)
{
    if (!ok || alpha > 255 || !in_clip((int32_t)x, (int32_t)y))
        return;
    uint32_t *p = row((int32_t)y) + x;
    *p = blend(*p, rgb, alpha);
    damage((int32_t)x, (int32_t)y, (int32_t)x + 1, (int32_t)y + 1);
}

static void blend_span(int32_t y, int32_t x0, int32_t x1, uint32_t rgb,
                       uint32_t a)
{
    if (y < clip_y0 || y >= clip_y1)
        return;
    if (x0 < clip_x0) x0 = clip_x0;
    if (x1 > clip_x1) x1 = clip_x1;
    if (x0 >= x1)
        return;
    damage(x0, y, x1, y + 1);
    uint32_t *p = row(y);
    for (int32_t c = x0; c < x1; c++)
        p[c] = blend(p[c], rgb, a);
}

static void fill_span(int32_t y, int32_t x0, int32_t x1, uint32_t rgb)
{
    if (y < clip_y0 || y >= clip_y1)
        return;
    if (x0 < clip_x0) x0 = clip_x0;
    if (x1 > clip_x1) x1 = clip_x1;
    if (x0 >= x1)
        return;
    damage(x0, y, x1, y + 1);
    fill_u32(row(y) + x0, rgb & 0xFFFFFF, (uint32_t)(x1 - x0));
}

void gfx_fill_rect_blend(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                         uint32_t rgb, uint32_t alpha)
{
    for (uint32_t r = 0; r < h; r++)
        blend_span((int32_t)(y + r), (int32_t)x, (int32_t)(x + w), rgb, alpha);
}

static uint32_t isqrt(uint32_t v)
{
    uint32_t r = 0;
    while ((r + 1) * (r + 1) <= v)
        r++;
    return r;
}

static uint32_t clamp_rad(uint32_t w, uint32_t h, uint32_t rad)
{
    if (w && rad > (w - 1) / 2) rad = (w - 1) / 2;
    if (h && rad > (h - 1) / 2) rad = (h - 1) / 2;
    return rad;
}

// the span of row r (0-based) inside a w x h rounded rect: [*a, *b)
// relative to its left edge. top_only = only the top corners round.
static void rspan(uint32_t r, uint32_t w, uint32_t h, uint32_t rad,
                  int top_only, int32_t *a, int32_t *b)
{
    uint32_t dy = 0;
    if (r < rad)
        dy = rad - r;
    else if (!top_only && r >= h - rad)
        dy = r - (h - rad - 1);
    uint32_t s = dy > rad ? 0 : isqrt(rad * rad - dy * dy);
    *a = (int32_t)(rad - s);
    *b = (int32_t)(w - rad + s);
    if (!dy) { *a = 0; *b = (int32_t)w; }
}

void gfx_fill_rect_r(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                     uint32_t rad, uint32_t rgb)
{
    if (!ok || !w || !h)
        return;
    rad = clamp_rad(w, h, rad);
    for (uint32_t r = 0; r < h; r++) {
        int32_t a, b;
        rspan(r, w, h, rad, 0, &a, &b);
        fill_span((int32_t)(y + r), (int32_t)x + a, (int32_t)x + b, rgb);
    }
}

void gfx_fill_rect_top_r(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                         uint32_t rad, uint32_t rgb)
{
    if (!ok || !w || !h)
        return;
    rad = clamp_rad(w, h * 2, rad);
    for (uint32_t r = 0; r < h; r++) {
        int32_t a, b;
        rspan(r, w, h, rad, 1, &a, &b);
        fill_span((int32_t)(y + r), (int32_t)x + a, (int32_t)x + b, rgb);
    }
}

void gfx_fill_rect_r_blend(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                           uint32_t rad, uint32_t rgb, uint32_t alpha)
{
    if (!ok || !w || !h)
        return;
    rad = clamp_rad(w, h, rad);
    for (uint32_t r = 0; r < h; r++) {
        int32_t a, b;
        rspan(r, w, h, rad, 0, &a, &b);
        blend_span((int32_t)(y + r), (int32_t)x + a, (int32_t)x + b, rgb,
                   alpha);
    }
}

void gfx_rect_r(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                uint32_t rad, uint32_t rgb)
{
    if (!ok || w < 2 || h < 2)
        return;
    rad = clamp_rad(w, h, rad);
    uint32_t irad = rad ? rad - 1 : 0;
    for (uint32_t r = 0; r < h; r++) {
        int32_t a, b, ia, ib;
        int32_t yy = (int32_t)(y + r);
        rspan(r, w, h, rad, 0, &a, &b);
        if (r == 0 || r == h - 1) {
            fill_span(yy, (int32_t)x + a, (int32_t)x + b, rgb);
            continue;
        }
        rspan(r - 1, w - 2, h - 2, irad, 0, &ia, &ib);
        ia += 1;
        ib += 1;                                  // inner rect sits at +1
        if (ia > a) fill_span(yy, (int32_t)x + a, (int32_t)x + ia, rgb);
        else        fill_span(yy, (int32_t)x + a, (int32_t)x + a + 1, rgb);
        if (ib < b) fill_span(yy, (int32_t)x + ib, (int32_t)x + b, rgb);
        else        fill_span(yy, (int32_t)x + b - 1, (int32_t)x + b, rgb);
    }
}

// soft drop shadow: stacked translucent rings, each wider and fainter,
// offset down-right. Only the part OUTSIDE the window's own plate is
// blended -- the plate is painted over the middle anyway, and skipping it
// is what keeps a full-screen window's shadow nearly free.
void gfx_shadow_r(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rad)
{
    static const int32_t grow[4] = {1, 3, 5, 8};
    static const uint32_t alpha[4] = {60, 40, 24, 12};
    int32_t px0 = (int32_t)(x + rad), px1 = (int32_t)(x + w - rad);
    int32_t py0 = (int32_t)y, py1 = (int32_t)(y + h);
    for (int i = 3; i >= 0; i--) {
        int32_t sx = (int32_t)x - grow[i] + 2;
        int32_t sy = (int32_t)y - grow[i] + 4;
        uint32_t sw = w + 2 * (uint32_t)grow[i];
        uint32_t sh = h + 2 * (uint32_t)grow[i];
        uint32_t sr = clamp_rad(sw, sh, rad + (uint32_t)grow[i]);
        for (uint32_t r = 0; r < sh; r++) {
            int32_t a, b;
            int32_t yy = sy + (int32_t)r;
            rspan(r, sw, sh, sr, 0, &a, &b);
            a += sx;
            b += sx;
            if (yy >= py0 && yy < py1 && px0 < px1) {   // skip under the plate
                blend_span(yy, a, b < px0 ? b : px0, 0x000000, alpha[i]);
                blend_span(yy, a > px1 ? a : px1, b, 0x000000, alpha[i]);
            } else {
                blend_span(yy, a, b, 0x000000, alpha[i]);
            }
        }
    }
}

void gfx_fill_circle(uint32_t cx, uint32_t cy, uint32_t rad, uint32_t rgb)
{
    if (!ok)
        return;
    for (int32_t dy = -(int32_t)rad; dy <= (int32_t)rad; dy++) {
        int32_t s = (int32_t)isqrt(rad * rad - (uint32_t)(dy * dy));
        fill_span((int32_t)cy + dy, (int32_t)cx - s, (int32_t)cx + s + 1, rgb);
    }
}

// --- the software cursor (composited at present time) --------------------------

#define CUR_W 12
#define CUR_H 19

// '#' = outline, '.' = fill, ' ' = see-through
static const char *const cur_img[CUR_H] = {
    "#           ",
    "##          ",
    "#.#         ",
    "#..#        ",
    "#...#       ",
    "#....#      ",
    "#.....#     ",
    "#......#    ",
    "#.......#   ",
    "#........#  ",
    "#.........# ",
    "#......#####",
    "#...#..#    ",
    "#..# #..#   ",
    "#.#  #..#   ",
    "##    #..#  ",
    "#     #..#  ",
    "       #..# ",
    "       ###  ",
};

#define CUR_OUTLINE 0x1C1F26
#define CUR_FILL    0xFFFFFF

static int32_t cur_x, cur_y;
static int cur_on;

void gfx_cursor(int32_t x, int32_t y, int show)
{
    if (cur_on)
        damage(cur_x, cur_y, cur_x + CUR_W, cur_y + CUR_H);
    cur_x = x;
    cur_y = y;
    cur_on = show;
    if (cur_on)
        damage(cur_x, cur_y, cur_x + CUR_W, cur_y + CUR_H);
}

// --- present: back buffer -> framebuffer ----------------------------------------

static inline void put_fb(uint32_t x, uint32_t y, uint32_t rgb)
{
    volatile uint8_t *p = fb + y * fb_pitch + x * bpp_bytes;
    if (bpp_bytes == 4) {
        uint32_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
        *(volatile uint32_t *)p = (r << r_pos) | (g << g_pos) | (b << b_pos);
    } else {
        p[0] = rgb & 0xFF;
        p[1] = (rgb >> 8) & 0xFF;
        p[2] = (rgb >> 16) & 0xFF;
    }
}

void gfx_present(void)
{
    if (!ok || dirty_x0 >= dirty_x1)
        return;
    int32_t x0 = dirty_x0, y0 = dirty_y0, x1 = dirty_x1, y1 = dirty_y1;
    dirty_x0 = dirty_x1 = 0;                       // empty again
    for (int32_t y = y0; y < y1; y++) {
        uint32_t *src = row(y) + x0;
        if (native32) {
            copy_u32((void *)(fb + (uint32_t)y * fb_pitch + (uint32_t)x0 * 4),
                     src, (uint32_t)(x1 - x0));
        } else {
            for (int32_t x = x0; x < x1; x++)
                put_fb((uint32_t)x, (uint32_t)y, src[x - x0]);
        }
    }
    if (!cur_on)
        return;
    for (int32_t r = 0; r < CUR_H; r++) {
        int32_t y = cur_y + r;
        if (y < y0 || y >= y1 || y >= (int32_t)fb_h)
            continue;
        for (int32_t c = 0; c < CUR_W; c++) {
            int32_t x = cur_x + c;
            char k = cur_img[r][c];
            if (k == ' ' || x < x0 || x >= x1 || x >= (int32_t)fb_w)
                continue;
            put_fb((uint32_t)x, (uint32_t)y, k == '#' ? CUR_OUTLINE : CUR_FILL);
        }
    }
}

// 2.2: put a w x h picture on screen at double size (the 3D view renders
// at half resolution: four times fewer pixels to shade, same window size)
void gfx_blit2x(int32_t x, int32_t y, const uint32_t *src, int32_t w, int32_t h)
{
    if (!ok)
        return;
    int32_t X = x, Y = y, W = w * 2, H = h * 2;
    if (!clip_rect(&X, &Y, &W, &H))
        return;
    for (int32_t dy = Y; dy < Y + H; dy++) {
        const uint32_t *s = src + (uint32_t)((dy - y) >> 1) * (uint32_t)w;
        uint32_t *d = row(dy);
        for (int32_t dx = X; dx < X + W; dx++)
            d[dx] = s[(dx - x) >> 1];
    }
}
