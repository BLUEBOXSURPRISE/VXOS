#include "menu.h"
#include "gfx.h"
#include "font.h"
#include "files.h"
#include "logo.h"
#include "version.h"
#include "pcsafe.h"

// The Start menu panel. Rows are rebuilt every time it opens, so a freshly
// downloaded app shows up straight away. Repainting the panel only touches
// the panel's own rectangle (and hover only the two rows that changed).

#define MENU_X        8
#define MENU_W        340
#define MENU_GAP      8               // space above the taskbar
#define MENU_HEAD_H   72
#define MENU_ROW_H    36
#define MENU_FOOT_H   48
#define MENU_RAD      12
#define MENU_MAX_DL   4
#define MENU_MAX_ROWS 18

#define COL_PANEL     0xFFFFFF
#define COL_HEAD      0x1E2433
#define COL_HEAD_TEXT 0xFFFFFF
#define COL_HEAD_SUB  0x9AA3B5
#define COL_TEXT      0x28282E
#define COL_SUB       0x9A9AA4
#define COL_SEL       0xEAF1FF
#define COL_RULE      0xE6E6EC
#define COL_SECTION   0x8A8A92
#define COL_FOOT      0xF5F5F8
#define COL_DOWN_ACC  0x0F766E        // the downloaded-software accent
#define COL_RESTART   0xE5484D

struct mrow {
    uint8_t kind;                     // MENU_APP / MENU_TARGET / MENU_RESTART
    enum app_id app;
    char name[16];
    char sub[28];
    char target[48];
};

static const enum app_id builtin[] = {
    APP_SHELL, APP_FILES, APP_INTERNET, APP_NOTEPAD, APP_PAINT,
    APP_SKYHOP, APP_HOP3D, APP_CODE, APP_MUSIC, APP_FILESAFE, APP_PCSAFE, APP_DOWNLOAD,
    APP_UPDATE, APP_SETTINGS, APP_BOARD,
};
static const char *const builtin_sub[] = {
    "command line", "browse the disk", "browse the web", "write a note",
    "draw pictures", "flap through the gaps", "3D platformer", "edit C++", "pc speaker", "lock files with AES",
    "antivirus", "get packages", "new kernels", "system prefs", "end stuck tasks",
};
#define N_BUILTIN (int)(sizeof builtin / sizeof builtin[0])

static struct mrow rows[MENU_MAX_ROWS];
static int nrows;                     // app + download rows (not restart)
static int ndl;                       // how many of them are downloads
static int up;
static int sel;
static uint32_t work_h;
static enum app_id cur_app;
static char cur_target[48];
static char query[16];                // type-to-search filter
static int qn;

static void copy(char *dst, const char *src, int max)
{
    int i = 0;
    for (; i < max - 1 && src[i]; i++)
        dst[i] = src[i];
    dst[i] = 0;
}

// read one line (trim \r\n and trailing spaces); advances *pp past it
static int next_line(const char **pp, const char *end, char *out, int max)
{
    const char *s = *pp;
    if (s >= end)
        return 0;
    int n = 0;
    while (s < end && s[0] != '\n' && n < max - 1)
        out[n++] = *s++;
    while (s < end && s[0] != '\n')
        s++;
    while (n > 0 && (out[n - 1] == '\r' || out[n - 1] == ' '))
        n--;
    out[n] = 0;
    if (s < end && s[0] == '\n')
        s++;
    *pp = s;
    return 1;
}

static int is_app_manifest(const char *nm)
{
    int len = 0;
    while (nm[len])
        len++;
    return len >= 5 && nm[len - 4] == '.' && nm[len - 3] == 'a' &&
           nm[len - 2] == 'p' && nm[len - 1] == 'p';
}

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

// does the name contain the query (any case)?
static int matches(const char *name)
{
    if (!qn)
        return 1;
    for (int s = 0; name[s]; s++) {
        int i = 0;
        while (i < qn && name[s + i] && lower(name[s + i]) == lower(query[i]))
            i++;
        if (i == qn)
            return 1;
    }
    return 0;
}

