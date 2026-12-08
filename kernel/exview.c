#include "exint.h"
#include "gfx.h"
#include "font.h"
#include "fileicon.h"
#include "fsops.h"
#include "rtc.h"
#include "store.h"
#include "ramfs.h"

// File Explorer: layout, painting and hit testing. Everything is drawn
// from the explorer's state; explorer.c never draws.

#define COL_BG        0xFFFFFF
#define COL_TOP       0xF3F4F7
#define COL_SIDE      0xF6F7F9
#define COL_LINE      0xE1E3E8
#define COL_TEXT      0x22252B
#define COL_SOFT      0x6B7180
#define COL_FAINT     0xA3A8B3
#define COL_ACCENT    0x1E5AA8
#define COL_SEL       0xCFE3FA
#define COL_SEL_EDGE  0x8DB8EA
#define COL_CURSOR    0x6A9FDB
#define COL_HOVER     0xE8F1FC
#define COL_BTN       0xFFFFFF
#define COL_BTN_EDGE  0xD3D6DD
#define COL_DROP      0xFFE9A8
#define COL_DANGER    0xD93A3A
#define COL_BAR_BG    0xE4E7EC
#define COL_BAR       0x2F80ED
#define COL_SCROLL    0xC4C8D0
#define COL_DIM       0x1C1F26
#define COL_PANEL     0xFFFFFF

