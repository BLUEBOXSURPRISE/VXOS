#include "apps.h"
#include "shell.h"
#include "explorer.h"
#include "desktop.h"
#include "path.h"
#include "fsops.h"
#include "ramfs.h"
#include "files.h"
#include "ext.h"
#include "term.h"
#include "wm.h"
#include "js.h"
#include "internet.h"
#include "timer.h"
#include "paint.h"
#include "settings.h"
#include "store.h"
#include "kupdate.h"
#include "filesafe.h"
#include "pcsafe.h"
#include "skyhop.h"
#include "hop3d.h"
#include "boardmgr.h"
#include "proc.h"
#include "music.h"
#include "dlapp.h"
#include "updapp.h"
#include "appbar.h"
#include "codeapp.h"

// Apps are the things that can live inside a window. Each app gets
// keyboard chars through app_input with the window's console.

#define NOTE_MAX 16384
#define NOTE_STATES 3

struct note_state {
    struct console *con;
    char path[PATH_MAX];              // the file this Notepad edits
    char buf[NOTE_MAX];
    int n;
    uint8_t used;
};

static struct note_state notes[NOTE_STATES];

static uint64_t last_note_flush;        // DR1 auto-save throttle

static char app_arg[PATH_MAX];        // filename / folder for the next app

void app_set_arg(const char *arg)
{
    int i = 0;
    for (; i < PATH_MAX - 1 && arg[i]; i++)
        app_arg[i] = arg[i];
    app_arg[i] = 0;
}

const char *app_get_arg(void)
{
    return app_arg;
}

static void viewer_open(struct console *con)
{
    term_use(con);
    const struct ext_type *t = ext_lookup(app_arg);
    term_protect(con, APPBAR_ROWS);
    appbar_paint(con, app_arg, t->desc, 0x78909C);
    term_setcolor(t->vga_color);
    term_puts("type: ");
    term_puts(t->desc);
    term_puts("\n\n");
    uint32_t size = 0;
    const char *data = files_read(app_arg, &size);
    if (!data) {
        term_puts("(file not found)\n");
        return;
    }
    uint32_t cap = size > 4096 ? 4096 : size;
    for (uint32_t i = 0; i < cap; i++)
        term_putc(data[i]);
    if (size && data[size - 1] != '\n')
        term_putc('\n');
    if (size > cap) {
        term_puts("... (");
        char digits[12];
        int n = 0;
        uint32_t s = size - cap;
        while (s) { digits[n++] = (char)('0' + s % 10); s /= 10; }
        while (n) term_putc(digits[--n]);
        term_puts(" more bytes)\n");
    }
}

static void runner_open(struct console *con)
{
    term_use(con);
    term_protect(con, APPBAR_ROWS);
    appbar_paint(con, app_arg, "OpenJS", 0x78909C);
    term_putc('\n');
    uint32_t size = 0;
    const char *data = files_read(app_arg, &size);
    if (!data) {
        term_puts("(file not found)\n");
        return;
    }
    char err[80];
    if (js_run(data, size, err, sizeof err) != 0)
        term_puts(err);
    else
        term_puts("\n(done)\n");
}

static int ends_with(const char *s, const char *suf)
{
    int n = 0, m = 0;
    while (s[n]) n++;
    while (suf[m]) m++;
    if (m > n)
        return 0;
    for (int i = 0; i < m; i++)
        if (s[n - m + i] != suf[i])
            return 0;
    return 1;
}

#define OPEN_WIN_W 448
#define OPEN_WIN_H 340

int open_file_window(const char *path)
{
    if (files_is_dir(path)) {         // a folder: File Explorer, right there
        app_set_arg(path);
        return wm_open(APP_FILES, 0, 0, 0, 0);
    }
    if (!pcsafe_guard(path))
        return -1;                    // PCsafe killed it: not official
    app_set_arg(path);
    if (ends_with(path, ".js"))
        return wm_open(APP_RUNNER, 110, 80, OPEN_WIN_W, OPEN_WIN_H);
    if (ends_with(path, ".cpp") || ends_with(path, ".hpp") ||
        ends_with(path, ".h"))
        return wm_open(APP_CODE, 110, 80, OPEN_WIN_W, OPEN_WIN_H);
    if (ends_with(path, ".html"))
        return wm_open(APP_INTERNET, 110, 80, OPEN_WIN_W, 424);
    if (ends_with(path, ".png"))
        return wm_open(APP_PAINT, 60, 40, PAINT_WIN_W, PAINT_WIN_H);
    if (ends_with(path, ".txt") || ends_with(path, ".md") ||
        ends_with(path, ".log"))
        return wm_open(APP_NOTEPAD, 0, 0, 0, 0);   // 2.2: edit, not just view
    if (ext_is_text(path))
        return wm_open(APP_VIEWER, 110, 80, OPEN_WIN_W, OPEN_WIN_H);
    return -1;                        // unknown/binary type
}

