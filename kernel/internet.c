#include "internet.h"
#include "web.h"
#include "http.h"
#include "net.h"
#include "gfx.h"
#include "font.h"
#include "wm.h"
#include "kb.h"
#include "apps.h"
#include "marks.h"
#include "files.h"
#include "ramfs.h"
#include "fsops.h"
#include "store.h"
#include "pcsafe.h"
#include "desktop.h"
#include "kupdate.h"
#include "version.h"
#include "logo.h"
#include "portio.h"

// The VXOS Internet app. Everything in the window is drawn here; pages
// come from web.c. Addresses:
//   vxos:home / vxos:news / vxos:comments / vxos:ideas / vxos:updates
//   vxos:search?q=...          the VXOS search engine (on the server)
//   server:/path               any page on the VXOS server
//   file:/path                 a file on this computer
//   http(s)://...              the real web, through the server's /fetch

#define TOP_H        52
#define QUICK_H      38
#define STATUS_H     26
#define SCROLL_W     12
#define HIST_MAX     16
#define PAGE_MAX     (768 * 1024)
#define LINE_STEP    40
#define MAX_PILLS    12

#define COL_CHROME   0xF3F4F7
#define COL_LINE     0xE0E2E7
#define COL_TEXT     0x1F2328
#define COL_SOFT     0x6B7280
#define COL_FAINT    0xA0A6B0
#define COL_ACCENT   0xE53935
#define COL_BLUE     0x2F6FDE
#define COL_PILL     0xFFFFFF
#define COL_PILL_ED  0xD5D8DE
#define COL_STAR     0xF5B400
#define COL_SCROLL   0xC4C8D0
#define COL_LOCK     0x2E9E5B

enum view { V_HOME, V_PAGE };

static struct {
    struct console *con;
    int open;
    enum view view;
    char url[WEB_URL_MAX];              // what the address bar shows
    char typed[WEB_URL_MAX];
    int tn;
    int omni;                           // typing goes to the address bar
    int omni_all;                       // ...and the first key replaces it
    char back[HIST_MAX][WEB_URL_MAX];
    int nback;
    char fwd[HIST_MAX][WEB_URL_MAX];
    int nfwd;
    int32_t scroll;
    char status[160];
    int loading;
    uint32_t bx, by, bw, bh;
    // quick bar pills (filled while painting)
    int npills;
    uint32_t pill_x0[MAX_PILLS], pill_x1[MAX_PILLS];
    char pill_url[MAX_PILLS][96];
    // home page bookmark tiles
    int ntiles;
    uint32_t tile_x[6], tile_y[6];
    char tile_url[6][96];
    uint8_t left;
    int drag_scroll;
    int32_t drag_y0, drag_s0;
    char upd_msg[160];                  // the Updates page's latest result
} I;

static uint8_t page_buf[PAGE_MAX];

// --- helpers ----------------------------------------------------------------------