static void build_rows(void)
{
    nrows = 0;
    for (int i = 0; i < N_BUILTIN; i++) {
        if (!matches(app_name(builtin[i])))
            continue;
        struct mrow *r = &rows[nrows++];
        r->kind = MENU_APP;
        r->app = builtin[i];
        copy(r->name, app_name(builtin[i]), sizeof r->name);
        copy(r->sub, builtin_sub[i], sizeof r->sub);
        r->target[0] = 0;
    }
    ndl = 0;
    struct fileinfo fi[16];
    int n = files_list_dir("/apps", fi, 16);
    for (int i = 0; i < n && ndl < MENU_MAX_DL; i++) {
        if (fi[i].is_dir || !is_app_manifest(fi[i].name))
            continue;
        char path[80] = "/apps/";
        copy(path + 6, fi[i].name, 70);
        if (!pcsafe_guard(path))
            continue;                      // PCsafe killed a fake app
        uint32_t sz = 0;
        const char *data = files_read(path, &sz);
        if (!data)
            continue;
        const char *p = data, *end = data + sz;
        struct mrow *r = &rows[nrows];
        if (!next_line(&p, end, r->name, sizeof r->name) ||
            !next_line(&p, end, r->target, sizeof r->target) ||
            !r->name[0] || !r->target[0])
            continue;
        if (!next_line(&p, end, r->sub, sizeof r->sub))
            r->sub[0] = 0;
        if (!matches(r->name))
            continue;
        r->kind = MENU_TARGET;
        r->app = APP_COUNT;
        nrows++;
        ndl++;
    }
}

// --- geometry ---------------------------------------------------------------

static int32_t section_h(void) { return ndl ? FONT_H + 12 : 0; }

void menu_bounds(int32_t *x, int32_t *y, int32_t *w, int32_t *h)
{
    int32_t hh = MENU_HEAD_H + nrows * MENU_ROW_H + section_h() + MENU_FOOT_H;
    *x = MENU_X;
    *y = (int32_t)work_h - MENU_GAP - hh;
    *w = MENU_W;
    *h = hh;
}

static int32_t row_y(int i)
{
    int32_t x, y, w, h;
    menu_bounds(&x, &y, &w, &h);
    int32_t ry = y + MENU_HEAD_H + i * MENU_ROW_H;
    if (i >= nrows - ndl)
        ry += section_h();
    return ry;
}

static int32_t foot_y(void)
{
    int32_t x, y, w, h;
    menu_bounds(&x, &y, &w, &h);
    return y + h - MENU_FOOT_H;
}

// --- lifecycle ----------------------------------------------------------------

void menu_init(uint32_t wh)
{
    work_h = wh;
    sel = 0;
}

void menu_show(void)
{
    qn = 0;
    query[0] = 0;
    build_rows();
    up = 1;
    sel = 0;
}

void menu_hide(void)
{
    up = 0;
}

int menu_open(void) { return up; }
enum app_id menu_app(void) { return cur_app; }
const char *menu_target(void) { return cur_target; }

// --- painting -------------------------------------------------------------------

static void paint_row(int i)
{
    int32_t x, y, w, h;
    menu_bounds(&x, &y, &w, &h);
    int32_t ry = row_y(i);
    int on = i == sel;
    gfx_fill_rect((uint32_t)x + 1, (uint32_t)ry, (uint32_t)w - 2, MENU_ROW_H,
                  COL_PANEL);
    if (on)
        gfx_fill_rect_r((uint32_t)x + 8, (uint32_t)ry + 2, (uint32_t)w - 16,
                        MENU_ROW_H - 4, 8, COL_SEL);
    uint32_t acc = rows[i].kind == MENU_APP ? app_accent(rows[i].app)
                                            : COL_DOWN_ACC;
    gfx_fill_rect_r((uint32_t)x + 18, (uint32_t)ry + 6, 24, 24, 7, acc);
    char ch[2] = { rows[i].name[0], 0 };
    gfx_text_fg((uint32_t)x + 26, (uint32_t)ry + 10, ch, 0xFFFFFF);
    gfx_text_fg((uint32_t)x + 54, (uint32_t)ry + 1, rows[i].name, COL_TEXT);
    gfx_text_fg((uint32_t)x + 54, (uint32_t)ry + 18, rows[i].sub, COL_SUB);
}

