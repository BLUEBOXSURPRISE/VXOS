#include "boardmgr.h"
#include "gfx.h"
#include "wm.h"
#include "proc.h"
#include "apps.h"
#include "mm.h"
#include "heap.h"
#include "timer.h"
#include "kb.h"

// BoardManager: VXOS's task manager. Everything running on the TaskBoard
// kernel on one board -- the open app windows and the programs (ring-3
// processes) -- with CPU and memory, and End task for anything stuck.

#define BM_MAX       48
#define BM_REFRESH   (TIMER_HZ)          // new numbers once a second
#define BM_HEAD_H    56                  // the navy title band
#define BM_CARD_H    64
#define BM_PAD       12
#define BM_ROW_H     24
#define BM_FOOT_H    44

#define C_BG       0xF3F5F9
#define C_BAND     0x22305A
#define C_BAND_SUB 0xAFC0E8
#define C_CARD     0xFFFFFF
#define C_EDGE     0xD5DBE6
#define C_INK      0x1E2433
#define C_SOFT     0x6B7385
#define C_SEL      0xD6E4FF
#define C_ZEBRA    0xF8F9FC
#define C_CPU      0x2F6FDE
#define C_MEM      0x8E24AA
#define C_GOOD     0x16A34A
#define C_WAIT     0xB7791F
#define C_END      0xD93636
#define C_END_OFF  0xC9CED8

enum kind { K_APP, K_PROG };

struct row {
    enum kind kind;
    int id;                              // window slot or pid
    char name[32];
    int threads;
    int cpu;                             // percent, programs only
    uint64_t pages;
    const char *status;
};

static struct {
    struct console *con;
    struct row rows[BM_MAX];
    int n, sel, sel_id, sel_kind, scroll;
    int prev_left;
    uint64_t last_refresh;
    uint64_t last_ticks;                 // timer ticks at the last sample
    int prev_pid[BM_MAX];
    uint64_t prev_cpu[BM_MAX];
    int nprev;
    int cpu_total;
    uint32_t bx, by, bw, bh;             // where we last drew
} B;

// --- numbers ------------------------------------------------------------------------

static void cpy(char *d, const char *s, int max)
{
    int i = 0;
    for (; s[i] && i < max - 1; i++) d[i] = s[i];
    d[i] = 0;
}

static int utoa(uint64_t v, char *out)
{
    char t[24];
    int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int i = 0; i < n; i++) out[i] = t[n - 1 - i];
    out[n] = 0;
    return n;
}

static void cat(char *d, const char *s)
{
    while (*d) d++;
    while (*s) *d++ = *s++;
    *d = 0;
}

static void cat_num(char *d, uint64_t v)
{
    char t[24];
    utoa(v, t);
    cat(d, t);
}

static void fmt_mem(char *d, uint64_t bytes)
{
    d[0] = 0;
    if (bytes >= 10ull * 1024 * 1024) {
        cat_num(d, bytes >> 20);
        cat(d, " MB");
    } else {
        uint64_t kb = (bytes + 1023) >> 10;
        if (kb >= 1024) {                // 1.0 .. 9.9 MB
            cat_num(d, kb / 1024);
            cat(d, ".");
            cat_num(d, (kb % 1024) * 10 / 1024);
            cat(d, " MB");
        } else {
            cat_num(d, kb);
            cat(d, " KB");
        }
    }
}

// --- the list -----------------------------------------------------------------------

static const char *state_name(enum proc_state s)
{
    if (s == P_READY)   return "Running";
    if (s == P_SLEEP)   return "Sleeping";
    return "Waiting";
}