static int slen(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static void cpy(char *d, const char *s, int max)
{
    int i = 0;
    for (; s[i] && i < max - 1; i++)
        d[i] = s[i];
    d[i] = 0;
}

static int starts(const char *s, const char *p)
{
    for (int i = 0; p[i]; i++)
        if (s[i] != p[i])
            return 0;
    return 1;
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

static void cat(char *d, const char *s, int max)
{
    int n = slen(d);
    for (int i = 0; s[i] && n < max - 1; i++)
        d[n++] = s[i];
    d[n] = 0;
}

static void say(const char *a, const char *b)
{
    I.status[0] = 0;
    cat(I.status, a, sizeof I.status);
    if (b)
        cat(I.status, b, sizeof I.status);
}

static void redraw(void)
{
    if (I.con)
        wm_repaint_con(I.con);
}

// show it now: loads block, so paint before the wait starts
static void flush_now(void)
{
    redraw();
    gfx_present();
}

static void page_rect(uint32_t *x, uint32_t *y, uint32_t *w, uint32_t *h)
{
    *x = I.bx;
    *y = I.by + TOP_H + QUICK_H;
    *w = I.bw > SCROLL_W ? I.bw - SCROLL_W : 0;
    uint32_t used = TOP_H + QUICK_H + STATUS_H;
    *h = I.bh > used ? I.bh - used : 0;
}

static void clamp_scroll(void)
{
    uint32_t px, py, pw, ph;
    page_rect(&px, &py, &pw, &ph);
    int32_t max = (I.view == V_PAGE ? web_height() : 0) - (int32_t)ph;
    if (I.scroll > max) I.scroll = max;
    if (I.scroll < 0) I.scroll = 0;
}

// --- showing pages -----------------------------------------------------------------

static void show_html(const char *html, uint32_t n, const char *url)
{
    if (web_load(html, n, url) != 0) {
        say("Not enough memory to show this page", 0);
        return;
    }
    I.view = V_PAGE;
    I.scroll = 0;
    uint32_t px, py, pw, ph;
    page_rect(&px, &py, &pw, &ph);
    web_layout(pw ? pw : 800);
    // jump to #section if the address names one
    const char *u = web_url();
    for (int i = 0; u[i]; i++)
        if (u[i] == '#') {
            int32_t y = web_anchor_y(u + i + 1);
            if (y >= 0)
                I.scroll = y - 8;
            break;
        }
    clamp_scroll();
    const char *t = web_title();
    say(t[0] ? t : "Done", 0);
}

static void message_page(const char *title, const char *line1,
                         const char *line2, const char *url)
{
    static char html[1024];
    html[0] = 0;
    cat(html, "<html><head><title>", sizeof html);
    cat(html, title, sizeof html);
    cat(html, "</title></head><body><h1>", sizeof html);
    cat(html, title, sizeof html);
    cat(html, "</h1><p>", sizeof html);
    cat(html, line1, sizeof html);
    cat(html, "</p><p>", sizeof html);
    cat(html, line2 ? line2 : "", sizeof html);
    cat(html, "</p></body></html>", sizeof html);
    show_html(html, (uint32_t)slen(html), url);
}

// a file arrived instead of a page: keep it in Downloads
static void save_download(const char *name, const uint8_t *data, uint32_t n)
{
    char path[PATH_MAX];
    ramfs_mkdir(FS_DOWNLOADS);
    if (!fs_unique(FS_DOWNLOADS, name[0] ? name : "download", path) ||
        ramfs_write(path, (const char *)data, n) != 0) {
        message_page("Download failed", "The disk is full.", 0, I.url);
        return;
    }
    if (!pcsafe_guard(path)) {
        message_page("Download blocked",
                     "PCsafe removed it: it is not an official VXOS program.",
                     0, I.url);
        desktop_repaint();
        return;
    }
    store_flush();
    static char line[256];
    line[0] = 0;
    cat(line, "<b>", sizeof line);
    cat(line, path_basename(path), sizeof line);
    cat(line, "</b> is in your Downloads folder.", sizeof line);
    static char link[256];
    link[0] = 0;
    cat(link, "<a href=\"file:", sizeof link);
    cat(link, path, sizeof link);
    cat(link, "\">Open it</a> -- or find it in File Explorer.", sizeof link);
    message_page("Downloaded", line, link, I.url);
    desktop_repaint();
}

// a feature update from the server: install it like 1.x did
static void install_update(const char *spath, const uint8_t *data, uint32_t n)
{
    char path[PATH_MAX];
    fs_join("/", path_basename(spath), path);
    if (ramfs_write(path, (const char *)data, n) != 0) {
        message_page("Install failed", "The disk is full.", 0, I.url);
        return;
    }
    if (!pcsafe_guard(path)) {
        message_page("Install blocked",
                     "PCsafe removed it: it is not an official VXOS program.",
                     0, I.url);
        return;
    }
    store_flush();
    message_page("Installed!", "It's on the desktop now -- double-click it.",
                 "<a href=\"server:/updates\">More updates</a>", I.url);
    desktop_repaint();
}

static int looks_text(const uint8_t *b, int n)
{
    int lim = n < 512 ? n : 512;
    for (int i = 0; i < lim; i++)
        if (b[i] < 9 || (b[i] > 13 && b[i] < 32))
            return 0;
    return 1;
}

static void got_body(int n, const char *url, const char *spath)
{
    if (n <= 0) {
        message_page("Can't reach the VXOS server",
                     "Pages from the web come through the VXOS server, and it "
                     "didn't answer.",
                     "Is it running? On the PC: python tools/spgk-server.py",
                     url);
        return;
    }
    if (n > 8 && starts((const char *)page_buf, "VXOSDL1\n")) {
        int i = 8, k = 0;
        char name[64];
        while (i < n && page_buf[i] != '\n' && k < 63)
            name[k++] = (char)page_buf[i++];
        name[k] = 0;
        save_download(name, page_buf + i + 1, (uint32_t)(n - i - 1));
        return;
    }
    if (spath && starts(spath, "/updates/")) {
        install_update(spath, page_buf, (uint32_t)n);
        return;
    }
    if (!looks_text(page_buf, n)) {
        save_download(spath ? path_basename(spath) : "download", page_buf,
                      (uint32_t)n);
        return;
    }
    show_html((const char *)page_buf, (uint32_t)n, url);
}

static int server_get(const char *path)
{
    if (http_ensure_net() != 0)
        return -1;
    return http_get(path, page_buf, PAGE_MAX - 1);
}

// --- the Updates page -----------------------------------------------------------------

static void updates_page(void)
{
    static char html[4096];
    html[0] = 0;
    cat(html, "<html><head><title>Updates</title></head><body>"
              "<h1>VXOS Updates</h1><p>You're running <b>" OS_NAME " " OS_VERSION
              "</b> on the " KERNEL_NAME " kernel (slot ", sizeof html);
    char slot[2] = { (char)('A' + kupdate_boot_slot()), 0 };
    cat(html, slot, sizeof html);
    cat(html, ").</p>", sizeof html);
    if (I.upd_msg[0]) {
        cat(html, "<blockquote><b>", sizeof html);
        cat(html, I.upd_msg, sizeof html);
        cat(html, "</b></blockquote>", sizeof html);
    }
    cat(html, "<ul><li><a href=\"vxos:update-check\">Check for a new kernel</a></li>"
              "<li><a href=\"vxos:update-list\">See every kernel version</a></li>"
              "<li><a href=\"vxos:update-install\">Download and install the "
              "newest kernel</a></li>"
              "<li><a href=\"vxos:update-reboot\">Restart to finish an update</a></li>"
              "<li><a href=\"server:/updates\">Feature updates (new apps)</a></li>"
              "</ul>", sizeof html);
    if (starts(I.url, "vxos:update-list")) {
        static char vers[512];
        int n = server_get("/kernel/versions");
        if (n > 0) {
            if (n > (int)sizeof vers - 1) n = (int)sizeof vers - 1;
            for (int i = 0; i < n; i++) vers[i] = (char)page_buf[i];
            vers[n] = 0;
            cat(html, "<h2>Kernel versions</h2><ul>", sizeof html);
            for (int i = 0; vers[i];) {
                int e = i;
                while (vers[e] && vers[e] != '\n') e++;
                char line[64];
                int k = 0;
                for (int j = i; j < e && k < 63; j++) line[k++] = vers[j];
                line[k] = 0;
                char ver[24];
                int v = 0;
                while (line[v] && line[v] != ' ' && v < 23) { ver[v] = line[v]; v++; }
                ver[v] = 0;
                if (v) {
                    cat(html, "<li><a href=\"vxos:update-install?v=", sizeof html);
                    cat(html, ver, sizeof html);
                    cat(html, "\">", sizeof html);
                    cat(html, line, sizeof html);
                    cat(html, "</a>", sizeof html);
                    if (eq(ver, OS_VERSION))
                        cat(html, " -- running now", sizeof html);
                    cat(html, "</li>", sizeof html);
                }
                i = vers[e] ? e + 1 : e;
            }
            cat(html, "</ul><p><small>Click a version to install it (older ones "
                      "too: that's how you roll back).</small></p>", sizeof html);
        } else
            cat(html, "<p>The update server didn't answer.</p>", sizeof html);
    }
    cat(html, "</body></html>", sizeof html);
    show_html(html, (uint32_t)slen(html), I.url);
}

static void update_action(const char *what)
{
    if (eq(what, "update-check")) {
        char ver[24];
        uint32_t size = 0, entry = 0, bss = 0;
        int r = kupdate_check(0, ver, sizeof ver, &size, &entry, &bss);
        I.upd_msg[0] = 0;
        if (r == 1)
            cat(I.upd_msg, "You're up to date.", sizeof I.upd_msg);
        else if (r == 0) {
            cat(I.upd_msg, "A new kernel is out: ", sizeof I.upd_msg);
            cat(I.upd_msg, ver, sizeof I.upd_msg);
            cat(I.upd_msg, ". Install it below.", sizeof I.upd_msg);
        } else
            cat(I.upd_msg, "Couldn't reach the update server.", sizeof I.upd_msg);
    } else if (starts(what, "update-install")) {
        const char *v = 0;
        for (int i = 0; what[i]; i++)
            if (what[i] == '=') v = what + i + 1;
        int r = kupdate_install(v);
        I.upd_msg[0] = 0;
        cat(I.upd_msg, r == 0 ? "Installed. Restart to start using it."
                              : "The install didn't work (nothing was changed).",
            sizeof I.upd_msg);
    } else if (eq(what, "update-reboot")) {
        outb(0x64, 0xFE);
        for (;;)
            __asm__ volatile ("hlt");
    }
}

// --- navigation -----------------------------------------------------------------------

static void push_hist(char h[HIST_MAX][WEB_URL_MAX], int *n, const char *u)
{
    if (!u[0])
        return;
    if (*n == HIST_MAX) {
        for (int i = 1; i < HIST_MAX; i++)
            cpy(h[i - 1], h[i], WEB_URL_MAX);
        (*n)--;
    }
    cpy(h[(*n)++], u, WEB_URL_MAX);
}

static int has_space(const char *s)
{
    for (int i = 0; s[i]; i++)
        if (s[i] == ' ')
            return 1;
    return 0;
}

static int looks_like_address(const char *s)
{
    if (has_space(s))
        return 0;
    for (int i = 0; s[i] && s[i] != '/'; i++)
        if (s[i] == '.' || s[i] == ':')
            return 1;
    return 0;
}

static void load(const char *addr);

static void open_web(const char *url)
{
    static char path[WEB_URL_MAX * 3 + 16];
    char enc[WEB_URL_MAX * 3];
    web_urlencode(url, enc, sizeof enc);
    path[0] = 0;
    cat(path, "/fetch?url=", sizeof path);
    cat(path, enc, sizeof path);
    int n = server_get(path);
    if (n <= 0 && starts(url, "http://")) {     // no server: plain HTTP ourselves
        n = http_get_url(url + 7, page_buf, PAGE_MAX - 1);
    }
    got_body(n, url, 0);
    if (n > 0 && I.view == V_PAGE) {
        cpy(I.url, web_url(), WEB_URL_MAX);     // where redirects ended up
        marks_history_add(I.url);
    }
}

static void search(const char *q)
{
    char enc[WEB_URL_MAX];
    web_urlencode(q, enc, sizeof enc);
    char path[WEB_URL_MAX + 16] = "/search?q=";
    cat(path, enc, sizeof path);
    I.url[0] = 0;
    cat(I.url, "vxos:search?q=", WEB_URL_MAX);
    cat(I.url, enc, WEB_URL_MAX);
    int n = server_get(path);
    got_body(n, "server:/search", "/search");
}

// load an address (no history bookkeeping: callers do that)
static void load(const char *addr)
{
    while (*addr == ' ')
        addr++;
    char a[WEB_URL_MAX];
    cpy(a, addr, WEB_URL_MAX);
    int n = slen(a);
    while (n && a[n - 1] == ' ')
        a[--n] = 0;

    I.omni = 0;
    if (!n || eq(a, "home") || eq(a, "vxos:home")) {
        cpy(I.url, "vxos:home", WEB_URL_MAX);
        I.view = V_HOME;
        I.scroll = 0;
        say("Home", 0);
        return;
    }
    say("Loading ", a);
    I.loading = 1;
    flush_now();

    if (eq(a, "news") || eq(a, "vxos:news")) {
        cpy(I.url, "vxos:news", WEB_URL_MAX);
        got_body(server_get("/news"), "server:/news", "/news");
    } else if (eq(a, "comments") || eq(a, "vxos:comments")) {
        cpy(I.url, "vxos:comments", WEB_URL_MAX);
        got_body(server_get("/comments"), "server:/comments", "/comments");
    } else if (eq(a, "ideas") || eq(a, "vxos:ideas")) {
        cpy(I.url, "vxos:ideas", WEB_URL_MAX);
        got_body(server_get("/roadmap"), "server:/roadmap", "/roadmap");
    } else if (eq(a, "updates") || starts(a, "vxos:update")) {
        cpy(I.url, starts(a, "vxos:update-list") ? a : "vxos:updates", WEB_URL_MAX);
        updates_page();
    } else if (starts(a, "vxos:search?q=")) {
        cpy(I.url, a, WEB_URL_MAX);
        char path[WEB_URL_MAX + 8] = "/search";
        cat(path, a + 11, sizeof path);
        got_body(server_get(path), "server:/search", "/search");
    } else if (starts(a, "server:")) {
        cpy(I.url, a, WEB_URL_MAX);
        got_body(server_get(a + 7), a, a + 7);
    } else if (starts(a, "file:") || a[0] == '/') {
        const char *p = a[0] == '/' ? a : a + 5;
        uint32_t sz = 0;
        const char *d = files_read(p, &sz);
        cpy(I.url, a[0] == '/' ? "file:" : "", WEB_URL_MAX);
        cat(I.url, a, WEB_URL_MAX);
        if (d && sz < PAGE_MAX) {
            for (uint32_t i = 0; i < sz; i++) page_buf[i] = (uint8_t)d[i];
            got_body((int)sz, I.url, p);
        } else if (a[0] == '/') {                 // not a file: a server page
            cpy(I.url, "server:", WEB_URL_MAX);
            cat(I.url, a, WEB_URL_MAX);
            got_body(server_get(a), I.url, a);
        } else
            message_page("No such file", p, 0, I.url);
    } else if (starts(a, "http://") || starts(a, "https://")) {
        cpy(I.url, a, WEB_URL_MAX);
        open_web(a);
    } else if (looks_like_address(a)) {
        char u[WEB_URL_MAX] = "http://";
        cat(u, a, WEB_URL_MAX);
        cpy(I.url, u, WEB_URL_MAX);
        open_web(u);
    } else {
        search(a);
    }
    I.loading = 0;
    clamp_scroll();
}

static void go(const char *addr)
{
    if (I.url[0])
        push_hist(I.back, &I.nback, I.url);
    I.nfwd = 0;
    load(addr);
    redraw();
}

static void go_back(void)
{
    if (!I.nback)
        return;
    push_hist(I.fwd, &I.nfwd, I.url);
    char u[WEB_URL_MAX];
    cpy(u, I.back[--I.nback], WEB_URL_MAX);
    load(u);
    redraw();
}

static void go_fwd(void)
{
    if (!I.nfwd)
        return;
    push_hist(I.back, &I.nback, I.url);
    char u[WEB_URL_MAX];
    cpy(u, I.fwd[--I.nfwd], WEB_URL_MAX);
    load(u);
    redraw();
}

static void reload(void)
{
    char u[WEB_URL_MAX];
    cpy(u, I.url, WEB_URL_MAX);
    load(u);
    redraw();
}

// a link was clicked
static void follow(const char *href)
{
    if (starts(href, "vxos:update-") && !starts(href, "vxos:update-list")) {
        say("Working...", 0);
        flush_now();
        update_action(href + 5);
        cpy(I.url, "vxos:updates", WEB_URL_MAX);
        updates_page();
        redraw();
        return;
    }
    if (starts(href, "mailto:") || starts(href, "javascript:") ||
        starts(href, "tel:")) {
        say("VXOS can't open that kind of link yet", 0);
        redraw();
        return;
    }
    if (starts(href, "file:") && !starts(href, "file:/Downloads/") &&
        open_file_window(href + 5) == 0)
        return;
    if (starts(href, "file:/Downloads/")) {
        if (open_file_window(href + 5) == 0)
            return;
    }
    // the same page, another section: just scroll there
    const char *cur = web_url();
    int same = 1, i = 0;
    for (; href[i] && href[i] != '#'; i++)
        if (href[i] != cur[i]) { same = 0; break; }
    if (same && href[i] == '#' && (cur[i] == '#' || !cur[i]) && I.view == V_PAGE) {
        int32_t y = web_anchor_y(href + i + 1);
        if (y >= 0) {
            I.scroll = y - 8;
            clamp_scroll();
            redraw();
            return;
        }
    }
    go(href);
}

static void submit(int idx, int is_button)
{
    static char url[WEB_URL_MAX], body[1024];
    int post = 0;
    if (!web_submit(idx, is_button, url, sizeof url, body, sizeof body, &post))
        return;
    web_focus_input(-1);
    if (!post) {
        if (starts(url, "server:/search?"))  // our own search box
            {
            char a[WEB_URL_MAX] = "vxos:search?";
            cat(a, url + 15, sizeof a);
            go(a);
            return;
        }
        go(url);
        return;
    }
    push_hist(I.back, &I.nback, I.url);
    I.nfwd = 0;
    say("Sending...", 0);
    flush_now();
    if (starts(url, "server:/")) {           // Comments / Ideas on our server
        if (http_ensure_net() == 0) {
            int n = http_post_form(url + 7, body, page_buf, PAGE_MAX - 1);
            got_body(n, url, url + 7);
        }
    } else {                                 // a real website's form
        static char path[WEB_URL_MAX * 3 + 3200];
        char enc[WEB_URL_MAX * 3];
        static char benc[3100];
        web_urlencode(url, enc, sizeof enc);
        web_urlencode(body, benc, sizeof benc);
        path[0] = 0;
        cat(path, "/fetch?url=", sizeof path);
        cat(path, enc, sizeof path);
        cat(path, "&post=", sizeof path);
        cat(path, benc, sizeof path);
        cpy(I.url, url, WEB_URL_MAX);
        got_body(server_get(path), url, 0);
    }
    redraw();
}

// --- painting ----------------------------------------------------------------------------

static void circle_btn(uint32_t cx, uint32_t cy, int on)
{
    gfx_fill_circle(cx, cy, 15, on ? 0xFFFFFF : COL_CHROME);
}

static void glyph_chevron(uint32_t cx, uint32_t cy, int right, uint32_t col)
{
    for (int i = 0; i < 6; i++) {
        uint32_t x = right ? cx + 3 - (uint32_t)i : cx - 3 + (uint32_t)i;
        gfx_fill_rect(x, cy - (uint32_t)i, 2, 1, col);
        gfx_fill_rect(x, cy + (uint32_t)i, 2, 1, col);
    }
}

static void glyph_reload(uint32_t cx, uint32_t cy, uint32_t col)
{
    gfx_fill_circle(cx, cy, 7, col);
    gfx_fill_circle(cx, cy, 5, 0xFFFFFF);
    gfx_fill_rect(cx + 1, cy - 8, 7, 7, 0xFFFFFF);      // the gap
    gfx_fill_rect(cx + 2, cy - 7, 5, 2, col);           // the arrow head
    gfx_fill_rect(cx + 5, cy - 7, 2, 5, col);
}

static void glyph_home(uint32_t cx, uint32_t cy, uint32_t col)
{
    for (int i = 0; i < 7; i++)
        gfx_fill_rect(cx - (uint32_t)i, cy - 6 + (uint32_t)i, 2 * (uint32_t)i + 1, 1, col);
    gfx_fill_rect(cx - 5, cy + 1, 11, 6, col);
    gfx_fill_rect(cx - 1, cy + 3, 3, 4, 0xFFFFFF);
}

static void glyph_star(uint32_t cx, uint32_t cy, uint32_t col, int filled)
{
    // a five-point star from stacked spans
    static const uint8_t span[13] = { 1, 1, 3, 3, 13, 11, 9, 7, 7, 9, 9, 5, 3 };
    for (int r = 0; r < 13; r++) {
        uint32_t w = span[r];
        uint32_t y = cy - 6 + (uint32_t)r;
        if (r >= 10) {                   // the two legs
            gfx_fill_rect(cx - 5, y, 3, 1, col);
            gfx_fill_rect(cx + 3, y, 3, 1, col);
            continue;
        }
        if (filled || r == 4 || w <= 3)
            gfx_fill_rect(cx - w / 2, y, w, 1, col);
        else {
            gfx_fill_rect(cx - w / 2, y, 1, 1, col);
            gfx_fill_rect(cx + w / 2, y, 1, 1, col);
        }
    }
}

static int bookmarked(void)
{
    static char bm[24][96];
    int n = marks_bookmarks(bm, 24);
    for (int i = 0; i < n; i++)
        if (eq(bm[i], I.url))
            return 1;
    return 0;
}

static void omni_rect(uint32_t *x0, uint32_t *x1)
{
    *x0 = I.bx + 160;
    *x1 = I.bx + I.bw - 16;
    if (*x1 < *x0 + 120)
        *x1 = *x0 + 120;
}

// what the address bar shows when you're not typing in it
static const char *shown_address(int *secure)
{
    *secure = starts(I.url, "https://");
    if (starts(I.url, "https://")) return I.url + 8;
    if (starts(I.url, "http://")) return I.url + 7;
    if (eq(I.url, "vxos:home")) return "";
    return I.url;
}

static void toolbar(void)
{
    uint32_t x = I.bx, y = I.by, w = I.bw;
    gfx_fill_rect(x, y, w, TOP_H, COL_CHROME);
    uint32_t cy = y + TOP_H / 2;
    circle_btn(x + 26, cy, I.nback > 0);
    glyph_chevron(x + 26, cy, 0, I.nback ? COL_TEXT : COL_FAINT);
    circle_btn(x + 60, cy, I.nfwd > 0);
    glyph_chevron(x + 60, cy, 1, I.nfwd ? COL_TEXT : COL_FAINT);
    circle_btn(x + 94, cy, 1);
    glyph_reload(x + 94, cy, COL_TEXT);
    circle_btn(x + 128, cy, 1);
    glyph_home(x + 128, cy, COL_TEXT);

    uint32_t ox0, ox1;
    omni_rect(&ox0, &ox1);
    uint32_t oh = TOP_H - 16;
    gfx_fill_rect_r(ox0, y + 8, ox1 - ox0, oh, oh / 2, 0xFFFFFF);
    gfx_rect_r(ox0, y + 8, ox1 - ox0, oh, oh / 2, I.omni ? COL_BLUE : COL_PILL_ED);
    if (I.omni)
        gfx_rect_r(ox0 - 1, y + 7, ox1 - ox0 + 2, oh + 2, oh / 2 + 1, COL_BLUE);
    uint32_t tx = ox0 + 40, ty = cy - FONT_H / 2;
    int maxc = (int)(ox1 - ox0 - 90) / FONT_W;
    if (maxc < 4) maxc = 4;
    char buf[WEB_URL_MAX];
    if (I.omni) {
        gfx_fill_circle(ox0 + 22, cy - 2, 5, COL_SOFT);     // magnifier
        gfx_fill_circle(ox0 + 22, cy - 2, 3, 0xFFFFFF);
        gfx_fill_rect(ox0 + 25, cy + 2, 3, 3, COL_SOFT);
        int start = I.tn > maxc ? I.tn - maxc : 0, k = 0;
        for (int i = start; i < I.tn; i++) buf[k++] = I.typed[i];
        buf[k] = 0;
        if (I.omni_all && k) {
            gfx_fill_rect(tx - 1, ty - 1, (uint32_t)k * FONT_W + 2, FONT_H + 2, 0xCFE0FB);
            gfx_text_fg(tx, ty, buf, COL_TEXT);
        } else {
            gfx_text_fg(tx, ty, buf, COL_TEXT);
            gfx_fill_rect(tx + (uint32_t)k * FONT_W + 1, ty, 1, FONT_H, COL_TEXT);
        }
        if (!k)
            gfx_text_fg(tx + 4, ty, "Search the web or type an address", COL_FAINT);
    } else {
        int secure;
        const char *s = shown_address(&secure);
        if (secure) {                    // a little padlock
            gfx_fill_circle(ox0 + 22, cy - 3, 4, COL_LOCK);
            gfx_fill_circle(ox0 + 22, cy - 3, 2, 0xFFFFFF);
            gfx_fill_rect(ox0 + 17, cy - 2, 11, 8, COL_LOCK);
        } else {
            gfx_fill_circle(ox0 + 22, cy - 2, 5, COL_SOFT);
            gfx_fill_circle(ox0 + 22, cy - 2, 3, 0xFFFFFF);
            gfx_fill_rect(ox0 + 25, cy + 2, 3, 3, COL_SOFT);
        }
        int n = slen(s), k = 0;
        for (; k < n && k < maxc; k++) buf[k] = s[k];
        if (n > maxc && k > 2) { buf[k - 1] = '.'; buf[k - 2] = '.'; }
        buf[k] = 0;
        if (k)
            gfx_text_fg(tx, ty, buf, COL_TEXT);
        else
            gfx_text_fg(tx, ty, "Search the web or type an address", COL_FAINT);
        if (I.view == V_PAGE)
            glyph_star(ox1 - 24, cy, bookmarked() ? COL_STAR : COL_SOFT,
                       bookmarked());
    }
    if (I.loading)                       // a blue line: something's coming
        gfx_fill_rect(x, y + TOP_H - 3, w / 3, 3, COL_BLUE);
}

static void quick_bar(void)
{
    uint32_t y = I.by + TOP_H;
    gfx_fill_rect(I.bx, y, I.bw, QUICK_H, COL_CHROME);
    gfx_fill_rect(I.bx, y + QUICK_H - 1, I.bw, 1, COL_LINE);
    static const char *const fixed[4][2] = {
        { "News", "vxos:news" }, { "Updates", "vxos:updates" },
        { "Comments", "vxos:comments" }, { "Ideas", "vxos:ideas" },
    };
    static char bm[8][96];
    int nbm = marks_bookmarks(bm, 8);
    I.npills = 0;
    uint32_t x = I.bx + 12;
    for (int i = 0; i < 4 + nbm && I.npills < MAX_PILLS; i++) {
        char label[24];
        const char *u;
        if (i < 4) {
            cpy(label, fixed[i][0], sizeof label);
            u = fixed[i][1];
        } else {
            u = bm[i - 4];
            const char *h = u;
            if (starts(h, "https://")) h += 8;
            else if (starts(h, "http://")) h += 7;
            if (starts(h, "www.")) h += 4;
            int k = 0;
            while (h[k] && h[k] != '/' && k < 18) { label[k] = h[k]; k++; }
            label[k] = 0;
        }
        uint32_t w = (uint32_t)slen(label) * FONT_W + 26;
        if (x + w > I.bx + I.bw - 12)
            break;
        int here = eq(u, I.url);
        gfx_fill_rect_r(x, y + 6, w, QUICK_H - 13, 12,
                        here ? 0xDCE7FB : COL_PILL);
        gfx_rect_r(x, y + 6, w, QUICK_H - 13, 12, here ? 0xB5CBF3 : COL_PILL_ED);
        if (i == 4 - 1 + 1)              // bookmarks start: a star
            ;
        gfx_text_fg(x + 13, y + (QUICK_H - FONT_H) / 2, label,
                    here ? COL_BLUE : COL_TEXT);
        I.pill_x0[I.npills] = x;
        I.pill_x1[I.npills] = x + w;
        cpy(I.pill_url[I.npills], u, 96);
        I.npills++;
        x += w + 8;
        if (i == 3 && nbm)
            x += 10;                     // a gap before your bookmarks
    }
}

static void home_view(uint32_t px, uint32_t py, uint32_t pw, uint32_t ph)
{
    gfx_fill_rect(px, py, pw + SCROLL_W, ph, 0xFFFFFF);
    uint32_t top = py + (ph > 420 ? ph / 7 : 20);
    // the logo + "Internet" in big friendly letters
    const char *title = "Internet";
    uint32_t tw = (uint32_t)slen(title) * FONT_W * 4;
    uint32_t lx = px + (pw > tw + 76 ? (pw - tw - 76) / 2 : 0);
    logo_draw(lx, top + 2, 60);
    gfx_text_scaled(lx + 76, top, title, COL_TEXT, 4, 0);
    // the big search pill: it's the address bar too
    uint32_t sw = pw > 640 ? 560 : pw - 40;
    uint32_t sx = px + (pw - sw) / 2, sy = top + 96;
    gfx_shadow_r(sx, sy, sw, 48, 24);
    gfx_fill_rect_r(sx, sy, sw, 48, 24, 0xFFFFFF);
    gfx_rect_r(sx, sy, sw, 48, 24, I.omni ? COL_BLUE : COL_PILL_ED);
    gfx_fill_circle(sx + 26, sy + 22, 6, COL_SOFT);
    gfx_fill_circle(sx + 26, sy + 22, 4, 0xFFFFFF);
    gfx_fill_rect(sx + 30, sy + 27, 3, 3, COL_SOFT);
    if (I.omni && I.tn) {
        char buf[64];
        int maxc = (int)(sw - 70) / FONT_W, start = I.tn > maxc ? I.tn - maxc : 0, k = 0;
        for (int i = start; i < I.tn && k < 63; i++) buf[k++] = I.typed[i];
        buf[k] = 0;
        gfx_text_fg(sx + 48, sy + 16, buf, COL_TEXT);
        gfx_fill_rect(sx + 49 + (uint32_t)k * FONT_W, sy + 16, 1, FONT_H, COL_TEXT);
    } else
        gfx_text_fg(sx + 48, sy + 16, "Search the web or type an address",
                    COL_FAINT);

    // bookmark tiles
    static char bm[6][96];
    int n = marks_bookmarks(bm, 6);
    while (n > 1 && (uint32_t)n * 130 > pw - 20)
        n--;
    I.ntiles = n;
    uint32_t rowx = px + (pw - (uint32_t)n * 130 + 18) / 2, ty = sy + 90;
    static const uint32_t dots[6] = { 0x1E5AA8, 0xE53935, 0x2E7D32, 0xB8860B,
                                      0x8E24AA, 0x00838F };
    for (int i = 0; i < n; i++) {
        uint32_t tx = rowx + (uint32_t)i * 130;
        I.tile_x[i] = tx;
        I.tile_y[i] = ty;
        cpy(I.tile_url[i], bm[i], 96);
        gfx_fill_rect_r(tx, ty, 112, 96, 14, 0xF6F7F9);
        gfx_fill_circle(tx + 56, ty + 36, 18, dots[i % 6]);
        const char *h = bm[i];
        if (starts(h, "https://")) h += 8;
        else if (starts(h, "http://")) h += 7;
        if (starts(h, "www.")) h += 4;
        char nm[14], ch[2] = { h[0] >= 'a' && h[0] <= 'z' ? (char)(h[0] - 32) : h[0], 0 };
        gfx_text_scaled(tx + 52, ty + 28, ch, 0xFFFFFF, 1, 0);
        int k = 0;
        while (h[k] && h[k] != '/' && k < 13) { nm[k] = h[k]; k++; }
        nm[k] = 0;
        gfx_text_fg(tx + (112 - (uint32_t)k * FONT_W) / 2, ty + 66, nm, COL_SOFT);
    }
    if (!n)
        gfx_text_fg(px + (pw > 360 ? (pw - 360) / 2 : 0), ty + 30,
                    "Tip: the star in the address bar bookmarks a page.",
                    COL_FAINT);
}

static void status_bar(void)
{
    uint32_t y = I.by + I.bh - STATUS_H;
    gfx_fill_rect(I.bx, y, I.bw, STATUS_H, COL_CHROME);
    gfx_fill_rect(I.bx, y, I.bw, 1, COL_LINE);
    char t[140];
    int maxc = (int)(I.bw - 24) / FONT_W;
    int n = slen(I.status), k = 0;
    for (; k < n && k < maxc && k < 139; k++) t[k] = I.status[k];
    t[k] = 0;
    gfx_text_fg(I.bx + 12, y + (STATUS_H - FONT_H) / 2 + 1, t, COL_SOFT);
}

static void scrollbar(uint32_t px, uint32_t py, uint32_t pw, uint32_t ph)
{
    gfx_fill_rect(px + pw, py, SCROLL_W, ph, 0xFAFAFB);
    int32_t total = web_height();
    if (I.view != V_PAGE || total <= (int32_t)ph || !ph)
        return;
    uint32_t th = (uint32_t)((uint64_t)ph * ph / (uint32_t)total);
    if (th < 30) th = 30;
    uint32_t ty = py + (uint32_t)((uint64_t)(ph - th) * (uint32_t)I.scroll /
                                  (uint32_t)(total - (int32_t)ph));
    gfx_fill_rect_r(px + pw + 2, ty + 2, SCROLL_W - 4, th - 4, 4, COL_SCROLL);
}

void internet_repaint(struct console *con, uint32_t x, uint32_t y, uint32_t w,
                      uint32_t h)
{
    if (con != I.con)
        return;
    I.bx = x; I.by = y; I.bw = w; I.bh = h;
    gfx_clip_push((int32_t)x, (int32_t)y, (int32_t)w, (int32_t)h);
    uint32_t px, py, pw, ph;
    page_rect(&px, &py, &pw, &ph);
    if (I.view == V_PAGE && web_loaded()) {
        web_layout(pw);                   // only does work after a resize
        clamp_scroll();
        web_paint(px, py, pw, ph, I.scroll);
        scrollbar(px, py, pw, ph);
    } else
        home_view(px, py, pw, ph);
    toolbar();
    quick_bar();
    status_bar();
    gfx_clip_pop();
}

// --- input --------------------------------------------------------------------------------

static void omni_focus(int select_all)
{
    I.omni = 1;
    web_focus_input(-1);
    int secure;
    const char *s = shown_address(&secure);
    cpy(I.typed, I.view == V_HOME ? "" : (starts(I.url, "http") ? I.url : s),
        WEB_URL_MAX);
    I.tn = slen(I.typed);
    I.omni_all = select_all && I.tn;
}

static void omni_key(char c)
{
    if (c == '\n') {
        char a[WEB_URL_MAX];
        cpy(a, I.typed, WEB_URL_MAX);
        I.omni = 0;
        go(a);
        return;
    }
    if (c == 27) {
        I.omni = 0;
        redraw();
        return;
    }
    if (c == '\b') {
        if (I.omni_all) I.tn = 0;
        else if (I.tn) I.tn--;
    } else if (c >= 32 && c < 127) {
        if (I.omni_all) I.tn = 0;
        if (I.tn < WEB_URL_MAX - 1)
            I.typed[I.tn++] = c;
    } else
        return;
    I.omni_all = 0;
    I.typed[I.tn] = 0;
    redraw();
}

static void scroll_by(int32_t d)
{
    I.scroll += d;
    clamp_scroll();
    redraw();
}

static void bookmark_toggle(void)
{
    if (I.view != V_PAGE || !I.url[0])
        return;
    marks_bookmark(I.url);
    say("Bookmarked -- it's on the bar and the home page", 0);
    redraw();
}

void internet_input(struct console *con, char c)
{
    if (con != I.con)
        return;
    if (c == KEY_CTRL('l') || c == KEY_CTRL('k')) {
        omni_focus(1);
        redraw();
        return;
    }
    if (c == KEY_CTRL('d')) { bookmark_toggle(); return; }
    if (c == KEY_F5 || c == KEY_CTRL('r')) { reload(); return; }
    if (I.omni) {
        omni_key(c);
        return;
    }
    int f = web_focused_input();
    if (f >= 0 && I.view == V_PAGE) {
        if (c == '\n') { submit(f, 0); return; }
        if (c == 27) { web_focus_input(-1); redraw(); return; }
        if (c == '\t') {
            int nx = web_next_input(f);
            web_focus_input(nx);
            redraw();
            return;
        }
        if (web_input_key(c))
            redraw();
        return;
    }
    uint32_t px, py, pw, ph;
    page_rect(&px, &py, &pw, &ph);
    if (c == KEY_DOWN)       scroll_by(LINE_STEP);
    else if (c == KEY_UP)    scroll_by(-LINE_STEP);
    else if (c == KEY_PGDN || c == ' ') scroll_by((int32_t)ph - 60);
    else if (c == KEY_PGUP)  scroll_by(-((int32_t)ph - 60));
    else if (c == KEY_HOME)  scroll_by(-web_height());
    else if (c == KEY_END)   scroll_by(web_height());
    else if (c == '\b')      go_back();
    else if (c == '\t' && I.view == V_PAGE) {
        int nx = web_next_input(-1);
        if (nx >= 0) {
            web_focus_input(nx);
            int32_t y = web_input_y(nx);
            if (y < I.scroll || y > I.scroll + (int32_t)ph - 40)
                I.scroll = y - 60;
            clamp_scroll();
            redraw();
        }
    } else if (c > 32 && c < 127) {      // just start typing: the address bar
        omni_focus(0);
        I.tn = 0;
        omni_key(c);
    }
}

static int in_circle(int mx, int my, uint32_t cx, uint32_t cy, int r)
{
    int dx = mx - (int)cx, dy = my - (int)cy;
    return dx * dx + dy * dy <= r * r;
}

static void press(int mx, int my)
{
    uint32_t cy = I.by + TOP_H / 2;
    if (my < (int)(I.by + TOP_H)) {
        if (in_circle(mx, my, I.bx + 26, cy, 16)) { go_back(); return; }
        if (in_circle(mx, my, I.bx + 60, cy, 16)) { go_fwd(); return; }
        if (in_circle(mx, my, I.bx + 94, cy, 16)) { reload(); return; }
        if (in_circle(mx, my, I.bx + 128, cy, 16)) { go("vxos:home"); return; }
        uint32_t ox0, ox1;
        omni_rect(&ox0, &ox1);
        if (mx >= (int)ox1 - 40 && mx < (int)ox1 && I.view == V_PAGE && !I.omni) {
            bookmark_toggle();
            return;
        }
        if (mx >= (int)ox0 && mx < (int)ox1) {
            omni_focus(1);
            redraw();
        }
        return;
    }
    int was_omni = I.omni;
    I.omni = 0;
    if (my < (int)(I.by + TOP_H + QUICK_H)) {
        for (int i = 0; i < I.npills; i++)
            if (mx >= (int)I.pill_x0[i] && mx < (int)I.pill_x1[i]) {
                char u[96];
                cpy(u, I.pill_url[i], 96);
                go(u);
                return;
            }
        if (was_omni) redraw();
        return;
    }
    uint32_t px, py, pw, ph;
    page_rect(&px, &py, &pw, &ph);
    if (my >= (int)(py + ph)) {
        if (was_omni) redraw();
        return;
    }
    if (I.view == V_HOME) {
        uint32_t top = py + (ph > 420 ? ph / 7 : 20);
        uint32_t sw = pw > 640 ? 560 : pw - 40;
        uint32_t sx = px + (pw - sw) / 2, sy = top + 96;
        if (mx >= (int)sx && mx < (int)(sx + sw) && my >= (int)sy &&
            my < (int)sy + 48) {
            omni_focus(0);
            redraw();
            return;
        }
        for (int i = 0; i < I.ntiles; i++)
            if (mx >= (int)I.tile_x[i] && mx < (int)I.tile_x[i] + 112 &&
                my >= (int)I.tile_y[i] && my < (int)I.tile_y[i] + 96) {
                char u[96];
                cpy(u, I.tile_url[i], 96);
                go(u);
                return;
            }
        if (was_omni) redraw();
        return;
    }
    if (mx >= (int)(px + pw)) {          // the scrollbar: grab and drag
        I.drag_scroll = 1;
        I.drag_y0 = my;
        int32_t total = web_height();
        if (total > (int32_t)ph) {
            uint32_t th = (uint32_t)((uint64_t)ph * ph / (uint32_t)total);
            if (th < 30) th = 30;
            int32_t ty = (int32_t)py + (int32_t)((uint64_t)(ph - th) *
                         (uint32_t)I.scroll / (uint32_t)(total - (int32_t)ph));
            if (my < ty || my > ty + (int32_t)th) {     // click the track: jump
                I.scroll = (int32_t)((int64_t)(my - (int)py) * total / (int32_t)ph)
                           - (int32_t)ph / 2;
                clamp_scroll();
            }
        }
        I.drag_s0 = I.scroll;
        redraw();
        return;
    }
    struct web_hit h = web_hit_test(mx - (int)px, my - (int)py + I.scroll);
    if (h.kind == WEB_LINK) {
        char u[WEB_URL_MAX];
        cpy(u, h.href, WEB_URL_MAX);
        follow(u);
        return;
    }
    if (h.kind == WEB_BUTTON) {
        submit(h.idx, 1);
        return;
    }
    if (h.kind == WEB_INPUT) {
        web_focus_input(h.idx);
        redraw();
        return;
    }
    if (web_focused_input() >= 0 || was_omni) {
        web_focus_input(-1);
        redraw();
    }
}

void internet_pointer(struct console *con, int mx, int my, int left)
{
    if (con != I.con)
        return;
    if (left && !I.left) {
        I.left = 1;
        press(mx, my);
    } else if (left && I.drag_scroll) {
        uint32_t px, py, pw, ph;
        page_rect(&px, &py, &pw, &ph);
        int32_t total = web_height();
        if (total > (int32_t)ph && ph) {
            I.scroll = I.drag_s0 + (int32_t)((int64_t)(my - I.drag_y0) * total /
                                             (int32_t)ph);
            clamp_scroll();
            redraw();
        }
    } else if (!left) {
        I.left = 0;
        I.drag_scroll = 0;
    }
}

void internet_wheel(struct console *con, int dz)
{
    if (con != I.con || I.view != V_PAGE)
        return;
    scroll_by(dz * LINE_STEP * 2);
}

int internet_wants_esc(struct console *con)
{
    return con == I.con && (I.omni || web_focused_input() >= 0);
}

void internet_open(struct console *con)
{
    if (I.open && I.con != con) {
        // one browser at a time: the newest window takes over
    }
    for (uint32_t i = 0; i < sizeof I; i++)
        ((uint8_t *)&I)[i] = 0;
    I.con = con;
    I.open = 1;
    I.view = V_HOME;
    cpy(I.url, "vxos:home", WEB_URL_MAX);
    say("Home", 0);
    const char *arg = app_get_arg();
    char a[WEB_URL_MAX];
    cpy(a, arg, WEB_URL_MAX);
    app_set_arg("");
    redraw();
    if (a[0] && !eq(a, "home"))
        go(a);
}

void internet_close(struct console *con)
{
    if (con != I.con)
        return;
    web_unload();
    I.open = 0;
    I.con = 0;
}
