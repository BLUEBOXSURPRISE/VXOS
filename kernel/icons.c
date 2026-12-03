#include "icons.h"
#include "gfx.h"
#include "font.h"
#include "files.h"
#include "path.h"
#include "apps.h"
#include "wm.h"
#include "timer.h"
#include "desktop.h"

#define ICON_X0       14
#define ICON_Y0       14
#define ICON_CELL_W   96
#define ICON_CELL_H   92
#define ICON_SZ       48
#define ICON_RAD      12
#define ICON_LABEL_Y  (ICON_SZ + 8)
#define ICON_MAX      40
#define ICON_FILES    24
#define ICON_DBL_MS   400

#define COL_LABEL     0xFFFFFF
#define COL_LABEL_SH  0x0B1530
#define COL_SEL       0xFFFFFF
#define COL_SEL_A     56
#define COL_FILE      0xF4F4F7
#define COL_FILE_INK  0x1E5AA8
#define COL_DIR       0xFFC24A
#define COL_DIR_TAB   0xE6A52C

static const enum app_id shortcuts[] = {
    APP_SHELL, APP_FILES, APP_INTERNET, APP_NOTEPAD, APP_PAINT, APP_SKYHOP,
    APP_FILESAFE, APP_PCSAFE, APP_SETTINGS,
};
#define N_SHORT (int)(sizeof shortcuts / sizeof shortcuts[0])

static struct fileinfo files[ICON_FILES];
static int nfiles;
static int sel = -1;
static uint32_t work_h;

void icons_init(uint32_t wh)
{
    work_h = wh;
    icons_refresh();
}

// VXOS's own housekeeping files stay off the desktop (Files still shows them)
static const char *const hidden[] = {
    "settings.txt", "bookmarks.txt", "history.txt", "apps",
};

static int is_hidden(const char *nm)
{
    for (unsigned h = 0; h < sizeof hidden / sizeof hidden[0]; h++) {
        int i = 0;
        while (nm[i] && nm[i] == hidden[h][i])
            i++;
        if (!nm[i] && !hidden[h][i])
            return 1;
    }
    return 0;
}

void icons_refresh(void)
{
    struct fileinfo all[ICON_FILES];
    int n = files_list_dir("/", all, ICON_FILES);
    nfiles = 0;
    for (int i = 0; i < n; i++)
        if (!is_hidden(all[i].name))
            files[nfiles++] = all[i];
}

static int count(void)
{
    int n = N_SHORT + nfiles;
    return n > ICON_MAX ? ICON_MAX : n;
}

static void cell_xy(int i, uint32_t *x, uint32_t *y)
{
    int per_col = (int)(work_h - ICON_Y0) / ICON_CELL_H;
    if (per_col < 1) per_col = 1;
    *x = ICON_X0 + (uint32_t)(i / per_col) * ICON_CELL_W;
    *y = ICON_Y0 + (uint32_t)(i % per_col) * ICON_CELL_H;
}

static const char *label_of(int i)
{
    return i < N_SHORT ? app_name(shortcuts[i]) : files[i - N_SHORT].name;
}

static void paint_one(int i)
{
    uint32_t x, y;
    cell_xy(i, &x, &y);
    if (i == sel)
        gfx_fill_rect_r_blend(x, y - 4, ICON_CELL_W - 6, ICON_CELL_H - 6, 10,
                              COL_SEL, COL_SEL_A);
    uint32_t ix = x + (ICON_CELL_W - 6 - ICON_SZ) / 2;
    if (i < N_SHORT) {                     // app: accent tile + big initial
        gfx_shadow_r(ix, y, ICON_SZ, ICON_SZ, ICON_RAD);
        gfx_fill_rect_r(ix, y, ICON_SZ, ICON_SZ, ICON_RAD,
                        app_accent(shortcuts[i]));
        char ch[2] = { app_name(shortcuts[i])[0], 0 };
        gfx_text_scaled(ix + (ICON_SZ - 16) / 2, y + (ICON_SZ - 32) / 2, ch,
                        0xFFFFFF, 2, 0);
    } else if (files[i - N_SHORT].is_dir) { // folder
        gfx_fill_rect_r(ix, y + 6, 22, 10, 4, COL_DIR_TAB);
        gfx_fill_rect_r(ix, y + 10, ICON_SZ, ICON_SZ - 12, 6, COL_DIR);
    } else {                                // file: page with folded corner
        gfx_shadow_r(ix + 6, y, ICON_SZ - 12, ICON_SZ, 4);
        gfx_fill_rect_r(ix + 6, y, ICON_SZ - 12, ICON_SZ, 4, COL_FILE);
        gfx_fill_rect(ix + 6 + ICON_SZ - 12 - 10, y, 10, 10, 0xD5D5DB);
        for (uint32_t k = 0; k < 4; k++)
            gfx_fill_rect(ix + 12, y + 16 + k * 7, ICON_SZ - 26 - (k & 1) * 6,
                          2, COL_FILE_INK);
    }

    // label, centred, cut to fit, with a drop shadow so it reads anywhere
    const char *nm = label_of(i);
    char buf[12];
    int n = 0;
    while (nm[n] && n < 11) { buf[n] = nm[n]; n++; }
    if (nm[n]) { buf[9] = '.'; buf[10] = '.'; n = 11; }
    buf[n] = 0;
    uint32_t lx = x + (ICON_CELL_W - 6 - (uint32_t)n * FONT_W) / 2;
    gfx_text_fg(lx + 1, y + ICON_LABEL_Y + 1, buf, COL_LABEL_SH);
    gfx_text_fg(lx, y + ICON_LABEL_Y, buf, COL_LABEL);
}

void icons_paint(void)
{
    for (int i = 0; i < count(); i++)
        paint_one(i);
}

static void damage_cell(int i)
{
    if (i < 0)
        return;
    uint32_t x, y;
    cell_xy(i, &x, &y);
    // the desktop repaints whatever sits in this rect (windows included)
    desktop_repaint_rect((int32_t)x - 4, (int32_t)y - 8, ICON_CELL_W + 4,
                         ICON_CELL_H + 8);
}

void icons_deselect(void)
{
    int old = sel;
    sel = -1;
    damage_cell(old);
}

static void open_icon(int i)
{
    if (i < N_SHORT) {
        if (shortcuts[i] == APP_INTERNET)
            app_set_arg("");
        wm_open(shortcuts[i], 0, 0, 0, 0);
        return;
    }
    struct fileinfo *f = &files[i - N_SHORT];
    if (f->is_dir) {
        wm_open(APP_FILES, 0, 0, 0, 0);
        return;
    }
    char full[PATH_MAX];
    path_resolve("/", f->name, full);
    open_file_window(full);
}

int icons_click(int mx, int my)
{
    int hit = -1;
    for (int i = 0; i < count(); i++) {
        uint32_t x, y;
        cell_xy(i, &x, &y);
        if (mx >= (int)x && mx < (int)(x + ICON_CELL_W - 6) &&
            my >= (int)y - 4 && my < (int)(y + ICON_CELL_H - 10)) {
            hit = i;
            break;
        }
    }
    static uint64_t last_ms;
    static int last = -1;
    uint64_t now = timer_uptime_ms();
    int dbl = hit >= 0 && hit == last && now - last_ms < ICON_DBL_MS;
    last_ms = now;
    last = hit;

    int old = sel;
    sel = hit;
    if (old != sel) {
        damage_cell(old);
        damage_cell(sel);
    }
    if (dbl) {
        last = -1;
        open_icon(hit);
    }
    return hit >= 0;
}