static void refresh(void)
{
    uint64_t now = timer_ticks();
    uint64_t span = now - B.last_ticks;
    if (!span) span = 1;

    int slots[WM_MAX_WINDOWS];
    enum app_id apps[WM_MAX_WINDOWS];
    int focused;
    int nw = wm_enum(slots, apps, &focused, WM_MAX_WINDOWS);
    int n = 0;
    for (int i = 0; i < nw && n < BM_MAX; i++) {
        if (apps[i] == APP_BOARD)
            continue;                    // not ourselves
        struct row *r = &B.rows[n++];
        r->kind = K_APP;
        r->id = slots[i];
        cpy(r->name, app_name(apps[i]), sizeof r->name);
        r->threads = 0;
        r->cpu = -1;
        r->pages = 0;
        r->status = wm_is_minimised(slots[i]) ? "Minimised" : "Open";
    }

    static struct proc_info pi[BM_MAX];
    int np = proc_list(pi, BM_MAX);
    int new_pid[BM_MAX];
    uint64_t new_cpu[BM_MAX];
    int total = 0;
    for (int i = 0; i < np && n < BM_MAX; i++) {
        uint64_t before = pi[i].ticks;
        for (int k = 0; k < B.nprev; k++)
            if (B.prev_pid[k] == pi[i].pid) { before = B.prev_cpu[k]; break; }
        uint64_t used = pi[i].ticks - before;
        int pct = (int)(used * 100 / span);
        if (pct > 100) pct = 100;
        total += pct;
        new_pid[i] = pi[i].pid;
        new_cpu[i] = pi[i].ticks;
        struct row *r = &B.rows[n++];
        r->kind = K_PROG;
        r->id = pi[i].pid;
        cpy(r->name, pi[i].name, sizeof r->name);
        r->threads = pi[i].threads;
        r->cpu = pct;
        r->pages = pi[i].pages;
        r->status = state_name(pi[i].state);
    }
    B.nprev = np < BM_MAX ? np : BM_MAX;
    for (int i = 0; i < B.nprev; i++) {
        B.prev_pid[i] = new_pid[i];
        B.prev_cpu[i] = new_cpu[i];
    }
    B.cpu_total = total > 100 ? 100 : total;
    B.n = n;
    B.last_ticks = now;
    B.last_refresh = now;

    // keep the same thing selected as the list changes underneath
    B.sel = -1;
    for (int i = 0; i < n; i++)
        if ((int)B.rows[i].kind == B.sel_kind && B.rows[i].id == B.sel_id)
            B.sel = i;
}

// --- painting -----------------------------------------------------------------------

static void bar(uint32_t x, uint32_t y, uint32_t w, int pct, uint32_t col)
{
    gfx_fill_rect_r(x, y, w, 8, 4, 0xE6EAF2);
    if (pct > 0) {
        uint32_t f = w * (uint32_t)(pct > 100 ? 100 : pct) / 100;
        if (f < 8) f = 8;
        gfx_fill_rect_r(x, y, f, 8, 4, col);
    }
}

static void card(uint32_t x, uint32_t y, uint32_t w, const char *label,
                 const char *value, const char *sub, int pct, uint32_t col)
{
    gfx_fill_rect_r(x, y, w, BM_CARD_H, 8, C_CARD);
    gfx_rect_r(x, y, w, BM_CARD_H, 8, C_EDGE);
    gfx_fill_rect(x, y + 10, 4, BM_CARD_H - 20, col);
    gfx_text_fg(x + 14, y + 8, label, C_SOFT);
    gfx_text_scaled(x + 14, y + 26, value, C_INK, 2, 0);
    if (sub)
        gfx_text_fg(x + 14 + (uint32_t)(2 * 8 * 7), y + 34, sub, C_SOFT);
    if (pct >= 0)
        bar(x + 14, y + BM_CARD_H - 14, w - 28, pct, col);
}

// the little kanban logo: three columns of cards
static void logo(uint32_t x, uint32_t y)
{
    gfx_fill_rect_r(x, y, 34, 30, 5, 0xFFFFFF);
    static const int cards[3] = { 3, 2, 1 };
    static const uint32_t cols[3] = { 0xF4A300, 0x2F6FDE, 0x16A34A };
    for (int c = 0; c < 3; c++)
        for (int k = 0; k < cards[c]; k++)
            gfx_fill_rect(x + 4 + (uint32_t)c * 10, y + 5 + (uint32_t)k * 7, 7, 5,
                          cols[c]);
}

static uint32_t list_top(void)
{
    return B.by + BM_HEAD_H + BM_PAD + BM_CARD_H + BM_PAD;
}

static int rows_visible(void)
{
    int h = (int)B.bh - (int)(list_top() - B.by) - BM_ROW_H - BM_FOOT_H;
    return h > 0 ? h / BM_ROW_H : 0;
}

// column x offsets as fractions of the width
static uint32_t colx(int i)
{
    static const int pct[7] = { 0, 34, 47, 57, 67, 78, 89 };
    return B.bx + BM_PAD + 10 + (B.bw - 2 * BM_PAD - 20) * (uint32_t)pct[i] / 100;
}

static void end_button(uint32_t *x, uint32_t *y, uint32_t *w, uint32_t *h)
{
    *w = 120; *h = 30;
    *x = B.bx + B.bw - BM_PAD - *w;
    *y = B.by + B.bh - BM_FOOT_H + (BM_FOOT_H - *h) / 2;
}