static struct note_state *note_for(struct console *con)
{
    for (int i = 0; i < NOTE_STATES; i++)
        if (notes[i].used && notes[i].con == con)
            return &notes[i];
    for (int i = 0; i < NOTE_STATES; i++)
        if (!notes[i].used) {
            notes[i].used = 1;
            notes[i].con = con;
            notes[i].n = 0;
            notes[i].buf[0] = 0;
            notes[i].path[0] = 0;
            return &notes[i];
        }
    return &notes[0];
}

// Notepad (2.2): edits a real file. Opened on a file it loads it and
// saves back to it; opened bare it starts a new note in Documents
// (Note.txt, Note (2).txt...) that appears once you type something.
static void notepad_open(struct console *con)
{
    struct note_state *st = note_for(con);
    const char *arg = app_get_arg();
    st->n = 0;
    st->buf[0] = 0;
    if (arg[0] == '/') {
        int i = 0;
        for (; arg[i] && i < PATH_MAX - 1; i++)
            st->path[i] = arg[i];
        st->path[i] = 0;
        uint32_t size = 0;
        const char *data = files_read(st->path, &size);
        for (uint32_t k = 0; data && k < size && st->n < NOTE_MAX - 1; k++)
            if (data[k] != '\r')
                st->buf[st->n++] = data[k];
        st->buf[st->n] = 0;
    } else if (!fs_unique(FS_DOCUMENTS, "Note.txt", st->path)) {
        fs_join("/", "note.txt", st->path);
    }
    app_set_arg("");
    term_use(con);
    term_protect(con, APPBAR_ROWS);
    appbar_paint(con, path_basename(st->path), "saves as you type", 0xB8860B);
    for (int k = 0; k < st->n; k++)
        term_putc(st->buf[k]);
}

static void notepad_input(struct console *con, char c)
{
    struct note_state *st = note_for(con);
    term_use(con);
    if (c == '\n' || c == '\b') {
        if (c == '\b' && st->n == 0)
            return;
        if (c == '\b')
            st->n--;
        else if (st->n < NOTE_MAX - 1)
            st->buf[st->n++] = '\n';
        term_putc(c);
    } else if (c >= 32 && c < 127 && st->n < NOTE_MAX - 1) {
        st->buf[st->n++] = c;
        term_putc(c);
    } else {
        return;                       // unchanged: no save needed
    }
    st->buf[st->n] = 0;
    ramfs_write(st->path, st->buf, (uint32_t)st->n);
    // DR1 auto-save: wait for a typing pause so we're not hitting the
    // disk on every keypress (100 Hz ticks, 200 = 2s)
    uint64_t now = timer_ticks();
    if (now - last_note_flush >= 200) {
        last_note_flush = now;
        store_flush();
    }
}

static void notepad_close(struct console *con)
{
    for (int i = 0; i < NOTE_STATES; i++)
        if (notes[i].used && notes[i].con == con) {
            notes[i].used = 0;
            store_flush();            // the last few keys reach the disk
        }
}