static void paint_foot(void)
{
    int32_t x, y, w, h;
    menu_bounds(&x, &y, &w, &h);
    int32_t fy = foot_y();
    int on = sel == nrows;
    gfx_fill_rect((uint32_t)x + 1, (uint32_t)fy, (uint32_t)w - 2, 1, COL_RULE);
    gfx_fill_rect((uint32_t)x + 1, (uint32_t)fy + 1, (uint32_t)w - 2,
                  MENU_FOOT_H - MENU_RAD, COL_FOOT);
    gfx_fill_rect_r((uint32_t)x + 1, (uint32_t)(fy + MENU_FOOT_H - 2 * MENU_RAD),
                    (uint32_t)w - 2, 2 * MENU_RAD - 1, MENU_RAD - 1, COL_FOOT);
    uint32_t bx = (uint32_t)(x + w) - 132, by = (uint32_t)fy + 10;
    gfx_fill_rect_r(bx, by, 116, 28, 8, on ? COL_RESTART : 0xFFFFFF);
    gfx_rect_r(bx, by, 116, 28, 8, on ? COL_RESTART : COL_RULE);
    gfx_fill_circle(bx + 16, by + 14, 4, on ? 0xFFFFFF : COL_RESTART);
    gfx_text_fg(bx + 30, by + 6, "Restart", on ? 0xFFFFFF : COL_TEXT);
    if (qn) {
        gfx_text_fg((uint32_t)x + 18, by + 6, "find:", COL_SUB);
        gfx_text_fg((uint32_t)x + 18 + 6 * FONT_W, by + 6, query, COL_TEXT);
    } else if (!nrows) {
        gfx_text_fg((uint32_t)x + 18, by + 6, "type to search", COL_SUB);
    } else {
        gfx_text_fg((uint32_t)x + 18, by + 6, KERNEL_NAME " " OS_VERSION,
                    COL_SUB);
    }
}

void menu_paint(void)
{
    if (!up)
        return;
    int32_t x, y, w, h;
    menu_bounds(&x, &y, &w, &h);
    gfx_shadow_r((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, MENU_RAD);
    gfx_fill_rect_r((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h,
                    MENU_RAD, COL_PANEL);

    // header: the TaskBoard board + the OS name
    gfx_fill_rect_top_r((uint32_t)x, (uint32_t)y, (uint32_t)w, MENU_HEAD_H,
                        MENU_RAD, COL_HEAD);
    logo_draw((uint32_t)x + 18, (uint32_t)y + 16, 40);
    gfx_text_scaled((uint32_t)x + 72, (uint32_t)y + 14, OS_NAME,
                    COL_HEAD_TEXT, 2, 0);
    gfx_text_fg((uint32_t)x + 146, (uint32_t)y + 30, "on " KERNEL_NAME,
                COL_HEAD_SUB);

    for (int i = 0; i < nrows; i++)
        paint_row(i);
    if (ndl)
        gfx_text_fg((uint32_t)x + 18, (uint32_t)row_y(nrows - ndl) -
                    section_h() + 6, "DOWNLOADED", COL_SECTION);
    paint_foot();
    gfx_rect_r((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, MENU_RAD,
               0xD5D5DB);
}

static void paint_sel(int i)
{
    if (i < nrows)
        paint_row(i);
    else
        paint_foot();
}

static void set_sel(int i)
{
    if (i == sel)
        return;
    int old = sel;
    sel = i;
    paint_sel(old);
    paint_sel(sel);
}

// --- input ----------------------------------------------------------------------

int menu_hit(int mx, int my)
{
    int32_t x, y, w, h;
    menu_bounds(&x, &y, &w, &h);
    return up && mx >= x && mx < x + w && my >= y && my < y + h;
}

static int index_at(int mx, int my)
{
    if (!menu_hit(mx, my))
        return -1;
    if (my >= foot_y())
        return nrows;
    for (int i = 0; i < nrows; i++)
        if (my >= row_y(i) && my < row_y(i) + MENU_ROW_H)
            return i;
    return -1;
}

void menu_hover(int mx, int my)
{
    int i = index_at(mx, my);
    if (i >= 0)
        set_sel(i);
}

static int choose(int i)
{
    cur_target[0] = 0;
    cur_app = APP_COUNT;
    if (i == nrows)
        return MENU_RESTART;
    if (i < 0 || i > nrows)
        return MENU_NONE;
    if (rows[i].kind == MENU_APP) {
        cur_app = rows[i].app;
        return MENU_APP;
    }
    copy(cur_target, rows[i].target, sizeof cur_target);
    return MENU_TARGET;
}

int menu_pick(int mx, int my)
{
    return choose(index_at(mx, my));
}

void menu_move(int delta)
{
    int i = sel + delta;
    if (i < 0) i = nrows;                  // wrap round through Restart
    if (i > nrows) i = 0;
    set_sel(i);
}

// type-to-search: letters narrow the list, backspace widens it again.
// Returns 1 if the list changed (the desktop repaints the old + new area).
int menu_type(char c)
{
    if (c == '\b') {
        if (!qn)
            return 0;
        query[--qn] = 0;
    } else if (c >= 32 && c < 127 && qn < (int)sizeof query - 1) {
        query[qn++] = c;
        query[qn] = 0;
    } else {
        return 0;
    }
    build_rows();
    sel = 0;                               // Enter opens the best match
    return 1;
}

int menu_selected(void)
{
    return choose(sel);
}