static void paint(void)
{
    uint32_t x = B.bx, y = B.by, w = B.bw, h = B.bh;
    gfx_fill_rect(x, y, w, h, C_BG);

    // title band
    gfx_fill_rect(x, y, w, BM_HEAD_H, C_BAND);
    logo(x + BM_PAD, y + 13);
    gfx_text_scaled(x + BM_PAD + 46, y + 8, "BoardManager", 0xFFFFFF, 2, 0);
    gfx_text_fg(x + BM_PAD + 46, y + 36, "Everything running on the TaskBoard kernel",
                C_BAND_SUB);

    // summary cards
    uint32_t cy = y + BM_HEAD_H + BM_PAD;
    uint32_t cw = (w - 5 * BM_PAD) / 4;
    char v[32], s[40];
    v[0] = 0; cat_num(v, (uint64_t)B.cpu_total); cat(v, "%");
    card(x + BM_PAD, cy, cw, "CPU (programs)", v, 0, B.cpu_total, C_CPU);

    uint64_t total = mm_total_usable(), freeb = mm_free_bytes();
    uint64_t used = total > freeb ? total - freeb : 0;
    fmt_mem(v, used);
    s[0] = 0; cat(s, "of "); fmt_mem(s + 3, total);
    card(x + 2 * BM_PAD + cw, cy, cw, "Memory", v, s,
         total ? (int)(used * 100 / total) : 0, C_MEM);

    int napps = 0, nprog = 0;
    for (int i = 0; i < B.n; i++) {
        if (B.rows[i].kind == K_APP) napps++;
        else nprog++;
    }
    v[0] = 0; cat_num(v, (uint64_t)nprog);
    s[0] = 0; cat_num(s, (uint64_t)napps); cat(s, napps == 1 ? " app" : " apps");
    card(x + 3 * BM_PAD + 2 * cw, cy, cw, "Programs", v, s, -1, C_GOOD);

    uint64_t up = timer_uptime_ms() / 1000;
    v[0] = 0;
    if (up >= 3600) { cat_num(v, up / 3600); cat(v, "h "); }
    cat_num(v, up / 60 % 60); cat(v, "m ");
    cat_num(v, up % 60); cat(v, "s");
    s[0] = 0; cat(s, "kernel heap "); fmt_mem(s + 12, heap_used());
    card(x + 4 * BM_PAD + 3 * cw, cy, cw, "Up time", v, 0, -1, C_WAIT);
    gfx_text_fg(x + 4 * BM_PAD + 3 * cw + 14, cy + BM_CARD_H - 18, s, C_SOFT);

    // the list
    uint32_t ly = list_top();
    uint32_t lw = w - 2 * BM_PAD;
    uint32_t lh = h - (ly - y) - BM_FOOT_H;
    gfx_fill_rect_r(x + BM_PAD, ly, lw, lh, 8, C_CARD);
    gfx_rect_r(x + BM_PAD, ly, lw, lh, 8, C_EDGE);
    static const char *heads[7] = { "Name", "Type", "PID", "Threads", "CPU",
                                     "Memory", "Status" };
    for (int i = 0; i < 7; i++)
        gfx_text_fg(colx(i), ly + 4, heads[i], C_SOFT);
    gfx_fill_rect(x + BM_PAD + 1, ly + BM_ROW_H - 1, lw - 2, 1, C_EDGE);

    int vis = rows_visible();
    if (B.scroll > B.n - vis) B.scroll = B.n - vis;
    if (B.scroll < 0) B.scroll = 0;
    gfx_clip_push((int32_t)x + BM_PAD + 1, (int32_t)ly + BM_ROW_H,
                  (int32_t)lw - 2, (int32_t)(lh - BM_ROW_H - 4));
    for (int k = 0; k < vis && B.scroll + k < B.n; k++) {
        int i = B.scroll + k;
        struct row *r = &B.rows[i];
        uint32_t ry = ly + BM_ROW_H + (uint32_t)k * BM_ROW_H;
        if (i == B.sel)
            gfx_fill_rect(x + BM_PAD + 2, ry, lw - 4, BM_ROW_H, C_SEL);
        else if (k & 1)
            gfx_fill_rect(x + BM_PAD + 2, ry, lw - 4, BM_ROW_H, C_ZEBRA);
        uint32_t ty = ry + 4;
        uint32_t dot = r->kind == K_APP ? 0x22305A : C_GOOD;
        gfx_fill_circle(colx(0) + 4, ty + 8, 4, dot);
        gfx_text_fg(colx(0) + 14, ty, r->name, C_INK);
        gfx_text_fg(colx(1), ty, r->kind == K_APP ? "App" : "Program", C_SOFT);
        char t[24];
        if (r->kind == K_PROG) {
            utoa((uint64_t)r->id, t);
            gfx_text_fg(colx(2), ty, t, C_INK);
            utoa((uint64_t)r->threads, t);
            gfx_text_fg(colx(3), ty, t, C_INK);
            t[0] = 0; cat_num(t, (uint64_t)r->cpu); cat(t, "%");
            gfx_text_fg(colx(4), ty, t, r->cpu >= 50 ? C_END : C_INK);
            fmt_mem(t, r->pages * 4096);
            gfx_text_fg(colx(5), ty, t, C_INK);
        } else {
            for (int c = 2; c <= 5; c++)
                gfx_text_fg(colx(c), ty, "-", C_EDGE);
        }
        uint32_t sc = r->status[0] == 'R' || r->status[0] == 'O' ? C_GOOD : C_WAIT;
        gfx_text_fg(colx(6), ty, r->status, sc);
    }
    if (!B.n)
        gfx_text_fg(colx(0), ly + BM_ROW_H + 8, "Nothing else is running.", C_SOFT);
    gfx_clip_pop();

    // footer: hint + End task
    uint32_t fy = y + h - BM_FOOT_H;
    gfx_text_fg(x + BM_PAD, fy + 14,
                "Click a row, then End task (or press Delete).  Up/Down move.",
                C_SOFT);
    uint32_t ex, ey, ew, eh;
    end_button(&ex, &ey, &ew, &eh);
    uint32_t ec = B.sel >= 0 ? C_END : C_END_OFF;
    gfx_fill_rect_r(ex, ey, ew, eh, 6, ec);
    gfx_text_fg(ex + (ew - 8 * 8) / 2, ey + 7, "End task", 0xFFFFFF);
}