void app_open(enum app_id app, struct console *con)
{
    if (app == APP_SHELL)
        shell_app_open(con);
    else if (app == APP_NOTEPAD)
        notepad_open(con);
    else if (app == APP_FILES)
        explorer_open(con);
    else if (app == APP_VIEWER)
        viewer_open(con);
    else if (app == APP_RUNNER)
        runner_open(con);
    else if (app == APP_INTERNET)
        internet_open(con);
    else if (app == APP_PAINT)
        paint_open(con);
    else if (app == APP_SETTINGS)
        settings_app_open(con);
    else if (app == APP_MUSIC)
        music_app_open(con);
    else if (app == APP_DOWNLOAD)
        download_app_open(con);
    else if (app == APP_UPDATE)
        update_app_open(con);
    else if (app == APP_CODE)
        code_open(con);
    else if (app == APP_FILESAFE)
        filesafe_open(con);
    else if (app == APP_PCSAFE)
        pcsafe_app_open(con);
    else if (app == APP_SKYHOP)
        skyhop_open(con);
    else if (app == APP_HOP3D)
        hop3d_open(con);
    else if (app == APP_BOARD)
        boardmgr_open(con);
}

void app_input(enum app_id app, struct console *con, char c)
{
    if (app == APP_SHELL)
        shell_app_input(con, c);
    else if (app == APP_NOTEPAD)
        notepad_input(con, c);
    else if (app == APP_FILES)
        explorer_input(con, c);
    else if (app == APP_INTERNET)
        internet_input(con, c);
    else if (app == APP_PAINT)
        paint_input(con, c);
    else if (app == APP_SETTINGS)
        settings_app_input(con, c);
    else if (app == APP_MUSIC)
        music_app_input(con, c);
    else if (app == APP_DOWNLOAD)
        download_app_input(con, c);
    else if (app == APP_UPDATE)
        update_app_input(con, c);
    else if (app == APP_CODE)
        code_input(con, c);
    else if (app == APP_FILESAFE)
        filesafe_input(con, c);
    else if (app == APP_PCSAFE)
        pcsafe_app_input(con, c);
    else if (app == APP_SKYHOP)
        skyhop_input(c);
    else if (app == APP_HOP3D)
        hop3d_input(c);
    else if (app == APP_BOARD)
        boardmgr_input(con, c);
    (void)con; (void)c;                // other apps take no keyboard input
}

void app_click(enum app_id app, struct console *con, int mx, int my, int dbl)
{
    if (app == APP_DOWNLOAD)
        download_app_click(con, mx, my);
    else if (app == APP_MUSIC)
        music_app_click(con, mx, my);
    (void)mx; (void)my; (void)dbl;
}

int app_wants_pixels(enum app_id app)
{
    return app == APP_PAINT || app == APP_SKYHOP || app == APP_FILES ||
           app == APP_HOP3D || app == APP_BOARD ||
           app == APP_INTERNET;
}

int app_pixel_resizable(enum app_id app)
{
    return app == APP_FILES || app == APP_INTERNET || app == APP_BOARD;
}

int app_wants_esc(enum app_id app, struct console *con)
{
    if (app == APP_FILESAFE)
        return filesafe_wants_esc();
    if (app == APP_FILES)
        return explorer_wants_esc(con);
    if (app == APP_INTERNET)
        return internet_wants_esc(con);
    if (app == APP_SHELL)
        return proc_attached(con);      // a running program gets ESC
    return 0;
}

int app_context(enum app_id app, struct console *con, int mx, int my,
                const char *const **items)
{
    if (app == APP_FILES)
        return explorer_context(con, mx, my, items);
    return 0;
}

void app_context_pick(enum app_id app, struct console *con, int idx)
{
    if (app == APP_FILES)
        explorer_context_pick(con, idx);
}

void app_wheel(enum app_id app, struct console *con, int mx, int my, int dz)
{
    (void)mx; (void)my;
    if (app == APP_FILES)
        explorer_wheel(con, dz);
    else if (app == APP_INTERNET)
        internet_wheel(con, dz);
    else if (app == APP_BOARD)
        boardmgr_wheel(con, dz);
}

void app_close(enum app_id app, struct console *con)
{
    if (app == APP_FILES)
        explorer_close(con);
    else if (app == APP_NOTEPAD)
        notepad_close(con);
    else if (app == APP_INTERNET)
        internet_close(con);
    else if (app == APP_HOP3D)
        hop3d_close();
    else if (app == APP_BOARD)
        boardmgr_close(con);
    else if (app == APP_SHELL)
        proc_kill_console(con);         // its programs end with the window
}

void app_tick(enum app_id app)
{
    if (app == APP_SKYHOP)
        skyhop_tick();
    else if (app == APP_HOP3D)
        hop3d_tick();
    else if (app == APP_BOARD)
        boardmgr_tick();
}