static int slen(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

// copy s into out cut to max chars, ending in ".." when it didn't fit
static void fit(const char *s, int max, char *out)
{
    int n = slen(s);
    if (max < 3)
        max = 3;
    if (n <= max) {
        for (int i = 0; i <= n; i++)
            out[i] = s[i];
        return;
    }
    for (int i = 0; i < max - 2; i++)
        out[i] = s[i];
    out[max - 2] = '.';
    out[max - 1] = '.';
    out[max] = 0;
}

void ex_fmt_size(uint32_t n, char *out)
{
    const char *unit;
    uint32_t whole, tenth;
    if (n < 1024) {
        int k = 0;
        char d[12];
        int dn = 0;
        uint32_t v = n;
        do { d[dn++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (dn) out[k++] = d[--dn];
        const char *b = n == 1 ? " byte" : " bytes";
        for (int i = 0; b[i]; i++) out[k++] = b[i];
        out[k] = 0;
        return;
    }
    if (n < 1024 * 1024) {
        unit = " KB";
        whole = n / 1024;
        tenth = (n % 1024) * 10 / 1024;
    } else {
        unit = " MB";
        whole = n / (1024 * 1024);
        tenth = (n % (1024 * 1024)) * 10 / (1024 * 1024);
    }
    int k = 0;
    char d[12];
    int dn = 0;
    uint32_t v = whole;
    do { d[dn++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (dn) out[k++] = d[--dn];
    if (whole < 100) {
        out[k++] = '.';
        out[k++] = (char)('0' + tenth);
    }
    for (int i = 0; unit[i]; i++) out[k++] = unit[i];
    out[k] = 0;
}

static int is_dir_path(const char *a, const char *b)
{
    for (int i = 0; ; i++) {
        if (a[i] != b[i])
            return 0;
        if (!a[i])
            return 1;
    }
}

// --- places -------------------------------------------------------------------

static const struct ex_place all_places[] = {
    { "Desktop",     "/" },
    { "Documents",   FS_DOCUMENTS },
    { "Pictures",    FS_PICTURES },
    { "Downloads",   FS_DOWNLOADS },
    { "Apps",        "/apps" },
    { "Recycle Bin", FS_TRASH },
};

int ex_places(const struct ex_place **out)
{
    static struct ex_place live[EX_PLACES];
    int n = 0;
    for (unsigned i = 0; i < sizeof all_places / sizeof all_places[0]; i++) {
        const char *p = all_places[i].path;
        if (p[1] && !ramfs_exists(p) && p[1] != '.')
            continue;                   // e.g. no /apps yet
        live[n++] = all_places[i];
    }
    *out = live;
    return n;
}

// --- geometry -------------------------------------------------------------------

void ex_content(const struct explorer *e, uint32_t *x, uint32_t *y,
                uint32_t *w, uint32_t *h)
{
    *x = e->bx + EX_SIDE_W;
    *y = e->by + EX_TOP_H + EX_CMD_H + (e->view == EX_DETAILS ? EX_HEAD_H : 0);
    *w = e->bw > EX_SIDE_W + EX_SCROLL_W ? e->bw - EX_SIDE_W - EX_SCROLL_W : 0;
    uint32_t used = EX_TOP_H + EX_CMD_H + EX_STATUS_H +
                    (e->view == EX_DETAILS ? EX_HEAD_H : 0);
    *h = e->bh > used ? e->bh - used : 0;
}

int ex_cols(const struct explorer *e)
{
    uint32_t cx, cy, cw, ch;
    ex_content(e, &cx, &cy, &cw, &ch);
    if (e->view == EX_DETAILS)
        return 1;
    int c = (int)((cw > 16 ? cw - 16 : 0) / EX_CELL_W);
    return c < 1 ? 1 : c;
}

void ex_item_rect(const struct explorer *e, int i, int32_t *x, int32_t *y,
                  int32_t *w, int32_t *h)
{
    uint32_t cx, cy, cw, ch;
    ex_content(e, &cx, &cy, &cw, &ch);
    if (e->view == EX_DETAILS) {
        *x = (int32_t)cx + 4;
        *y = (int32_t)cy + 4 + i * EX_ROW_H - e->scroll;
        *w = (int32_t)cw - 8;
        *h = EX_ROW_H;
        return;
    }
    int cols = ex_cols(e);
    *x = (int32_t)cx + 10 + (i % cols) * EX_CELL_W;
    *y = (int32_t)cy + 10 + (i / cols) * EX_CELL_H - e->scroll;
    *w = EX_CELL_W - 6;
    *h = EX_CELL_H - 6;
}

int32_t ex_content_height(const struct explorer *e)
{
    if (e->view == EX_DETAILS)
        return 8 + e->n * EX_ROW_H;
    int cols = ex_cols(e);
    return 20 + ((e->n + cols - 1) / cols) * EX_CELL_H;
}

// details columns, right to left: size, type, date; name takes the rest
static void columns(const struct explorer *e, uint32_t *date_x,
                    uint32_t *type_x, uint32_t *size_x, int *show_type)
{
    uint32_t cx, cy, cw, ch;
    ex_content(e, &cx, &cy, &cw, &ch);
    *show_type = cw >= 600;
    *size_x = cx + cw - 96;
    *type_x = *size_x - (*show_type ? 176 : 0);
    *date_x = *type_x - 172;
}

const char *ex_cmd_label(enum ex_cmd c)
{
    switch (c) {
    case CMD_NEWFOLDER: return "New folder";
    case CMD_NEWFILE:   return "New file";
    case CMD_CUT:       return "Cut";
    case CMD_COPY:      return "Copy";
    case CMD_PASTE:     return "Paste";
    case CMD_RENAME:    return "Rename";
    case CMD_DELETE:    return "Delete";
    case CMD_RESTORE:   return "Restore";
    case CMD_PURGE:     return "Delete forever";
    case CMD_EMPTY:     return "Empty Recycle Bin";
    case CMD_VIEW:      return "View";
    default:            return "";
    }
}

int ex_cmd_enabled(const struct explorer *e, enum ex_cmd c)
{
    int ns = ex_nsel(e);
    switch (c) {
    case CMD_CUT: case CMD_COPY: case CMD_DELETE: case CMD_RESTORE:
    case CMD_PURGE:
        return ns > 0;
    case CMD_RENAME:
        return ns == 1;
    case CMD_PASTE:
        return fs_clip_count() > 0 && !e->qn;
    case CMD_EMPTY:
        return e->n > 0;
    case CMD_NEWFOLDER: case CMD_NEWFILE:
        return !e->qn;
    default:
        return 1;
    }
}

static void build_cmds(struct explorer *e)
{
    e->ncmds = 0;
    if (ex_in_trash(e)) {
        e->cmds[e->ncmds++] = CMD_RESTORE;
        e->cmds[e->ncmds++] = CMD_PURGE;
        e->cmds[e->ncmds++] = CMD_EMPTY;
    } else {
        e->cmds[e->ncmds++] = CMD_NEWFOLDER;
        e->cmds[e->ncmds++] = CMD_NEWFILE;
        e->cmds[e->ncmds++] = CMD_CUT;
        e->cmds[e->ncmds++] = CMD_COPY;
        e->cmds[e->ncmds++] = CMD_PASTE;
        e->cmds[e->ncmds++] = CMD_RENAME;
        e->cmds[e->ncmds++] = CMD_DELETE;
    }
    e->cmds[e->ncmds++] = CMD_VIEW;
    uint32_t x = e->bx + 12;
    for (int i = 0; i < e->ncmds; i++) {
        const char *l = e->cmds[i] == CMD_VIEW
            ? (e->view == EX_ICONS ? "Details view" : "Icons view")
            : ex_cmd_label(e->cmds[i]);
        uint32_t w = (uint32_t)slen(l) * FONT_W + 24;
        if (e->cmds[i] == CMD_VIEW) {
            e->cmd_x1[i] = e->bx + e->bw - 12;
            e->cmd_x0[i] = e->cmd_x1[i] - w;
            if (e->cmd_x0[i] < x)       // too narrow: hide the toggle
                e->cmd_x0[i] = e->cmd_x1[i] = 0;
        } else {
            e->cmd_x0[i] = x;
            e->cmd_x1[i] = x + w;
            x += w + 6;
            if (e->cmds[i] == CMD_NEWFILE || e->cmds[i] == CMD_PASTE)
                x += 10;                // groups: new | clipboard | edit
        }
    }
}

static void build_crumbs(struct explorer *e, uint32_t x0, uint32_t x1)
{
    // "Desktop > Documents > school": every folder on the way
    e->ncrumbs = 0;
    const char *d = e->dir;
    e->crumb_path[0][0] = '/';
    e->crumb_path[0][1] = 0;
    e->ncrumbs = 1;
    for (int i = 1; d[i - 1] && e->ncrumbs < EX_CRUMBS; i++)
        if (d[i] == '/' || (!d[i] && i > 1)) {
            int k = 0;
            for (; k < i && k < PATH_MAX - 1; k++)
                e->crumb_path[e->ncrumbs][k] = d[k];
            e->crumb_path[e->ncrumbs][k] = 0;
            e->ncrumbs++;
            if (!d[i])
                break;
        }
    uint32_t x = x0 + 12;
    for (int i = 0; i < e->ncrumbs; i++) {
        const char *nm = i == 0 ? "Desktop" :
            is_dir_path(e->crumb_path[i], FS_TRASH) ? "Recycle Bin" :
            ex_base(e->crumb_path[i]);
        int nl = slen(nm);
        if (nl > 18) nl = 18;
        e->crumb_x0[i] = x;
        e->crumb_x1[i] = x + (uint32_t)nl * FONT_W;
        x = e->crumb_x1[i] + 24;
        if (e->crumb_x1[i] > x1)
            e->crumb_x1[i] = x1;
    }
}

// --- painting ------------------------------------------------------------------

static void button(uint32_t x0, uint32_t x1, uint32_t y, uint32_t h,
                   const char *label, int enabled, int danger)
{
    if (x1 <= x0)
        return;
    gfx_fill_rect_r(x0, y, x1 - x0, h, 8, COL_BTN);
    gfx_rect_r(x0, y, x1 - x0, h, 8, COL_BTN_EDGE);
    uint32_t col = !enabled ? COL_FAINT : danger ? COL_DANGER : COL_TEXT;
    gfx_text_fg(x0 + 12, y + (h - FONT_H) / 2, label, col);
}

static void round_btn(uint32_t cx, uint32_t cy, int dir, int enabled)
{
    gfx_fill_circle(cx, cy, 14, enabled ? 0xFFFFFF : COL_TOP);
    uint32_t col = enabled ? COL_TEXT : COL_FAINT;
    for (int i = 0; i < 6; i++) {         // a chevron pointing dir
        if (dir == 0) {                   // left
            gfx_fill_rect(cx - 3 + (uint32_t)i, cy - (uint32_t)i, 2, 1, col);
            gfx_fill_rect(cx - 3 + (uint32_t)i, cy + (uint32_t)i, 2, 1, col);
        } else if (dir == 1) {            // right
            gfx_fill_rect(cx + 3 - (uint32_t)i, cy - (uint32_t)i, 2, 1, col);
            gfx_fill_rect(cx + 3 - (uint32_t)i, cy + (uint32_t)i, 2, 1, col);
        } else {                          // up
            gfx_fill_rect(cx - (uint32_t)i, cy - 3 + (uint32_t)i, 1, 2, col);
            gfx_fill_rect(cx + (uint32_t)i, cy - 3 + (uint32_t)i, 1, 2, col);
        }
    }
}

static void top_bar(struct explorer *e)
{
    uint32_t x = e->bx, y = e->by, w = e->bw;
    gfx_fill_rect(x, y, w, EX_TOP_H, COL_TOP);
    uint32_t cy = y + EX_TOP_H / 2;
    round_btn(x + 24, cy, 0, e->nback > 0);
    round_btn(x + 58, cy, 1, e->nfwd > 0);
    round_btn(x + 92, cy, 2, !(e->dir[0] == '/' && !e->dir[1]));

    // address bar
    uint32_t ax0 = x + 118;
    uint32_t sx0 = w > EX_SEARCH_W + 300 ? x + w - EX_SEARCH_W - 12 : x + w - 12;
    uint32_t ax1 = sx0 > ax0 + 40 ? sx0 - 10 : ax0 + 40;
    gfx_fill_rect_r(ax0, y + 8, ax1 - ax0, EX_TOP_H - 16, 8, 0xFFFFFF);
    gfx_rect_r(ax0, y + 8, ax1 - ax0, EX_TOP_H - 16, 8, COL_BTN_EDGE);
    gfx_clip_push((int32_t)ax0, (int32_t)y, (int32_t)(ax1 - ax0 - 8),
                  EX_TOP_H);
    uint32_t ty = y + (EX_TOP_H - FONT_H) / 2;
    if (e->qn) {
        char msg[80] = "Search results in ";
        int k = slen(msg);
        const char *nm = e->dir[1] ? ex_base(e->dir) : "Desktop";
        for (int i = 0; nm[i] && k < 78; i++) msg[k++] = nm[i];
        msg[k] = 0;
        gfx_text_fg(ax0 + 12, ty, msg, COL_TEXT);
        e->ncrumbs = 0;
    } else {
        build_crumbs(e, ax0, ax1);
        for (int i = 0; i < e->ncrumbs; i++) {
            char nm[20];
            const char *full = i == 0 ? "Desktop" :
                is_dir_path(e->crumb_path[i], FS_TRASH) ? "Recycle Bin" :
                ex_base(e->crumb_path[i]);
            fit(full, 18, nm);
            int last = i == e->ncrumbs - 1;
            gfx_text_fg(e->crumb_x0[i], ty, nm, last ? COL_TEXT : COL_SOFT);
            if (!last)
                gfx_text_fg(e->crumb_x1[i] + 8, ty, ">", COL_FAINT);
        }
    }
    gfx_clip_pop();

    // search box
    if (sx0 + 40 < x + w) {
        uint32_t sw = x + w - 12 - sx0;
        gfx_fill_rect_r(sx0, y + 8, sw, EX_TOP_H - 16, 15, 0xFFFFFF);
        gfx_rect_r(sx0, y + 8, sw, EX_TOP_H - 16, 15,
                   e->search_on ? COL_ACCENT : COL_BTN_EDGE);
        gfx_fill_circle(sx0 + 18, cy - 2, 5, COL_SOFT);
        gfx_fill_circle(sx0 + 18, cy - 2, 3, 0xFFFFFF);
        gfx_fill_rect(sx0 + 21, cy + 2, 3, 3, COL_SOFT);
        char q[EX_QUERY + 2];
        int k = 0;
        for (; k < e->qn; k++) q[k] = e->query[k];
        if (e->search_on) q[k++] = '_';
        q[k] = 0;
        char shown[32];
        if (k) {
            int maxc = (int)(sw - 44) / FONT_W;
            fit(k > maxc ? q + (k - maxc) : q, maxc, shown);
            gfx_text_fg(sx0 + 32, ty, shown, COL_TEXT);
        } else {
            gfx_text_fg(sx0 + 32, ty, "Search", COL_FAINT);
        }
    }
    gfx_fill_rect(x, y + EX_TOP_H - 1, w, 1, COL_LINE);
}

static void cmd_bar(struct explorer *e)
{
    uint32_t y = e->by + EX_TOP_H;
    gfx_fill_rect(e->bx, y, e->bw, EX_CMD_H, COL_BG);
    build_cmds(e);
    for (int i = 0; i < e->ncmds; i++) {
        enum ex_cmd c = e->cmds[i];
        const char *l = c == CMD_VIEW
            ? (e->view == EX_ICONS ? "Details view" : "Icons view")
            : ex_cmd_label(c);
        button(e->cmd_x0[i], e->cmd_x1[i], y + 6, EX_CMD_H - 12, l,
               ex_cmd_enabled(e, c), c == CMD_PURGE || c == CMD_EMPTY);
    }
    gfx_fill_rect(e->bx, y + EX_CMD_H - 1, e->bw, 1, COL_LINE);
}

static void sidebar(struct explorer *e)
{
    uint32_t x = e->bx, y = e->by + EX_TOP_H + EX_CMD_H;
    uint32_t h = e->bh - EX_TOP_H - EX_CMD_H - EX_STATUS_H;
    gfx_fill_rect(x, y, EX_SIDE_W, h, COL_SIDE);
    gfx_fill_rect(x + EX_SIDE_W - 1, y, 1, h, COL_LINE);
    const struct ex_place *pl;
    e->nplaces = ex_places(&pl);
    for (int i = 0; i < e->nplaces; i++) {
        uint32_t ry = y + 10 + (uint32_t)i * 36;
        if (ry + 32 > y + h)
            break;
        int here = !e->qn && is_dir_path(e->dir, pl[i].path);
        int drop = e->dragging && e->drop_kind == HIT_PLACE && e->drop_idx == i;
        if (drop)
            gfx_fill_rect_r(x + 8, ry, EX_SIDE_W - 16, 32, 8, COL_DROP);
        else if (here)
            gfx_fill_rect_r(x + 8, ry, EX_SIDE_W - 16, 32, 8, COL_SEL);
        enum ficon_kind k = FI_FOLDER;
        if (pl[i].path[1] == '.') {
            k = FI_TRASH;
            const char *nm;
            uint32_t sz;
            int d;
            for (int j = 0; ramfs_enum(j, &nm, &sz, &d); j++)
                if (fs_in_trash(nm) && nm[7] == '/' && nm[8] != '.') {
                    k = FI_TRASH_FULL;
                    break;
                }
        }
        ficon_draw(x + 18, ry + 6, 20, k);
        gfx_text_fg(x + 48, ry + 8, pl[i].label, here ? COL_ACCENT : COL_TEXT);
    }

    // disk space at the foot
    if (h > 80 + (uint32_t)e->nplaces * 36) {
        uint32_t fy = y + h - 58;
        uint32_t used = ramfs_bytes(), cap = store_capacity();
        char a[16], b[16], line[48];
        ex_fmt_size(used, a);
        ex_fmt_size(cap, b);
        int k = 0;
        for (int i = 0; a[i]; i++) line[k++] = a[i];
        const char *of = " of ";
        for (int i = 0; of[i]; i++) line[k++] = of[i];
        for (int i = 0; b[i]; i++) line[k++] = b[i];
        line[k] = 0;
        gfx_text_fg(x + 14, fy, "Disk (DR1)", COL_SOFT);
        uint32_t bw = EX_SIDE_W - 28;
        gfx_fill_rect_r(x + 14, fy + 22, bw, 8, 4, COL_BAR_BG);
        uint32_t fw = cap ? (uint32_t)((uint64_t)bw * used / cap) : 0;
        if (fw > bw) fw = bw;
        if (fw < 8 && used) fw = 8;
        gfx_fill_rect_r(x + 14, fy + 22, fw, 8, 4,
                        used * 10 > cap * 9 ? COL_DANGER : COL_BAR);
        gfx_text_fg(x + 14, fy + 34, line, COL_SOFT);
    }
}

static void draw_thumb(const struct explorer *e, int t, uint32_t x, uint32_t y)
{
    uint32_t tw = e->thumb_w[t], th = e->thumb_h[t];
    uint32_t ox = x + (EX_THUMB - tw) / 2, oy = y + (EX_THUMB - th) / 2;
    gfx_fill_rect(ox - 1, oy - 1, tw + 2, th + 2, COL_LINE);
    const uint32_t *px = e->thumbs[t];
    for (uint32_t j = 0; j < th; j++)
        for (uint32_t i = 0; i < tw; i++)
            gfx_pixel(ox + i, oy + j, px[j * EX_THUMB + i]);
}

static void item_icon(const struct explorer *e, const struct ex_item *it,
                      uint32_t x, uint32_t y, uint32_t s)
{
    if (s == EX_THUMB && it->thumb >= 0) {
        draw_thumb(e, it->thumb, x, y);
        return;
    }
    ficon_draw(x, y, s, ficon_kind(ex_base(it->path), it->is_dir));
}

static void rename_box(const struct explorer *e, uint32_t x, uint32_t y,
                       uint32_t w)
{
    gfx_fill_rect(x, y, w, FONT_H + 6, 0xFFFFFF);
    gfx_rect(x, y, w, FONT_H + 6, COL_ACCENT);
    int maxc = (int)(w - 8) / FONT_W - 1;
    int start = e->edit_cur > maxc ? e->edit_cur - maxc : 0;
    int stem = ex_edit_stem(e);
    for (int i = start; i < e->edit_n && i - start < maxc + 1; i++) {
        uint32_t cx = x + 4 + (uint32_t)(i - start) * FONT_W;
        int hi = e->edit_all && i < stem;
        if (hi)
            gfx_fill_rect(cx, y + 2, FONT_W, FONT_H + 2, COL_ACCENT);
        gfx_char_fg(cx, y + 3, e->edit[i], hi ? 0xFFFFFF : COL_TEXT);
    }
    if (!e->edit_all)                     // the caret
        gfx_fill_rect(x + 4 + (uint32_t)(e->edit_cur - start) * FONT_W,
                      y + 3, 1, FONT_H, COL_TEXT);
}

static void icons_view(struct explorer *e)
{
    for (int i = 0; i < e->n; i++) {
        int32_t x, y, w, h;
        ex_item_rect(e, i, &x, &y, &w, &h);
        if (y + h < (int32_t)e->by || y > (int32_t)(e->by + e->bh))
            continue;
        const struct ex_item *it = &e->items[i];
        int drop = e->dragging && e->drop_kind == HIT_ITEM && e->drop_idx == i;
        if (drop)
            gfx_fill_rect_r((uint32_t)x, (uint32_t)y, (uint32_t)w,
                            (uint32_t)h, 8, COL_DROP);
        else if (it->sel) {
            gfx_fill_rect_r((uint32_t)x, (uint32_t)y, (uint32_t)w,
                            (uint32_t)h, 8, COL_SEL);
            gfx_rect_r((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h,
                       8, COL_SEL_EDGE);
        } else if (i == e->cursor && e->n > 1)
            gfx_rect_r((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h,
                       8, COL_HOVER);
        item_icon(e, it, (uint32_t)x + ((uint32_t)w - EX_THUMB) / 2,
                  (uint32_t)y + 8, EX_THUMB);
        uint32_t ly = (uint32_t)y + 8 + EX_THUMB + 10;
        if (e->mode == MODE_RENAME && e->edit_item == i) {
            rename_box(e, (uint32_t)x + 2, ly - 3, (uint32_t)w - 4);
            continue;
        }
        char nm[16];
        fit(ex_base(it->path), 12, nm);
        uint32_t tw = (uint32_t)slen(nm) * FONT_W;
        gfx_text_fg((uint32_t)x + ((uint32_t)w - tw) / 2, ly, nm, COL_TEXT);
    }
}

static void when(uint32_t mtime, char *out)
{
    rtc_format(mtime, out);
}

static void details_view(struct explorer *e)
{
    uint32_t cx, cy, cw, ch;
    ex_content(e, &cx, &cy, &cw, &ch);
    uint32_t dx, tx, sx;
    int show_type;
    columns(e, &dx, &tx, &sx, &show_type);

    // headers (outside the scrolled clip)
    gfx_clip_pop();
    uint32_t hy = cy - EX_HEAD_H;
    gfx_fill_rect(cx, hy, cw + EX_SCROLL_W, EX_HEAD_H, COL_BG);
    static const char *const heads[4] = { "Name", "Date modified", "Type",
                                          "Size" };
    uint32_t hx[4] = { cx + 40, dx, tx, sx };
    for (int c = 0; c < 4; c++) {
        if (c == 2 && !show_type)
            continue;
        int on = (int)e->sort == (c == 0 ? SORT_NAME : c == 1 ? SORT_DATE :
                                  c == 2 ? SORT_TYPE : SORT_SIZE);
        gfx_text_fg(hx[c], hy + 7, heads[c], on ? COL_ACCENT : COL_SOFT);
        if (on) {                         // a little sort arrow
            uint32_t ax = hx[c] + (uint32_t)slen(heads[c]) * FONT_W + 8;
            for (int i = 0; i < 4; i++) {
                uint32_t yy = e->sort_desc ? hy + 12 + (uint32_t)i
                                           : hy + 15 - (uint32_t)i;
                gfx_fill_rect(ax + (uint32_t)i, yy, 7 - 2 * (uint32_t)i, 1,
                              COL_ACCENT);
            }
        }
    }
    gfx_fill_rect(cx, hy + EX_HEAD_H - 1, cw + EX_SCROLL_W, 1, COL_LINE);
    gfx_clip_push((int32_t)cx, (int32_t)cy, (int32_t)(cw + EX_SCROLL_W),
                  (int32_t)ch);

    int name_chars = (int)(dx - (cx + 40) - 16) / FONT_W;
    for (int i = 0; i < e->n; i++) {
        int32_t x, y, w, h;
        ex_item_rect(e, i, &x, &y, &w, &h);
        if (y + h < (int32_t)cy || y > (int32_t)(cy + ch))
            continue;
        const struct ex_item *it = &e->items[i];
        int drop = e->dragging && e->drop_kind == HIT_ITEM && e->drop_idx == i;
        if (drop)
            gfx_fill_rect_r((uint32_t)x, (uint32_t)y, (uint32_t)w,
                            (uint32_t)h - 2, 6, COL_DROP);
        else if (it->sel)
            gfx_fill_rect_r((uint32_t)x, (uint32_t)y, (uint32_t)w,
                            (uint32_t)h - 2, 6, COL_SEL);
        else if (i == e->cursor && e->n > 1)
            gfx_rect_r((uint32_t)x, (uint32_t)y, (uint32_t)w,
                       (uint32_t)h - 2, 6, COL_HOVER);
        uint32_t ty = (uint32_t)y + (EX_ROW_H - 2 - FONT_H) / 2;
        item_icon(e, it, (uint32_t)x + 8, (uint32_t)y + 3, 20);
        if (e->mode == MODE_RENAME && e->edit_item == i)
            rename_box(e, cx + 38, ty - 3, dx - cx - 48);
        else {
            char nm[64];
            const char *full = e->qn ? it->path : ex_base(it->path);
            fit(full, name_chars < 60 ? name_chars : 60, nm);
            gfx_text_fg(cx + 40, ty, nm, COL_TEXT);
        }
        char buf[64];
        when(it->mtime, buf);
        gfx_text_fg(dx, ty, buf, COL_SOFT);
        if (show_type) {
            if (ex_in_trash(e) && fs_trash_origin(ex_base(it->path), buf)) {
                char from[64] = "From ";
                char dir[PATH_MAX];
                path_parent(buf, dir);
                const char *dn = dir[1] ? ex_base(dir) : "Desktop";
                int k = 5;
                for (int j = 0; dn[j] && k < 21; j++) from[k++] = dn[j];
                from[k] = 0;
                gfx_text_fg(tx, ty, from, COL_SOFT);
            } else {
                fit(ficon_type_name(ex_base(it->path), it->is_dir), 20, buf);
                gfx_text_fg(tx, ty, buf, COL_SOFT);
            }
        }
        if (!it->is_dir) {
            ex_fmt_size(it->size, buf);
            gfx_text_fg(sx + 90 - (uint32_t)slen(buf) * FONT_W - 8, ty, buf,
                        COL_SOFT);
        }
    }
}

static void empty_note(struct explorer *e)
{
    uint32_t cx, cy, cw, ch;
    ex_content(e, &cx, &cy, &cw, &ch);
    const char *msg = e->qn ? "No files match your search." :
                      ex_in_trash(e) ? "The Recycle Bin is empty." :
                      "This folder is empty.";
    uint32_t tw = (uint32_t)slen(msg) * FONT_W;
    gfx_text_fg(cx + (cw > tw ? (cw - tw) / 2 : 0), cy + 40, msg, COL_FAINT);
}

static void scrollbar(struct explorer *e)
{
    uint32_t cx, cy, cw, ch;
    ex_content(e, &cx, &cy, &cw, &ch);
    int32_t total = ex_content_height(e);
    if (total <= (int32_t)ch || !ch)
        return;
    uint32_t th = (uint32_t)((uint64_t)ch * ch / (uint32_t)total);
    if (th < 24) th = 24;
    uint32_t ty = cy + (uint32_t)((uint64_t)(ch - th) * (uint32_t)e->scroll /
                                  (uint32_t)(total - (int32_t)ch));
    gfx_fill_rect_r(cx + cw + 1, ty, EX_SCROLL_W - 4, th, 3, COL_SCROLL);
}

static void status_bar(struct explorer *e)
{
    uint32_t y = e->by + e->bh - EX_STATUS_H;
    gfx_fill_rect(e->bx, y, e->bw, EX_STATUS_H, COL_TOP);
    gfx_fill_rect(e->bx, y, e->bw, 1, COL_LINE);
    char line[96];
    int k = 0;
    if (e->status[0]) {
        for (int i = 0; e->status[i] && k < 90; i++) line[k++] = e->status[i];
    } else {
        char num[12];
        int dn = 0;
        int v = e->n;
        do { num[dn++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (dn) line[k++] = num[--dn];
        const char *w = e->n == 1 ? " item" : " items";
        for (int i = 0; w[i]; i++) line[k++] = w[i];
        int ns = ex_nsel(e);
        if (ns) {
            const char *s = "    ";
            for (int i = 0; s[i]; i++) line[k++] = s[i];
            v = ns;
            do { num[dn++] = (char)('0' + v % 10); v /= 10; } while (v);
            while (dn) line[k++] = num[--dn];
            const char *s2 = " selected";
            for (int i = 0; s2[i]; i++) line[k++] = s2[i];
            uint32_t bytes = 0;
            int files = 0;
            for (int i = 0; i < e->n; i++)
                if (e->items[i].sel && !e->items[i].is_dir) {
                    bytes += e->items[i].size;
                    files++;
                }
            if (files) {
                char sz[16];
                ex_fmt_size(bytes, sz);
                line[k++] = ' ';
                line[k++] = '(';
                for (int i = 0; sz[i]; i++) line[k++] = sz[i];
                line[k++] = ')';
            }
        }
    }
    line[k] = 0;
    gfx_text_fg(e->bx + 14, y + (EX_STATUS_H - FONT_H) / 2 + 1, line,
                COL_SOFT);
}

// a centred card over a dimmed explorer: Properties or a yes/no question
static void panel_rect(const struct explorer *e, uint32_t *x, uint32_t *y,
                       uint32_t *w, uint32_t *h)
{
    *w = 420;
    *h = e->mode == MODE_PROPS ? 270 : 150;
    if (*w > e->bw - 20) *w = e->bw - 20;
    *x = e->bx + (e->bw - *w) / 2;
    *y = e->by + (e->bh > *h ? (e->bh - *h) / 2 : 0);
}

static void prop_row(uint32_t x, uint32_t y, const char *k, const char *v)
{
    gfx_text_fg(x, y, k, COL_SOFT);
    char t[40];
    fit(v, 34, t);
    gfx_text_fg(x + 110, y, t, COL_TEXT);
}

static void count_inside(const char *dir, int *files, int *folders,
                         uint32_t *bytes)
{
    *files = *folders = 0;
    *bytes = 0;
    int dl = slen(dir);
    const char *nm;
    uint32_t sz;
    int d;
    int root = dl == 1;
    for (int i = 0; ramfs_enum(i, &nm, &sz, &d); i++) {
        int in = 1;
        if (!root) {
            for (int j = 0; j < dl && in; j++)
                if (nm[j] != dir[j]) in = 0;
            in = in && nm[dl] == '/';
        }
        if (!in || fs_in_trash(nm))
            continue;
        if (d) (*folders)++;
        else { (*files)++; *bytes += sz; }
    }
}

static void props_panel(struct explorer *e, uint32_t x, uint32_t y,
                        uint32_t w, uint32_t h)
{
    int ns = ex_nsel(e);
    const struct ex_item *it = 0;
    for (int i = 0; i < e->n && !it; i++)
        if (e->items[i].sel) it = &e->items[i];
    char buf[64];
    uint32_t ly = y + 76;
    if (ns > 1) {
        gfx_text_scaled(x + 24, y + 22, "Properties", COL_TEXT, 2, 0);
        int k = 0, v = ns;
        char num[12];
        int dn = 0;
        do { num[dn++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (dn) buf[k++] = num[--dn];
        const char *s = " items";
        for (int i = 0; s[i]; i++) buf[k++] = s[i];
        buf[k] = 0;
        prop_row(x + 24, ly, "Selected", buf);
        uint32_t bytes = 0;
        for (int i = 0; i < e->n; i++)
            if (e->items[i].sel && !e->items[i].is_dir)
                bytes += e->items[i].size;
        ex_fmt_size(bytes, buf);
        prop_row(x + 24, ly + 26, "Files total", buf);
    } else {
        const char *path = it ? it->path : e->dir;
        int is_dir = it ? it->is_dir : 1;
        const char *nm = path[1] ? ex_base(path) : "Desktop";
        ficon_draw(x + 24, y + 18, 40, ficon_kind(nm, is_dir));
        char t[30];
        fit(nm, 26, t);
        gfx_text_scaled(x + 76, y + 26, t, COL_TEXT, 1, 0);
        prop_row(x + 24, ly, "Type", ficon_type_name(nm, is_dir));
        char dir[PATH_MAX];
        path_parent(path, dir);
        prop_row(x + 24, ly + 26, "Location", path[1] ? dir : "(the top)");
        uint32_t mt = it ? it->mtime : 0;
        if (!it)
            ramfs_stat(path, 0, 0, &mt);
        if (is_dir) {
            int files, folders;
            uint32_t bytes;
            count_inside(path, &files, &folders, &bytes);
            ex_fmt_size(bytes, buf);
            prop_row(x + 24, ly + 52, "Size", buf);
            int k = 0;
            char num[12];
            int dn = 0, v = files;
            do { num[dn++] = (char)('0' + v % 10); v /= 10; } while (v);
            while (dn) buf[k++] = num[--dn];
            const char *s = files == 1 ? " file, " : " files, ";
            for (int i = 0; s[i]; i++) buf[k++] = s[i];
            v = folders;
            do { num[dn++] = (char)('0' + v % 10); v /= 10; } while (v);
            while (dn) buf[k++] = num[--dn];
            s = folders == 1 ? " folder" : " folders";
            for (int i = 0; s[i]; i++) buf[k++] = s[i];
            buf[k] = 0;
            prop_row(x + 24, ly + 78, "Contains", buf);
        } else {
            ex_fmt_size(it->size, buf);
            prop_row(x + 24, ly + 52, "Size", buf);
            prop_row(x + 24, ly + 78, "Stored on", "DR1 (the VXOS drive)");
        }
        rtc_format(mt, buf);
        prop_row(x + 24, ly + 104, "Modified", buf);
    }
    button(x + w - 92, x + w - 24, y + h - 48, 32, "  OK", 1, 0);
}

static void confirm_panel(struct explorer *e, uint32_t x, uint32_t y,
                          uint32_t w, uint32_t h)
{
    gfx_text_fg(x + 24, y + 26, e->confirm_what == CMD_EMPTY
                    ? "Delete everything in the Recycle Bin?"
                    : "Delete the selected items forever?", COL_TEXT);
    gfx_text_fg(x + 24, y + 52, "This can't be undone.", COL_SOFT);
    button(x + w - 210, x + w - 116, y + h - 48, 32, "Delete", 1, 1);
    button(x + w - 104, x + w - 24, y + h - 48, 32, "Cancel", 1, 0);
}

void ex_paint(struct explorer *e, uint32_t x, uint32_t y, uint32_t w,
              uint32_t h)
{
    e->bx = x;
    e->by = y;
    e->bw = w;
    e->bh = h;
    gfx_clip_push((int32_t)x, (int32_t)y, (int32_t)w, (int32_t)h);
    top_bar(e);
    cmd_bar(e);
    sidebar(e);

    uint32_t cx, cy, cw, ch;
    ex_content(e, &cx, &cy, &cw, &ch);
    gfx_fill_rect(cx, cy - (e->view == EX_DETAILS ? EX_HEAD_H : 0),
                  cw + EX_SCROLL_W, ch + (e->view == EX_DETAILS ? EX_HEAD_H : 0),
                  COL_BG);
    gfx_clip_push((int32_t)cx, (int32_t)cy, (int32_t)(cw + EX_SCROLL_W),
                  (int32_t)ch);
    if (e->view == EX_DETAILS)
        details_view(e);
    else
        icons_view(e);
    if (!e->n)
        empty_note(e);
    if (e->boxing) {                       // the rubber band
        int32_t x0 = e->box_x0 < e->box_x1 ? e->box_x0 : e->box_x1;
        int32_t x1 = e->box_x0 < e->box_x1 ? e->box_x1 : e->box_x0;
        int32_t y0 = e->box_y0 < e->box_y1 ? e->box_y0 : e->box_y1;
        int32_t y1 = e->box_y0 < e->box_y1 ? e->box_y1 : e->box_y0;
        y0 -= e->scroll;
        y1 -= e->scroll;
        if (y0 < (int32_t)cy) y0 = (int32_t)cy;
        if (x1 > x0 && y1 > y0) {
            gfx_fill_rect_blend((uint32_t)x0, (uint32_t)y0, (uint32_t)(x1 - x0),
                                (uint32_t)(y1 - y0), COL_BAR, 40);
            gfx_rect((uint32_t)x0, (uint32_t)y0, (uint32_t)(x1 - x0),
                     (uint32_t)(y1 - y0), COL_BAR);
        }
    }
    scrollbar(e);
    gfx_clip_pop();

    status_bar(e);

    if (e->mode == MODE_PROPS || e->mode == MODE_CONFIRM) {
        gfx_fill_rect_blend(x, y, w, h, COL_DIM, 90);
        uint32_t px, py, pw, ph;
        panel_rect(e, &px, &py, &pw, &ph);
        gfx_shadow_r(px, py, pw, ph, 14);
        gfx_fill_rect_r(px, py, pw, ph, 14, COL_PANEL);
        if (e->mode == MODE_PROPS)
            props_panel(e, px, py, pw, ph);
        else
            confirm_panel(e, px, py, pw, ph);
    }
    gfx_clip_pop();
}

// --- hit testing ------------------------------------------------------------------

static int in(int mx, int my, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    return mx >= (int)x && mx < (int)(x + w) && my >= (int)y &&
           my < (int)(y + h);
}

struct ex_hit ex_hit_test(struct explorer *e, int mx, int my)
{
    struct ex_hit h = { HIT_NONE, -1 };
    if (!in(mx, my, e->bx, e->by, e->bw, e->bh))
        return h;

    if (e->mode == MODE_PROPS || e->mode == MODE_CONFIRM) {
        uint32_t px, py, pw, ph;
        panel_rect(e, &px, &py, &pw, &ph);
        h.kind = HIT_PANEL;
        if (e->mode == MODE_PROPS &&
            in(mx, my, px + pw - 92, py + ph - 48, 68, 32))
            h.kind = HIT_OK;
        if (e->mode == MODE_CONFIRM) {
            if (in(mx, my, px + pw - 210, py + ph - 48, 94, 32))
                h.kind = HIT_YES;
            if (in(mx, my, px + pw - 104, py + ph - 48, 80, 32))
                h.kind = HIT_NO;
        }
        if (!in(mx, my, px, py, pw, ph))
            h.kind = HIT_NO;              // a click outside closes it
        return h;
    }

    uint32_t y0 = e->by;
    if (my < (int)(y0 + EX_TOP_H)) {
        int cy = (int)(y0 + EX_TOP_H / 2);
        int dy = my - cy;
        if (dy * dy <= 16 * 16) {
            int d0 = mx - (int)(e->bx + 24), d1 = mx - (int)(e->bx + 58),
                d2 = mx - (int)(e->bx + 92);
            if (d0 * d0 + dy * dy <= 256) { h.kind = HIT_BACK; return h; }
            if (d1 * d1 + dy * dy <= 256) { h.kind = HIT_FWD; return h; }
            if (d2 * d2 + dy * dy <= 256) { h.kind = HIT_UP; return h; }
        }
        if (e->bw > EX_SEARCH_W + 300 &&
            mx >= (int)(e->bx + e->bw - EX_SEARCH_W - 12)) {
            h.kind = HIT_SEARCH;
            return h;
        }
        for (int i = 0; i < e->ncrumbs; i++)
            if (mx >= (int)e->crumb_x0[i] - 4 && mx < (int)e->crumb_x1[i] + 4) {
                h.kind = HIT_CRUMB;
                h.idx = i;
                return h;
            }
        return h;
    }
    if (my < (int)(y0 + EX_TOP_H + EX_CMD_H)) {
        for (int i = 0; i < e->ncmds; i++)
            if (mx >= (int)e->cmd_x0[i] && mx < (int)e->cmd_x1[i]) {
                h.kind = HIT_CMD;
                h.idx = i;
                return h;
            }
        return h;
    }
    if (my >= (int)(e->by + e->bh - EX_STATUS_H))
        return h;
    if (mx < (int)(e->bx + EX_SIDE_W)) {
        uint32_t sy = y0 + EX_TOP_H + EX_CMD_H + 10;
        for (int i = 0; i < e->nplaces; i++)
            if (in(mx, my, e->bx + 8, sy + (uint32_t)i * 36, EX_SIDE_W - 16, 32)) {
                h.kind = HIT_PLACE;
                h.idx = i;
                return h;
            }
        return h;
    }

    uint32_t cx, cy, cw, ch;
    ex_content(e, &cx, &cy, &cw, &ch);
    if (e->view == EX_DETAILS && my < (int)cy) {
        uint32_t dx, tx, sx;
        int show_type;
        columns(e, &dx, &tx, &sx, &show_type);
        h.kind = HIT_HEAD;
        h.idx = mx >= (int)sx ? SORT_SIZE : (show_type && mx >= (int)tx)
                ? SORT_TYPE : mx >= (int)dx ? SORT_DATE : SORT_NAME;
        return h;
    }
    if (mx >= (int)(cx + cw)) {
        h.kind = HIT_SCROLL;
        return h;
    }
    for (int i = 0; i < e->n; i++) {
        int32_t x, y, w, hh;
        ex_item_rect(e, i, &x, &y, &w, &hh);
        if (mx >= x && mx < x + w && my >= y && my < y + hh) {
            h.kind = HIT_ITEM;
            h.idx = i;
            return h;
        }
    }
    h.kind = HIT_EMPTY;
    return h;
}
