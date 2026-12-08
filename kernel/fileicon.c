#include "fileicon.h"
#include "gfx.h"
#include "ext.h"

#define COL_DIR      0xFFC24A
#define COL_DIR_TAB  0xE6A52C
#define COL_DIR_LIP  0xFFD77E
#define COL_PAGE     0xFBFBFD
#define COL_PAGE_EDGE 0xC9CBD3
#define COL_FOLD     0xDCDEE5
#define COL_INK      0x1E5AA8
#define COL_CODE     0x2E9E5B
#define COL_PIC_SKY  0x7CC4FF
#define COL_PIC_HILL 0x3FAE5A
#define COL_PIC_SUN  0xFFD24A
#define COL_PROG     0x7A4FD8
#define COL_WEB      0x1E88E5
#define COL_LOCK     0xC99A2E
#define COL_BIN      0x8A93A6
#define COL_BIN_DARK 0x5F6878

static int ends(const char *s, const char *suf)
{
    int n = 0, m = 0;
    while (s[n]) n++;
    while (suf[m]) m++;
    if (m > n)
        return 0;
    for (int i = 0; i < m; i++) {
        char c = s[n - m + i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        if (c != suf[i])
            return 0;
    }
    return 1;
}

enum ficon_kind ficon_kind(const char *name, int is_dir)
{
    if (is_dir)
        return FI_FOLDER;
    if (ends(name, ".png") || ends(name, ".bmp") || ends(name, ".jpg"))
        return FI_IMAGE;
    if (ends(name, ".js") || ends(name, ".app") || ends(name, ".exe") ||
        ends(name, ".bin") || ends(name, ".elf"))
        return FI_PROGRAM;
    if (ends(name, ".html") || ends(name, ".htm"))
        return FI_WEB;
    if (ends(name, ".safe"))
        return FI_LOCKED;
    if (ends(name, ".txt") || ends(name, ".md") || ends(name, ".log"))
        return FI_TEXT;
    if (ext_is_text(name))
        return FI_CODE;
    return FI_OTHER;
}

const char *ficon_type_name(const char *name, int is_dir)
{
    if (is_dir)
        return "File folder";
    if (ends(name, ".txt"))  return "Text document";
    if (ends(name, ".png"))  return "PNG picture";
    if (ends(name, ".js"))   return "JavaScript program";
    if (ends(name, ".app"))  return "VXOS app";
    if (ends(name, ".html") || ends(name, ".htm")) return "Web page";
    if (ends(name, ".safe")) return "FileSafe locked file";
    const struct ext_type *t = ext_lookup(name);
    if (t->ext[0])
        return t->desc;
    return "File";
}

// a sheet of paper with a folded corner; returns the inner left/top/width
static void page(uint32_t x, uint32_t y, uint32_t s)
{
    uint32_t pw = s * 3 / 4, px = x + (s - pw) / 2;
    uint32_t fold = s / 5;
    gfx_fill_rect_r(px, y, pw, s, s / 12 + 1, COL_PAGE);
    gfx_rect_r(px, y, pw, s, s / 12 + 1, COL_PAGE_EDGE);
    gfx_fill_rect(px + pw - fold, y, fold, fold, COL_FOLD);
    gfx_fill_rect(px + pw - fold, y + fold - 1, fold, 1, COL_PAGE_EDGE);
}

static void lines(uint32_t x, uint32_t y, uint32_t s, uint32_t ink, int n)
{
    uint32_t pw = s * 3 / 4, px = x + (s - pw) / 2;
    uint32_t gap = s / 8 > 2 ? s / 8 : 2;
    uint32_t th = s >= 32 ? 2 : 1;
    for (int i = 0; i < n; i++) {
        uint32_t ly = y + s / 3 + (uint32_t)i * gap;
        if (ly + th >= y + s - s / 10)
            break;
        uint32_t lw = (pw - s / 4) - ((i & 1) ? s / 8 : 0);
        gfx_fill_rect(px + s / 8, ly, lw, th, ink);
    }
}

static void folder(uint32_t x, uint32_t y, uint32_t s)
{
    uint32_t top = y + s / 8;
    gfx_fill_rect_r(x + s / 16, top, s * 7 / 16, s / 5, s / 16 + 1, COL_DIR_TAB);
    gfx_fill_rect_r(x, top + s / 10, s, s * 3 / 4, s / 10 + 1, COL_DIR);
    gfx_fill_rect(x + s / 16, top + s / 10 + s / 8, s - s / 8, 1 + s / 32,
                  COL_DIR_LIP);
}

static void picture(uint32_t x, uint32_t y, uint32_t s)
{
    uint32_t fy = y + s / 8, fh = s * 3 / 4;
    gfx_fill_rect_r(x, fy, s, fh, s / 12 + 1, 0xFFFFFF);
    gfx_rect_r(x, fy, s, fh, s / 12 + 1, COL_PAGE_EDGE);
    uint32_t in = s / 12 + 1;
    gfx_fill_rect(x + in, fy + in, s - 2 * in, fh - 2 * in, COL_PIC_SKY);
    gfx_fill_circle(x + s * 2 / 3, fy + fh / 3, s / 10 + 1, COL_PIC_SUN);
    // two hills: stacked spans narrowing to a peak
    uint32_t base = fy + fh - in;
    for (uint32_t r = 0; r < fh / 2; r++) {
        uint32_t half = r * 3 / 4;
        uint32_t cx = x + s / 3;
        uint32_t yy = base - fh / 2 + r;
        uint32_t x0 = cx > half ? cx - half : x + in;
        if (x0 < x + in) x0 = x + in;
        uint32_t x1 = cx + half;
        if (x1 > x + s - in) x1 = x + s - in;
        if (x1 > x0)
            gfx_fill_rect(x0, yy, x1 - x0, 1, COL_PIC_HILL);
    }
}

static void program(uint32_t x, uint32_t y, uint32_t s)
{
    gfx_fill_rect_r(x + s / 8, y + s / 8, s * 3 / 4, s * 3 / 4, s / 6, COL_PROG);
    uint32_t c = x + s / 2, m = y + s / 2, a = s / 6;
    for (uint32_t i = 0; i <= a; i++) {              // a white play arrow
        uint32_t h = a - i;
        gfx_fill_rect(c - a / 2 + i, m - h, 1, 2 * h + 1, 0xFFFFFF);
    }
}

static void web(uint32_t x, uint32_t y, uint32_t s)
{
    page(x, y, s);
    uint32_t r = s / 5 + 1;
    uint32_t cx = x + s / 2, cy = y + s * 3 / 5;
    gfx_fill_circle(cx, cy, r, COL_WEB);
    gfx_fill_rect(cx - r, cy, 2 * r, 1, 0xFFFFFF);
    gfx_fill_rect(cx, cy - r, 1, 2 * r, 0xFFFFFF);
}

static void locked(uint32_t x, uint32_t y, uint32_t s)
{
    page(x, y, s);
    uint32_t bw = s * 3 / 8, bh = s / 4;
    uint32_t bx = x + (s - bw) / 2, by = y + s / 2;
    uint32_t r = bw / 3;
    gfx_fill_circle(bx + bw / 2, by, r, COL_LOCK);
    gfx_fill_circle(bx + bw / 2, by, r > 2 ? r - 2 : 0, COL_PAGE);
    gfx_fill_rect_r(bx, by, bw, bh, 2, COL_LOCK);
}

static void bin(uint32_t x, uint32_t y, uint32_t s, int full)
{
    uint32_t bw = s * 5 / 8, bx = x + (s - bw) / 2;
    gfx_fill_rect_r(bx - s / 16, y + s / 6, bw + s / 8, s / 10 + 1, 2,
                    COL_BIN_DARK);
    gfx_fill_rect_r(bx, y + s / 4, bw, s * 5 / 8, s / 10, COL_BIN);
    for (int i = 1; i < 4; i++)
        gfx_fill_rect(bx + bw * (uint32_t)i / 4, y + s / 3, 1 + s / 48,
                      s / 2 - s / 12, COL_BIN_DARK);
    if (full) {                           // paper peeking over the rim
        gfx_fill_rect(bx + bw / 5, y + s / 16, bw / 3, s / 8, COL_PAGE);
        gfx_fill_rect(bx + bw / 2, y + s / 12, bw / 3, s / 10, 0xFFF3C4);
    }
}

void ficon_draw(uint32_t x, uint32_t y, uint32_t s, enum ficon_kind k)
{
    switch (k) {
    case FI_FOLDER:     folder(x, y, s); break;
    case FI_IMAGE:      picture(x, y, s); break;
    case FI_PROGRAM:    program(x, y, s); break;
    case FI_WEB:        web(x, y, s); break;
    case FI_LOCKED:     locked(x, y, s); break;
    case FI_TEXT:       page(x, y, s); lines(x, y, s, COL_INK, 5); break;
    case FI_CODE:       page(x, y, s); lines(x, y, s, COL_CODE, 5); break;
    case FI_TRASH:      bin(x, y, s, 0); break;
    case FI_TRASH_FULL: bin(x, y, s, 1); break;
    default:            page(x, y, s); break;
    }
}