void app_repaint_pixels(enum app_id app, struct console *con,
                        uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    if (app == APP_PAINT)
        paint_repaint(con, x, y, w, h);
    else if (app == APP_SKYHOP)
        skyhop_repaint(x, y, w, h);
    else if (app == APP_HOP3D)
        hop3d_repaint(x, y, w, h);
    else if (app == APP_BOARD)
        boardmgr_repaint(con, x, y, w, h);
    else if (app == APP_FILES)
        explorer_repaint(con, x, y, w, h);
    else if (app == APP_INTERNET)
        internet_repaint(con, x, y, w, h);
}

void app_pointer(enum app_id app, struct console *con,
                 int mx, int my, int left)
{
    if (app == APP_PAINT)
        paint_pointer(con, mx, my, left);
    else if (app == APP_SKYHOP)
        skyhop_pointer(left);
    else if (app == APP_HOP3D)
        hop3d_pointer(mx, my, left);
    else if (app == APP_BOARD)
        boardmgr_pointer(con, mx, my, left);
    else if (app == APP_FILES)
        explorer_pointer(con, mx, my, left);
    else if (app == APP_INTERNET)
        internet_pointer(con, mx, my, left);
}

// after a full console re-render (drag, focus change): apps that paint
// pixels over their console get a chance to put them back
void app_after_paint(enum app_id app, struct console *con)
{
    if (app == APP_SHELL)
        shell_app_repaint(con);
    else if (app == APP_MUSIC)
        music_app_repaint(con);
    else if (app == APP_DOWNLOAD)
        download_app_repaint(con);
    else if (app == APP_UPDATE)
        update_app_repaint(con);
    else if (app == APP_SETTINGS)
        settings_app_repaint(con);
    else if (app == APP_FILESAFE)
        filesafe_repaint(con);
    else if (app == APP_PCSAFE)
        pcsafe_app_repaint(con);
    else
        appbar_restore(con);           // Notepad, Viewer, Runner, Code...
}

const char *app_name(enum app_id app)
{
    if (app == APP_SHELL)     return "Shell";
    if (app == APP_NOTEPAD)   return "Notepad";
    if (app == APP_FILES)     return "File Explorer";
    if (app == APP_VIEWER)    return "Viewer";
    if (app == APP_RUNNER)    return "Runner";
    if (app == APP_INTERNET)  return "Internet";
    if (app == APP_PAINT)     return "Paint";
    if (app == APP_SETTINGS)  return "Settings";
    if (app == APP_MUSIC)     return "Music";
    if (app == APP_DOWNLOAD)  return "Download";
    if (app == APP_UPDATE)    return "Update";
    if (app == APP_CODE)     return "Code";
    if (app == APP_FILESAFE)  return "FileSafe";
    if (app == APP_PCSAFE)    return "PCsafe";
    if (app == APP_SKYHOP)    return "SkyHop";
    if (app == APP_HOP3D)     return "Hop 3D";
    if (app == APP_BOARD)     return "BoardManager";
    return "?";
}

uint32_t app_accent(enum app_id app)
{
    if (app == APP_SHELL)     return 0x546E7A;
    if (app == APP_NOTEPAD)   return 0xB8860B;
    if (app == APP_FILES)     return 0x1E5AA8;
    if (app == APP_VIEWER)    return 0x78909C;
    if (app == APP_RUNNER)    return 0x78909C;
    if (app == APP_INTERNET)  return 0xE53935;
    if (app == APP_PAINT)     return 0x8E24AA;
    if (app == APP_SETTINGS)  return 0x616161;
    if (app == APP_MUSIC)     return 0xD81B60;
    if (app == APP_DOWNLOAD)  return 0x00897B;
    if (app == APP_UPDATE)    return 0x43A047;
    if (app == APP_CODE)     return 0x007ACC;
    if (app == APP_FILESAFE)  return 0x2F6FDE;
    if (app == APP_PCSAFE)    return 0x16A34A;
    if (app == APP_SKYHOP)    return 0xF4A300;
    if (app == APP_HOP3D)     return 0x2BB673;
    if (app == APP_BOARD)     return 0x22305A;
    return 0x616161;
}