// --- acting -------------------------------------------------------------------------

static void redraw(void)
{
    if (B.con)
        wm_repaint_con(B.con);
}

static void select_row(int i)
{
    if (i < 0 || i >= B.n)
        return;
    B.sel = i;
    B.sel_kind = (int)B.rows[i].kind;
    B.sel_id = B.rows[i].id;
    int vis = rows_visible();
    if (i < B.scroll) B.scroll = i;
    if (vis > 0 && i >= B.scroll + vis) B.scroll = i - vis + 1;
}

static void end_selected(void)
{
    if (B.sel < 0 || B.sel >= B.n)
        return;
    struct row *r = &B.rows[B.sel];
    if (r->kind == K_PROG)
        proc_kill(r->id);
    else
        wm_close_slot(r->id);
    B.sel = -1;
    B.sel_id = -1;
    refresh();
    redraw();
}

void boardmgr_open(struct console *con)
{
    B.con = con;
    B.sel = -1;
    B.sel_id = -1;
    B.scroll = 0;
    B.nprev = 0;
    B.last_ticks = timer_ticks();
    refresh();
}

void boardmgr_close(struct console *con)
{
    if (B.con == con)
        B.con = 0;
}

void boardmgr_repaint(struct console *con, uint32_t x, uint32_t y,
                      uint32_t w, uint32_t h)
{
    if (con != B.con)
        return;
    B.bx = x; B.by = y; B.bw = w; B.bh = h;
    paint();
}

void boardmgr_tick(void)
{
    if (B.con && timer_ticks() - B.last_refresh >= BM_REFRESH) {
        refresh();
        redraw();
    }
}

void boardmgr_input(struct console *con, char c)
{
    if (con != B.con)
        return;
    if (c == KEY_UP)
        select_row(B.sel < 0 ? 0 : B.sel - 1);
    else if (c == KEY_DOWN)
        select_row(B.sel < 0 ? 0 : B.sel + 1);
    else if (c == KEY_DEL)
        end_selected();
    else if (c == KEY_F5)
        refresh();
    else
        return;
    redraw();
}

void boardmgr_pointer(struct console *con, int mx, int my, int left)
{
    if (con != B.con)
        return;
    int press = left && !B.prev_left;
    B.prev_left = left;
    if (!press)
        return;
    uint32_t ex, ey, ew, eh;
    end_button(&ex, &ey, &ew, &eh);
    if (mx >= (int)ex && mx < (int)(ex + ew) && my >= (int)ey && my < (int)(ey + eh)) {
        end_selected();
        return;
    }
    int top = (int)list_top() + BM_ROW_H;
    if (my >= top && mx >= (int)B.bx + BM_PAD && mx < (int)(B.bx + B.bw) - BM_PAD) {
        int k = (my - top) / BM_ROW_H;
        if (k < rows_visible() && B.scroll + k < B.n) {
            select_row(B.scroll + k);
            redraw();
        }
    }
}

void boardmgr_wheel(struct console *con, int dz)
{
    if (con != B.con)
        return;
    B.scroll += dz > 0 ? 3 : -3;
    redraw();
}
