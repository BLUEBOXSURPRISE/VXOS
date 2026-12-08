#include "explorer.h"
#include "exint.h"
#include "fsops.h"
#include "ramfs.h"
#include "files.h"
#include "fileicon.h"
#include "apps.h"
#include "wm.h"
#include "kb.h"
#include "timer.h"
#include "desktop.h"
#include "taskbar.h"
#include "gfx.h"
#include "png.h"
#include "heap.h"
#include "store.h"
#include "ctxmenu.h"

// The VXOS File Explorer: the classic one. Back / forward / up, an
// address bar of clickable folders, a search box, a sidebar of places,
// icons or details with sortable columns, multi-select (ctrl, shift, a
// rubber band), drag-and-drop moves, cut / copy / paste, rename in place,
// a Recycle Bin, Properties, and right-click menus.

#define DBL_MS      400
#define DRAG_PX     6
#define WHEEL_PX    60

static struct explorer exs[EX_WINDOWS];

// --- small helpers ------------------------------------------------------------

static int slen(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static int eq(const char *a, const char *b)
{
    for (int i = 0; ; i++) {
        if (a[i] != b[i])
            return 0;
        if (!a[i])
            return 1;
    }
}

static void cpy(char *d, const char *s, int max)
{
    int i = 0;
    for (; s[i] && i < max - 1; i++)
        d[i] = s[i];
    d[i] = 0;
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

const char *ex_base(const char *path)
{
    return path_basename(path);
}

int ex_nsel(const struct explorer *e)
{
    int n = 0;
    for (int i = 0; i < e->n; i++)
        n += e->items[i].sel;
    return n;
}

int ex_in_trash(const struct explorer *e)
{
    return fs_in_trash(e->dir);
}

static struct explorer *ex_for(struct console *con)
{
    for (int i = 0; i < EX_WINDOWS; i++)
        if (exs[i].used && exs[i].con == con)
            return &exs[i];
    return 0;
}

static void say(struct explorer *e, const char *a, const char *b)
{
    int k = 0;
    for (int i = 0; a && a[i] && k < 94; i++) e->status[k++] = a[i];
    for (int i = 0; b && b[i] && k < 94; i++) e->status[k++] = b[i];
    e->status[k] = 0;
}

static void say_count(struct explorer *e, const char *verb, int n,
                      const char *tail)
{
    char num[12];
    int k = 0, dn = 0, v = n;
    do { num[dn++] = (char)('0' + v % 10); v /= 10; } while (v);
    char t[96];
    for (int i = 0; verb[i] && k < 60; i++) t[k++] = verb[i];
    while (dn) t[k++] = num[--dn];
    const char *w = n == 1 ? " item" : " items";
    for (int i = 0; w[i]; i++) t[k++] = w[i];
    t[k] = 0;
    say(e, t, tail);
}

static void redraw(struct explorer *e)
{
    wm_repaint_con(e->con);
}

// the disk changed: every explorer re-lists, the desktop icons follow
static void changed(void)
{
    for (int i = 0; i < EX_WINDOWS; i++)
        exs[i].dirty = 1;
    desktop_repaint();
}

// --- thumbnails ------------------------------------------------------------------

static void drop_thumbs(struct explorer *e)
{
    for (int i = 0; i < e->nthumbs; i++)
        if (e->thumbs[i])
            kfree(e->thumbs[i]);
    e->nthumbs = 0;
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

// shrink a picture into a EX_THUMB box (keeps its shape). -1 = can't
static int make_thumb(struct explorer *e, const char *path)
{
    if (e->nthumbs >= EX_THUMBS)
        return -1;
    uint32_t n = 0;
    const uint8_t *f = (const uint8_t *)files_read(path, &n);
    if (!f || n < 33 || f[1] != 'P' || f[2] != 'N' || f[3] != 'G')
        return -1;
    uint32_t w = be32(f + 16), h = be32(f + 20);
    if (!w || !h || w > 2048 || h > 2048)
        return -1;
    uint8_t *rgb = kmalloc(w * h * 3);
    if (!rgb)
        return -1;
    uint32_t dw, dh;
    if (png_decode(f, n, rgb, w * h * 3, &dw, &dh) < 0) {
        kfree(rgb);
        return -1;                       // compressed PNGs: plain icon
    }
    uint32_t *t = kmalloc(EX_THUMB * EX_THUMB * 4);
    if (!t) {
        kfree(rgb);
        return -1;
    }
    uint32_t tw = EX_THUMB, th = EX_THUMB;
    if (dw >= dh) th = dh * EX_THUMB / dw; else tw = dw * EX_THUMB / dh;
    if (!tw) tw = 1;
    if (!th) th = 1;
    for (uint32_t y = 0; y < th; y++)
        for (uint32_t x = 0; x < tw; x++) {
            uint32_t sx = x * dw / tw, sy = y * dh / th;
            const uint8_t *p = rgb + (sy * dw + sx) * 3;
            t[y * EX_THUMB + x] = ((uint32_t)p[0] << 16) |
                                  ((uint32_t)p[1] << 8) | p[2];
        }
    kfree(rgb);
    int i = e->nthumbs++;
    e->thumbs[i] = t;
    e->thumb_w[i] = (uint16_t)tw;
    e->thumb_h[i] = (uint16_t)th;
    return i;
}

// --- listing -------------------------------------------------------------------

static int contains_ci(const char *s, const char *q, int qn)
{
    for (int i = 0; s[i]; i++) {
        int k = 0;
        while (k < qn && s[i + k] && lower(s[i + k]) == lower(q[k]))
            k++;
        if (k == qn)
            return 1;
    }
    return 0;
}

static int hidden_path(const char *p)
{
    for (int i = 0; p[i]; i++)
        if (p[i] == '/' && p[i + 1] == '.')
            return 1;
    return 0;
}

static const char *ext_of(const char *name)
{
    int dot = -1;
    for (int i = 0; name[i]; i++)
        if (name[i] == '.')
            dot = i;
    return dot > 0 ? name + dot + 1 : "";
}

static int cmp_ci(const char *a, const char *b)
{
    for (int i = 0; ; i++) {
        char x = lower(a[i]), y = lower(b[i]);
        if (x != y || !x)
            return (int)(unsigned char)x - (int)(unsigned char)y;
    }
}

static int before(const struct explorer *e, const struct ex_item *a,
                  const struct ex_item *b)
{
    if (a->is_dir != b->is_dir)
        return a->is_dir;                // folders first, always
    int c = 0;
    const char *an = ex_base(a->path), *bn = ex_base(b->path);
    if (e->sort == SORT_DATE)
        c = a->mtime < b->mtime ? -1 : a->mtime > b->mtime;
    else if (e->sort == SORT_SIZE)
        c = a->size < b->size ? -1 : a->size > b->size;
    else if (e->sort == SORT_TYPE)
        c = cmp_ci(ext_of(an), ext_of(bn));
    if (!c)
        c = cmp_ci(an, bn);
    return e->sort_desc ? c > 0 : c < 0;
}

static void sort_items(struct explorer *e)
{
    for (int i = 1; i < e->n; i++) {     // insertion sort: lists are short
        struct ex_item t = e->items[i];
        int j = i - 1;
        while (j >= 0 && before(e, &t, &e->items[j])) {
            e->items[j + 1] = e->items[j];
            j--;
        }
        e->items[j + 1] = t;
    }
}

static void add_item(struct explorer *e, const char *path, uint32_t size,
                     uint32_t mtime, int is_dir)
{
    if (e->n >= EX_MAX_ITEMS)
        return;
    struct ex_item *it = &e->items[e->n++];
    cpy(it->path, path, PATH_MAX);
    it->size = size;
    it->mtime = mtime;
    it->is_dir = (uint8_t)is_dir;
    it->sel = 0;
    it->thumb = -1;
}

static void relist(struct explorer *e)
{
    // keep what was selected (by path) across the refresh
    static char keep[EX_MAX_ITEMS][PATH_MAX];
    int nkeep = 0;
    char cur[PATH_MAX] = "";
    for (int i = 0; i < e->n; i++) {
        if (e->items[i].sel && nkeep < EX_MAX_ITEMS)
            cpy(keep[nkeep++], e->items[i].path, PATH_MAX);
        if (i == e->cursor)
            cpy(cur, e->items[i].path, PATH_MAX);
    }

    drop_thumbs(e);
    e->n = 0;
    if (e->qn) {                         // search: everything below dir
        int dl = slen(e->dir), root = dl == 1;
        const char *nm;
        uint32_t sz, mt;
        int d;
        for (int i = 0; ramfs_enum_t(i, &nm, &sz, &d, &mt); i++) {
            if (!root) {
                int in = 1;
                for (int j = 0; j < dl && in; j++)
                    if (nm[j] != e->dir[j]) in = 0;
                if (!in || nm[dl] != '/')
                    continue;
            }
            if (hidden_path(nm) || !contains_ci(ex_base(nm), e->query, e->qn))
                continue;
            add_item(e, nm, sz, mt, d);
        }
    } else {
        static struct fileinfo fi[EX_MAX_ITEMS];
        int n = files_list_dir(e->dir, fi, EX_MAX_ITEMS);
        for (int i = 0; i < n; i++) {
            if (fs_hidden(fi[i].name))
                continue;
            char p[PATH_MAX];
            if (fs_join(e->dir, fi[i].name, p))
                add_item(e, p, fi[i].size, fi[i].mtime, fi[i].is_dir);
        }
    }
    sort_items(e);
    e->cursor = 0;
    for (int i = 0; i < e->n; i++) {
        for (int k = 0; k < nkeep; k++)
            if (eq(e->items[i].path, keep[k])) {
                e->items[i].sel = 1;
                break;
            }
        if (cur[0] && eq(e->items[i].path, cur))
            e->cursor = i;
        if (ficon_kind(ex_base(e->items[i].path), e->items[i].is_dir) == FI_IMAGE)
            e->items[i].thumb = (int8_t)make_thumb(e, e->items[i].path);
    }
    if (e->anchor >= e->n)
        e->anchor = 0;
    e->gen = ramfs_generation();
    e->dirty = 0;
}

static void clamp_scroll(struct explorer *e)
{
    uint32_t cx, cy, cw, ch;
    ex_content(e, &cx, &cy, &cw, &ch);
    int32_t max = ex_content_height(e) - (int32_t)ch;
    if (e->scroll > max) e->scroll = max;
    if (e->scroll < 0) e->scroll = 0;
}

static void show_item(struct explorer *e, int i)
{
    if (i < 0 || i >= e->n)
        return;
    uint32_t cx, cy, cw, ch;
    ex_content(e, &cx, &cy, &cw, &ch);
    int32_t x, y, w, h;
    ex_item_rect(e, i, &x, &y, &w, &h);
    if (y < (int32_t)cy)
        e->scroll -= (int32_t)cy - y + 8;
    else if (y + h > (int32_t)(cy + ch))
        e->scroll += y + h - (int32_t)(cy + ch) + 8;
    clamp_scroll(e);
}

static void select_only(struct explorer *e, int i)
{
    for (int k = 0; k < e->n; k++)
        e->items[k].sel = (uint8_t)(k == i);
    if (i >= 0) {
        e->cursor = i;
        e->anchor = i;
    }
}

static int select_path(struct explorer *e, const char *path)
{
    for (int i = 0; i < e->n; i++)
        if (eq(e->items[i].path, path)) {
            select_only(e, i);
            show_item(e, i);
            return i;
        }
    return -1;
}

// --- navigation ------------------------------------------------------------------

static void push_hist(char h[EX_HIST][PATH_MAX], int *n, const char *p)
{
    if (*n == EX_HIST) {
        for (int i = 1; i < EX_HIST; i++)
            cpy(h[i - 1], h[i], PATH_MAX);
        (*n)--;
    }
    cpy(h[(*n)++], p, PATH_MAX);
}

static void go_raw(struct explorer *e, const char *dir)
{
    cpy(e->dir, dir, PATH_MAX);
    e->qn = 0;
    e->query[0] = 0;
    e->search_on = 0;
    e->mode = MODE_NONE;
    e->scroll = 0;
    e->n = 0;
    e->status[0] = 0;
    relist(e);
}

static void go(struct explorer *e, const char *dir)
{
    if (eq(dir, e->dir) && !e->qn)
        return;
    push_hist(e->back, &e->nback, e->dir);
    e->nfwd = 0;
    go_raw(e, dir);
}

static void go_back(struct explorer *e)
{
    if (!e->nback)
        return;
    push_hist(e->fwd, &e->nfwd, e->dir);
    char d[PATH_MAX];
    cpy(d, e->back[--e->nback], PATH_MAX);
    go_raw(e, d);
}

static void go_fwd(struct explorer *e)
{
    if (!e->nfwd)
        return;
    push_hist(e->back, &e->nback, e->dir);
    char d[PATH_MAX];
    cpy(d, e->fwd[--e->nfwd], PATH_MAX);
    go_raw(e, d);
}

static void go_up(struct explorer *e)
{
    if (e->qn) {                         // leave search first
        go_raw(e, e->dir);
        return;
    }
    if (e->dir[0] == '/' && !e->dir[1])
        return;
    char up[PATH_MAX], was[PATH_MAX];
    cpy(was, e->dir, PATH_MAX);
    path_parent(e->dir, up);
    go(e, up);
    select_path(e, was);                 // land on the folder we came from
}

// --- actions ------------------------------------------------------------------------

static int launch_app_file(const char *path)
{
    uint32_t n = 0;
    const char *d = files_read(path, &n);
    if (!d)
        return -1;
    // a .app manifest: line 1 = name, line 2 = what to open
    uint32_t i = 0;
    while (i < n && d[i] != '\n') i++;
    i++;
    char t[64];
    int k = 0;
    while (i < n && d[i] != '\n' && d[i] != '\r' && k < 63)
        t[k++] = d[i++];
    t[k] = 0;
    return desktop_launch_target(t) ? 0 : -1;
}

static void open_item(struct explorer *e, int i)
{
    if (i < 0 || i >= e->n)
        return;
    struct ex_item *it = &e->items[i];
    if (it->is_dir) {
        char d[PATH_MAX];
        cpy(d, it->path, PATH_MAX);
        go(e, d);
        redraw(e);
        return;
    }
    if (ex_in_trash(e)) {
        say(e, "Restore it first to open it.", 0);
        redraw(e);
        return;
    }
    const char *nm = ex_base(it->path);
    int n = slen(nm);
    int rc = n > 4 && eq(nm + n - 4, ".app") ? launch_app_file(it->path)
                                             : open_file_window(it->path);
    if (rc != 0) {
        say(e, "VXOS has no app that opens ", nm);
        redraw(e);
    }
}

static int collect(struct explorer *e, const char **paths, int max)
{
    int n = 0;
    for (int i = 0; i < e->n && n < max; i++)
        if (e->items[i].sel)
            paths[n++] = e->items[i].path;
    return n;
}

static void clip(struct explorer *e, int cut)
{
    const char *p[FS_CLIP_MAX];
    int n = collect(e, p, FS_CLIP_MAX);
    if (!n)
        return;
    fs_clip_set(p, n, cut);
    say_count(e, cut ? "Cut " : "Copied ", n, " -- paste them in any folder");
    redraw(e);
}

static void paste(struct explorer *e)
{
    if (e->qn || ex_in_trash(e) || !fs_clip_count())
        return;
    int n = fs_paste(e->dir);
    say_count(e, "Pasted ", n, 0);
    changed();
}

static void delete_sel(struct explorer *e)
{
    const char *p[EX_MAX_ITEMS];
    int n = collect(e, p, EX_MAX_ITEMS);
    if (!n)
        return;
    static char copy[EX_MAX_ITEMS][PATH_MAX];  // fs_trash reshuffles names
    for (int i = 0; i < n; i++)
        cpy(copy[i], p[i], PATH_MAX);
    int done = 0;
    for (int i = 0; i < n; i++)
        done += fs_trash(copy[i]) == RAMFS_OK;
    say_count(e, "Moved ", done, " to the Recycle Bin");
    changed();
}

static void restore_sel(struct explorer *e)
{
    const char *p[EX_MAX_ITEMS];
    int n = collect(e, p, EX_MAX_ITEMS);
    static char names[EX_MAX_ITEMS][PATH_MAX];
    for (int i = 0; i < n; i++)
        cpy(names[i], ex_base(p[i]), PATH_MAX);
    int done = 0;
    for (int i = 0; i < n; i++)
        done += fs_restore(names[i]) == RAMFS_OK;
    say_count(e, "Restored ", done, 0);
    changed();
}

static void purge_sel(struct explorer *e)
{
    const char *p[EX_MAX_ITEMS];
    int n = collect(e, p, EX_MAX_ITEMS);
    static char names[EX_MAX_ITEMS][PATH_MAX];
    for (int i = 0; i < n; i++)
        cpy(names[i], ex_base(p[i]), PATH_MAX);
    for (int i = 0; i < n; i++)
        fs_purge(names[i]);
    say_count(e, "Deleted ", n, " for good");
    changed();
}

static void start_rename(struct explorer *e, int i)
{
    if (i < 0 || i >= e->n || ex_in_trash(e))
        return;
    select_only(e, i);
    show_item(e, i);
    e->mode = MODE_RENAME;
    e->edit_item = i;
    cpy(e->edit, ex_base(e->items[i].path), EX_EDIT);
    e->edit_n = slen(e->edit);
    e->edit_cur = ex_edit_stem(e);      // Windows-style: the name, not .txt
    e->edit_all = 1;
    e->search_on = 0;
    redraw(e);
}

// the part of the name that is highlighted when renaming starts: all of a
// folder's, a file's up to its extension
int ex_edit_stem(const struct explorer *e)
{
    if (e->edit_item >= 0 && e->edit_item < e->n &&
        e->items[e->edit_item].is_dir)
        return e->edit_n;
    for (int i = e->edit_n - 1; i > 0; i--)
        if (e->edit[i] == '.')
            return i;
    return e->edit_n;
}

static void edit_cut(struct explorer *e, int from, int to)
{
    int k = from;
    for (int i = to; i <= e->edit_n; i++)
        e->edit[k++] = e->edit[i];
    e->edit_n -= to - from;
    e->edit_cur = from;
}

static void finish_rename(struct explorer *e);

static void rename_key(struct explorer *e, char c)
{
    if (c == '\n') {
        finish_rename(e);
        return;
    }
    if (c == 27) {
        e->mode = MODE_NONE;
        redraw(e);
        return;
    }
    int stem = ex_edit_stem(e);
    if (c == KEY_LEFT || c == KEY_HOME) {
        e->edit_cur = c == KEY_HOME ? 0 : (e->edit_all ? 0 :
                      e->edit_cur > 0 ? e->edit_cur - 1 : 0);
        e->edit_all = 0;
    } else if (c == KEY_RIGHT || c == KEY_END) {
        e->edit_cur = c == KEY_END ? e->edit_n : (e->edit_all ? stem :
                      e->edit_cur < e->edit_n ? e->edit_cur + 1 : e->edit_n);
        e->edit_all = 0;
    } else if (c == '\b' || c == KEY_DEL) {
        if (e->edit_all)
            edit_cut(e, 0, stem);
        else if (c == '\b' && e->edit_cur > 0)
            edit_cut(e, e->edit_cur - 1, e->edit_cur);
        else if (c == KEY_DEL && e->edit_cur < e->edit_n)
            edit_cut(e, e->edit_cur, e->edit_cur + 1);
        e->edit_all = 0;
    } else if (c >= 32 && c < 127 && c != '/') {
        if (e->edit_all)
            edit_cut(e, 0, stem);        // typing replaces the highlighted name
        e->edit_all = 0;
        if (e->edit_n >= EX_EDIT - 1)
            return;
        for (int i = e->edit_n; i >= e->edit_cur; i--)
            e->edit[i + 1] = e->edit[i];
        e->edit[e->edit_cur++] = c;
        e->edit_n++;
    } else
        return;
    redraw(e);
}

static void finish_rename(struct explorer *e)
{
    if (e->mode != MODE_RENAME)
        return;
    e->mode = MODE_NONE;
    int i = e->edit_item;
    if (i < 0 || i >= e->n) {
        redraw(e);
        return;
    }
    e->edit[e->edit_n] = 0;
    char out[PATH_MAX];
    int rc = fs_rename(e->items[i].path, e->edit, out);
    if (rc != RAMFS_OK) {
        say(e, "Couldn't rename: ", fs_err(rc));
        redraw(e);
        return;
    }
    e->status[0] = 0;
    changed();
    relist(e);
    select_path(e, out);
    redraw(e);
}

static void new_folder(struct explorer *e, int file)
{
    if (e->qn || ex_in_trash(e))
        return;
    char made[PATH_MAX];
    int rc = file ? fs_new_file(e->dir, made) : fs_new_folder(e->dir, made);
    if (rc != RAMFS_OK) {
        say(e, "Couldn't make it: ", fs_err(rc));
        redraw(e);
        return;
    }
    changed();
    relist(e);
    int i = select_path(e, made);
    start_rename(e, i);                   // name it straight away
}

static void lock_sel(struct explorer *e)
{
    (void)e;
    wm_open(APP_FILESAFE, 0, 0, 0, 0);
}

static void set_view(struct explorer *e, enum ex_view v)
{
    e->view = v;
    e->scroll = 0;
    show_item(e, e->cursor);
    redraw(e);
}

static void set_sort(struct explorer *e, enum ex_sort s)
{
    if (e->sort == s)
        e->sort_desc = !e->sort_desc;
    else {
        e->sort = s;
        e->sort_desc = s == SORT_DATE || s == SORT_SIZE;  // newest/biggest
    }
    sort_items(e);
    redraw(e);
}

static void run_cmd(struct explorer *e, enum ex_cmd c)
{
    if (!ex_cmd_enabled(e, c))
        return;
    e->status[0] = 0;
    switch (c) {
    case CMD_NEWFOLDER: new_folder(e, 0); break;
    case CMD_NEWFILE:   new_folder(e, 1); break;
    case CMD_CUT:       clip(e, 1); break;
    case CMD_COPY:      clip(e, 0); break;
    case CMD_PASTE:     paste(e); break;
    case CMD_RENAME:
        for (int i = 0; i < e->n; i++)
            if (e->items[i].sel) { start_rename(e, i); break; }
        break;
    case CMD_DELETE:    delete_sel(e); break;
    case CMD_RESTORE:   restore_sel(e); break;
    case CMD_PURGE:
    case CMD_EMPTY:
        e->mode = MODE_CONFIRM;
        e->confirm_what = c;
        redraw(e);
        break;
    case CMD_VIEW:
        set_view(e, e->view == EX_ICONS ? EX_DETAILS : EX_ICONS);
        break;
    default:
        break;
    }
}

static void confirm_yes(struct explorer *e)
{
    int what = e->confirm_what;
    e->mode = MODE_NONE;
    if (what == CMD_EMPTY) {
        int n = fs_empty_trash();
        say_count(e, "Deleted ", n, " for good");
        changed();
    } else
        purge_sel(e);
}

// move or copy the selection into dir (drag-and-drop)
static void drop_into(struct explorer *e, const char *dir, int copy)
{
    const char *p[EX_MAX_ITEMS];
    int n = collect(e, p, EX_MAX_ITEMS);
    static char src[EX_MAX_ITEMS][PATH_MAX];
    for (int i = 0; i < n; i++)
        cpy(src[i], p[i], PATH_MAX);
    int done = 0, err = 0;
    for (int i = 0; i < n; i++) {
        if (eq(src[i], dir))
            continue;                    // onto itself
        if (fs_in_trash(dir) && !copy) {
            done += fs_trash(src[i]) == RAMFS_OK;
            continue;
        }
        char parent[PATH_MAX];
        path_parent(src[i], parent);
        if (eq(parent, dir) && !copy)
            continue;                    // already there
        char dst[PATH_MAX];
        if (!fs_unique(dir, ex_base(src[i]), dst)) {
            err = RAMFS_ETOOLONG;
            continue;
        }
        int rc = copy ? ramfs_copy(src[i], dst) : ramfs_rename(src[i], dst);
        if (rc == RAMFS_OK)
            done++;
        else
            err = rc;
    }
    if (done) {
        store_flush();
        const char *where = dir[1] ? ex_base(dir) : "the desktop";
        if (fs_in_trash(dir))
            where = "the Recycle Bin";
        char tail[64] = " to ";
        int k = 4;
        for (int i = 0; where[i] && k < 60; i++) tail[k++] = where[i];
        tail[k] = 0;
        say_count(e, copy ? "Copied " : "Moved ", done, tail);
        changed();
    } else if (err) {
        say(e, "Couldn't move: ", fs_err(err));
        redraw(e);
    } else
        redraw(e);
}

// --- the app hooks -----------------------------------------------------------------

void explorer_open(struct console *con)
{
    struct explorer *e = 0;
    for (int i = 0; i < EX_WINDOWS; i++)
        if (!exs[i].used) { e = &exs[i]; break; }
    if (!e) {                            // every slot busy: reuse the first
        e = &exs[0];
        drop_thumbs(e);
    }
    for (uint32_t i = 0; i < sizeof *e; i++)
        ((uint8_t *)e)[i] = 0;
    e->used = 1;
    e->con = con;
    e->view = EX_ICONS;
    e->sort = SORT_NAME;
    e->click_item = -1;
    const char *arg = app_get_arg();
    char start[PATH_MAX] = "/";
    if (arg[0] == '/' && files_is_dir(arg))
        cpy(start, arg, PATH_MAX);
    app_set_arg("");
    go_raw(e, start);
    redraw(e);
}

void explorer_close(struct console *con)
{
    struct explorer *e = ex_for(con);
    if (!e)
        return;
    drop_thumbs(e);
    e->used = 0;
}

void explorer_repaint(struct console *con, uint32_t x, uint32_t y, uint32_t w,
                      uint32_t h)
{
    struct explorer *e = ex_for(con);
    if (!e)
        return;
    if (e->dirty || e->gen != ramfs_generation()) {
        int keep_mode = e->mode;
        relist(e);
        if (keep_mode == MODE_RENAME && e->edit_item >= e->n)
            e->mode = MODE_NONE;
    }
    e->bx = x; e->by = y; e->bw = w; e->bh = h;
    clamp_scroll(e);
    ex_paint(e, x, y, w, h);
}

int explorer_wants_esc(struct console *con)
{
    struct explorer *e = ex_for(con);
    return e && (e->mode != MODE_NONE || e->search_on || e->qn ||
                 e->dragging || e->boxing);
}

static void move_cursor(struct explorer *e, int to)
{
    if (!e->n)
        return;
    if (to < 0) to = 0;
    if (to >= e->n) to = e->n - 1;
    if (kb_mods() & KB_SHIFT) {          // extend from the anchor
        int a = e->anchor < to ? e->anchor : to;
        int b = e->anchor < to ? to : e->anchor;
        for (int i = 0; i < e->n; i++)
            e->items[i].sel = (uint8_t)(i >= a && i <= b);
        e->cursor = to;
    } else
        select_only(e, to);
    show_item(e, to);
    e->status[0] = 0;
    redraw(e);
}

static void type_ahead(struct explorer *e, char c)
{
    for (int k = 1; k <= e->n; k++) {    // next item starting with c
        int i = (e->cursor + k) % e->n;
        if (lower(ex_base(e->items[i].path)[0]) == lower(c)) {
            move_cursor(e, i);
            return;
        }
    }
}

static void search_key(struct explorer *e, char c)
{
    if (c == 27) {
        e->search_on = 0;
        e->qn = 0;
        e->query[0] = 0;
    } else if (c == '\n') {
        e->search_on = 0;
    } else if (c == '\b') {
        if (e->qn)
            e->query[--e->qn] = 0;
    } else if (c >= 32 && c < 127 && e->qn < EX_QUERY - 1) {
        e->query[e->qn++] = c;
        e->query[e->qn] = 0;
    } else
        return;
    e->scroll = 0;
    relist(e);
    redraw(e);
}

void explorer_input(struct console *con, char c)
{
    struct explorer *e = ex_for(con);
    if (!e)
        return;
    if (e->mode == MODE_RENAME) {
        rename_key(e, c);
        return;
    }
    if (e->mode == MODE_PROPS) {
        if (c == 27 || c == '\n') {
            e->mode = MODE_NONE;
            redraw(e);
        }
        return;
    }
    if (e->mode == MODE_CONFIRM) {
        if (c == '\n')
            confirm_yes(e);
        else if (c == 27) {
            e->mode = MODE_NONE;
            redraw(e);
        }
        return;
    }
    if (e->search_on) {
        search_key(e, c);
        return;
    }
    if (c == 27 && e->qn) {              // ESC leaves the search results
        go_raw(e, e->dir);
        redraw(e);
        return;
    }

    int cols = ex_cols(e);
    if (c == KEY_RIGHT)      move_cursor(e, e->cursor + 1);
    else if (c == KEY_LEFT)  move_cursor(e, e->cursor - 1);
    else if (c == KEY_DOWN)  move_cursor(e, e->cursor + cols);
    else if (c == KEY_UP)    move_cursor(e, e->cursor - cols);
    else if (c == KEY_HOME)  move_cursor(e, 0);
    else if (c == KEY_END)   move_cursor(e, e->n - 1);
    else if (c == KEY_PGDN)  move_cursor(e, e->cursor + cols * 5);
    else if (c == KEY_PGUP)  move_cursor(e, e->cursor - cols * 5);
    else if (c == '\n') {
        if (ex_nsel(e) == 1 || e->n)
            open_item(e, e->cursor);
    }
    else if (c == '\b')      { go_up(e); redraw(e); }
    else if (c == KEY_DEL)   run_cmd(e, ex_in_trash(e) ? CMD_PURGE : CMD_DELETE);
    else if (c == KEY_F2)    run_cmd(e, CMD_RENAME);
    else if (c == KEY_F5)    { relist(e); redraw(e); }
    else if (c == KEY_CTRL('a')) {
        for (int i = 0; i < e->n; i++) e->items[i].sel = 1;
        redraw(e);
    }
    else if (c == KEY_CTRL('c')) run_cmd(e, CMD_COPY);
    else if (c == KEY_CTRL('x')) run_cmd(e, CMD_CUT);
    else if (c == KEY_CTRL('v')) run_cmd(e, CMD_PASTE);
    else if (c == KEY_CTRL('n')) run_cmd(e, CMD_NEWFOLDER);
    else if (c == KEY_CTRL('f')) { e->search_on = 1; redraw(e); }
    else if (c >= 33 && c < 127 && e->n) type_ahead(e, c);
}

// which drop target is under the pointer: a folder item or a place
static void drop_target(struct explorer *e, int mx, int my, int *kind,
                        int *idx)
{
    struct ex_hit h = ex_hit_test(e, mx, my);
    *kind = HIT_NONE;
    *idx = -1;
    if (h.kind == HIT_ITEM && e->items[h.idx].is_dir && !e->items[h.idx].sel) {
        *kind = HIT_ITEM;
        *idx = h.idx;
    } else if (h.kind == HIT_PLACE) {
        *kind = HIT_PLACE;
        *idx = h.idx;
    }
}

static void box_select(struct explorer *e)
{
    int32_t x0 = e->box_x0 < e->box_x1 ? e->box_x0 : e->box_x1;
    int32_t x1 = e->box_x0 < e->box_x1 ? e->box_x1 : e->box_x0;
    int32_t y0 = e->box_y0 < e->box_y1 ? e->box_y0 : e->box_y1;
    int32_t y1 = e->box_y0 < e->box_y1 ? e->box_y1 : e->box_y0;
    for (int i = 0; i < e->n; i++) {
        int32_t x, y, w, h;
        ex_item_rect(e, i, &x, &y, &w, &h);
        y += e->scroll;                  // box lives in content coords
        e->items[i].sel = (uint8_t)(x < x1 && x + w > x0 && y < y1 && y + h > y0);
    }
}

static void press(struct explorer *e, int mx, int my)
{
    struct ex_hit h = ex_hit_test(e, mx, my);
    e->press = h;
    e->press_x = mx;
    e->press_y = my;
    if (e->mode == MODE_RENAME && !(h.kind == HIT_ITEM && h.idx == e->edit_item))
        finish_rename(e);
    if (h.kind != HIT_SEARCH && e->search_on) {
        e->search_on = 0;
        redraw(e);
    }
    e->status[0] = 0;
    int mods = kb_mods();
    switch (h.kind) {
    case HIT_OK:
    case HIT_NO:   e->mode = MODE_NONE; redraw(e); return;
    case HIT_YES:  confirm_yes(e); return;
    case HIT_PANEL: return;
    case HIT_BACK: go_back(e); redraw(e); return;
    case HIT_FWD:  go_fwd(e); redraw(e); return;
    case HIT_UP:   go_up(e); redraw(e); return;
    case HIT_CRUMB: {
        char d[PATH_MAX];
        cpy(d, e->crumb_path[h.idx], PATH_MAX);
        go(e, d);
        redraw(e);
        return;
    }
    case HIT_SEARCH: e->search_on = 1; redraw(e); return;
    case HIT_CMD:  run_cmd(e, e->cmds[h.idx]); return;
    case HIT_PLACE: {
        const struct ex_place *pl;
        int n = ex_places(&pl);
        if (h.idx < n) {
            go(e, pl[h.idx].path);
            redraw(e);
        }
        return;
    }
    case HIT_HEAD: set_sort(e, (enum ex_sort)h.idx); return;
    case HIT_SCROLL: {
        uint32_t cx, cy, cw, ch;
        ex_content(e, &cx, &cy, &cw, &ch);
        int32_t total = ex_content_height(e);
        if (total > (int32_t)ch)
            e->scroll = (int32_t)((int64_t)(my - (int)cy) * total / (int32_t)ch)
                        - (int32_t)ch / 2;
        clamp_scroll(e);
        redraw(e);
        return;
    }
    case HIT_ITEM: {
        uint64_t now = timer_uptime_ms();
        int dbl = h.idx == e->click_item && now - e->click_ms < DBL_MS &&
                  !(mods & (KB_CTRL | KB_SHIFT));
        e->click_ms = now;
        e->click_item = h.idx;
        if (dbl) {
            e->click_item = -1;
            select_only(e, h.idx);
            open_item(e, h.idx);
            e->press.kind = HIT_NONE;     // no drag after an open
            return;
        }
        if (mods & KB_CTRL) {
            e->items[h.idx].sel ^= 1;
            e->cursor = h.idx;
            e->anchor = h.idx;
        } else if (mods & KB_SHIFT) {
            int a = e->anchor < h.idx ? e->anchor : h.idx;
            int b = e->anchor < h.idx ? h.idx : e->anchor;
            for (int i = 0; i < e->n; i++)
                e->items[i].sel = (uint8_t)(i >= a && i <= b);
            e->cursor = h.idx;
        } else if (!e->items[h.idx].sel)
            select_only(e, h.idx);
        else
            e->cursor = h.idx;            // keep a group for dragging
        redraw(e);
        return;
    }
    case HIT_EMPTY:
        if (!(mods & KB_CTRL))
            for (int i = 0; i < e->n; i++) e->items[i].sel = 0;
        e->boxing = 1;
        e->box_x0 = e->box_x1 = mx;
        e->box_y0 = e->box_y1 = my + e->scroll;
        redraw(e);
        return;
    default:
        return;
    }
}

static void move(struct explorer *e, int mx, int my)
{
    if (e->boxing) {
        e->box_x1 = mx;
        e->box_y1 = my + e->scroll;
        uint32_t cx, cy, cw, ch;
        ex_content(e, &cx, &cy, &cw, &ch);
        if (my > (int)(cy + ch) - 10) e->scroll += 12;     // edge scroll
        else if (my < (int)cy + 10) e->scroll -= 12;
        clamp_scroll(e);
        box_select(e);
        redraw(e);
        return;
    }
    if (e->press.kind != HIT_ITEM || ex_in_trash(e) || e->qn)
        return;
    int dx = mx - e->press_x, dy = my - e->press_y;
    if (!e->dragging && dx * dx + dy * dy < DRAG_PX * DRAG_PX)
        return;
    if (!e->dragging) {
        e->dragging = 1;
        e->drop_kind = -1;
    }
    int k, i;
    drop_target(e, mx, my, &k, &i);
    if (k != e->drop_kind || i != e->drop_idx) {
        e->drop_kind = k;
        e->drop_idx = i;
        int n = ex_nsel(e);
        if (k == HIT_ITEM)
            say_count(e, (kb_mods() & KB_CTRL) ? "Copy " : "Move ", n, " here");
        else if (k == HIT_PLACE)
            say_count(e, "Move ", n, " here");
        else
            say_count(e, "Dragging ", n,
                      " -- drop on a folder, or on the desktop");
        redraw(e);
    }
}

static void release(struct explorer *e, int mx, int my)
{
    if (e->boxing) {
        e->boxing = 0;
        redraw(e);
        return;
    }
    if (!e->dragging)
        return;
    e->dragging = 0;
    int copy = (kb_mods() & KB_CTRL) != 0;
    int inside = mx >= (int)e->bx && mx < (int)(e->bx + e->bw) &&
                 my >= (int)e->by && my < (int)(e->by + e->bh);
    if (e->drop_kind == HIT_ITEM && e->drop_idx >= 0) {
        char d[PATH_MAX];
        cpy(d, e->items[e->drop_idx].path, PATH_MAX);
        drop_into(e, d, copy);
    } else if (e->drop_kind == HIT_PLACE) {
        const struct ex_place *pl;
        int n = ex_places(&pl);
        if (e->drop_idx < n)
            drop_into(e, pl[e->drop_idx].path, copy);
    } else if (!inside && !wm_hit(mx, my) &&
               my < (int)(gfx_height() - TASKBAR_H)) {
        drop_into(e, "/", copy);          // out onto the desktop
    } else {
        e->status[0] = 0;
        redraw(e);
    }
    e->drop_kind = HIT_NONE;
}

void explorer_pointer(struct console *con, int mx, int my, int left)
{
    struct explorer *e = ex_for(con);
    if (!e)
        return;
    if (left && !e->left) {
        e->left = 1;
        press(e, mx, my);
    } else if (left)
        move(e, mx, my);
    else {
        e->left = 0;
        release(e, mx, my);
        e->press.kind = HIT_NONE;
    }
}

void explorer_wheel(struct console *con, int dz)
{
    struct explorer *e = ex_for(con);
    if (!e || e->mode == MODE_PROPS || e->mode == MODE_CONFIRM)
        return;
    e->scroll += dz * WHEEL_PX;
    clamp_scroll(e);
    redraw(e);
}

// --- right-click menus -------------------------------------------------------------

enum ctx_act {
    ACT_OPEN, ACT_CUT, ACT_COPY, ACT_DELETE, ACT_RENAME, ACT_LOCK, ACT_PROPS,
    ACT_RESTORE, ACT_PURGE, ACT_NEWFOLDER, ACT_NEWFILE, ACT_PASTE, ACT_VIEW,
    ACT_SORT_NAME, ACT_SORT_DATE, ACT_REFRESH, ACT_EMPTY,
};

static const char *ctx_items[CTX_MAX];
static enum ctx_act ctx_acts[CTX_MAX];
static int ctx_n;

static void ctx_add(const char *label, enum ctx_act a)
{
    if (ctx_n < CTX_MAX) {
        ctx_items[ctx_n] = label;
        ctx_acts[ctx_n++] = a;
    }
}

int explorer_context(struct console *con, int mx, int my,
                     const char *const **items)
{
    struct explorer *e = ex_for(con);
    if (!e || e->mode == MODE_PROPS || e->mode == MODE_CONFIRM)
        return 0;
    if (e->mode == MODE_RENAME)
        finish_rename(e);
    struct ex_hit h = ex_hit_test(e, mx, my);
    ctx_n = 0;
    int trash = ex_in_trash(e);
    if (h.kind == HIT_ITEM) {
        if (!e->items[h.idx].sel)
            select_only(e, h.idx);
        e->cursor = h.idx;
        redraw(e);
        if (trash) {
            ctx_add("Restore", ACT_RESTORE);
            ctx_add("Delete forever", ACT_PURGE);
            ctx_add("Properties", ACT_PROPS);
        } else {
            ctx_add("Open", ACT_OPEN);
            ctx_add("Cut", ACT_CUT);
            ctx_add("Copy", ACT_COPY);
            ctx_add("Delete", ACT_DELETE);
            ctx_add("Rename", ACT_RENAME);
            if (!e->items[h.idx].is_dir)
                ctx_add("Lock with FileSafe", ACT_LOCK);
            ctx_add("Properties", ACT_PROPS);
        }
    } else if (h.kind == HIT_EMPTY) {
        for (int i = 0; i < e->n; i++) e->items[i].sel = 0;
        redraw(e);
        if (trash) {
            ctx_add("Empty Recycle Bin", ACT_EMPTY);
            ctx_add(e->view == EX_ICONS ? "Details view" : "Icons view", ACT_VIEW);
            ctx_add("Refresh", ACT_REFRESH);
        } else {
            ctx_add("New folder", ACT_NEWFOLDER);
            ctx_add("New text file", ACT_NEWFILE);
            if (fs_clip_count())
                ctx_add("Paste", ACT_PASTE);
            ctx_add(e->view == EX_ICONS ? "Details view" : "Icons view", ACT_VIEW);
            ctx_add("Sort by name", ACT_SORT_NAME);
            ctx_add("Sort by date", ACT_SORT_DATE);
            ctx_add("Refresh", ACT_REFRESH);
            ctx_add("Properties", ACT_PROPS);
        }
    }
    *items = ctx_items;
    return ctx_n;
}

void explorer_context_pick(struct console *con, int idx)
{
    struct explorer *e = ex_for(con);
    if (!e || idx < 0 || idx >= ctx_n)
        return;
    switch (ctx_acts[idx]) {
    case ACT_OPEN:      open_item(e, e->cursor); break;
    case ACT_CUT:       run_cmd(e, CMD_CUT); break;
    case ACT_COPY:      run_cmd(e, CMD_COPY); break;
    case ACT_DELETE:    run_cmd(e, CMD_DELETE); break;
    case ACT_RENAME:    run_cmd(e, CMD_RENAME); break;
    case ACT_LOCK:      lock_sel(e); break;
    case ACT_PROPS:     e->mode = MODE_PROPS; redraw(e); break;
    case ACT_RESTORE:   run_cmd(e, CMD_RESTORE); break;
    case ACT_PURGE:     run_cmd(e, CMD_PURGE); break;
    case ACT_EMPTY:     run_cmd(e, CMD_EMPTY); break;
    case ACT_NEWFOLDER: run_cmd(e, CMD_NEWFOLDER); break;
    case ACT_NEWFILE:   run_cmd(e, CMD_NEWFILE); break;
    case ACT_PASTE:     run_cmd(e, CMD_PASTE); break;
    case ACT_VIEW:      run_cmd(e, CMD_VIEW); break;
    case ACT_SORT_NAME: e->sort_desc = 1; e->sort = SORT_DATE;
                        set_sort(e, SORT_NAME); break;
    case ACT_SORT_DATE: e->sort = SORT_NAME; set_sort(e, SORT_DATE); break;
    case ACT_REFRESH:   relist(e); redraw(e); break;
    }
}
