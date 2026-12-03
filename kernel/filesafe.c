#include "filesafe.h"
#include "safecrypt.h"
#include "ramfs.h"
#include "store.h"
#include "term.h"
#include "kb.h"
#include "gfx.h"
#include "appbar.h"
#include "desktop.h"

// FileSafe: lock files with a password for a secure work environment.
// Pick a file, Enter, type a password (twice to lock): the file becomes
// <name>.safe -- AES-256 encrypted, HMAC-sealed -- and the original is
// zeroed, deleted and wiped off the drive's free space. Enter on a .safe
// file + the password unlocks it back to the original.

#define FS_ACCENT   0x2F6FDE
#define FS_LIST_MAX 24
#define FS_PW_MAX   48
#define FS_ROW0     4                  // first list row (under the appbar)
#define FS_SUFFIX   ".safe"

enum fs_mode { FS_LIST, FS_PW, FS_PW2 };

static struct {
    enum fs_mode mode;
    char names[FS_LIST_MAX][RAMFS_NAME_MAX];
    uint32_t sizes[FS_LIST_MAX];
    int n, sel;
    char pw[FS_PW_MAX], pw1[FS_PW_MAX];
    int pwn, pw1n;
    char msg[96];
    uint8_t msg_bad;
    uint8_t changed;                   // files changed: refresh desktop icons
} fs;

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static int is_safe(const char *nm)
{
    int n = slen(nm), m = slen(FS_SUFFIX);
    if (n <= m)
        return 0;
    for (int i = 0; i < m; i++)
        if (nm[n - m + i] != FS_SUFFIX[i])
            return 0;
    return 1;
}

static void say(const char *m, int bad)
{
    int i = 0;
    for (; m[i] && i < (int)sizeof fs.msg - 1; i++)
        fs.msg[i] = m[i];
    fs.msg[i] = 0;
    fs.msg_bad = (uint8_t)bad;
}

static void scan(void)
{
    fs.n = 0;
    for (int i = 0; fs.n < FS_LIST_MAX; i++) {
        const char *nm;
        uint32_t sz;
        int dir;
        if (!ramfs_enum(i, &nm, &sz, &dir))
            break;
        if (dir)
            continue;
        int k = 0;
        for (; nm[k] && k < RAMFS_NAME_MAX - 1; k++)
            fs.names[fs.n][k] = nm[k];
        fs.names[fs.n][k] = 0;
        fs.sizes[fs.n] = sz;
        fs.n++;
    }
    if (fs.sel >= fs.n)
        fs.sel = fs.n ? fs.n - 1 : 0;
}

static void put_num(uint32_t v)
{
    char d[12];
    int n = 0;
    if (!v) d[n++] = '0';
    while (v) { d[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) term_putc(d[--n]);
}

static void draw(struct console *con)
{
    term_use(con);
    term_protect(con, APPBAR_ROWS);
    term_clear();
    int locked = 0;
    for (int i = 0; i < fs.n; i++)
        locked += is_safe(fs.names[i]);
    char status[24] = "  locked";
    status[0] = (char)('0' + (locked > 9 ? 9 : locked));
    appbar_paint(con, "FileSafe", status, FS_ACCENT);

    for (int i = 0; i < fs.n; i++) {
        term_goto(con, 0, FS_ROW0 + i);
        int on = i == fs.sel;
        int safe = is_safe(fs.names[i]);
        term_setcolor(on ? (uint8_t)0x7F : (safe ? 0x01 : 0x07));
        term_puts(safe ? "  [locked]  " : "            ");
        term_puts(fs.names[i]);
        term_puts("  (");
        put_num(fs.sizes[i]);
        term_puts(" bytes)  ");
    }
    if (!fs.n) {
        term_goto(con, 0, FS_ROW0);
        term_setcolor(0x08);
        term_puts("  no files yet -- write one in Notepad first");
    }

    int y = FS_ROW0 + (fs.n ? fs.n : 1) + 1;
    term_goto(con, 0, y);
    term_setcolor(0x07);
    if (fs.mode == FS_LIST) {
        term_puts("  up/down pick a file   enter locks / unlocks it   esc closes");
    } else {
        const char *nm = fs.names[fs.sel];
        term_setcolor(0x01);
        term_puts(fs.mode == FS_PW2 ? "  type the password again: "
                  : is_safe(nm) ? "  password to unlock: "
                                : "  new password to lock: ");
        for (int i = 0; i < fs.pwn; i++)
            term_putc('*');
        term_putc('_');
        term_goto(con, 0, y + 1);
        term_setcolor(0x08);
        term_puts("  enter = ok   esc = cancel");
    }
    if (fs.msg[0]) {
        term_goto(con, 0, y + 3);
        term_setcolor(fs.msg_bad ? 0x04 : 0x02);
        term_puts("  ");
        term_puts(fs.msg);
    }
}

static void clear_pw(void)
{
    secure_zero(fs.pw, sizeof fs.pw);
    secure_zero(fs.pw1, sizeof fs.pw1);
    fs.pwn = fs.pw1n = 0;
}

// the slow part (key stretching + disk wipe): say so on screen first
static void busy(struct console *con, const char *what)
{
    say(what, 0);
    draw(con);
    gfx_present();
}

static void finish_store(struct console *con)
{
    busy(con, "saving + wiping free space on the drive...");
    if (store_flush() < 0)
        return;                         // no drive: RAM only, nothing to wipe
    store_wipe_free();
}

static void do_lock(struct console *con)
{
    const char *nm = fs.names[fs.sel];
    char out[RAMFS_NAME_MAX];
    int n = slen(nm), m = slen(FS_SUFFIX);
    if (n + m >= RAMFS_NAME_MAX) {
        say("that name is too long to lock", 1);
        return;
    }
    for (int i = 0; i < n; i++) out[i] = nm[i];
    for (int i = 0; i <= m; i++) out[n + i] = FS_SUFFIX[i];

    busy(con, "locking (stretching the password)...");
    uint32_t size = 0;
    const char *data = ramfs_read(nm, &size);
    uint32_t blen = 0;
    uint8_t *blob = data ? safe_lock(nm, (const uint8_t *)data, size,
                                     fs.pw, (uint32_t)fs.pwn, &blen) : 0;
    clear_pw();
    if (!blob) {
        say("could not lock it (out of memory?)", 1);
        return;
    }
    int rc = ramfs_write(out, (const char *)blob, blen);
    safe_free(blob, blen);
    if (rc != 0) {
        say("could not save the locked file (disk table full?)", 1);
        return;
    }
    ramfs_delete(nm);                   // plaintext: zeroed + gone
    finish_store(con);
    scan();
    say("locked -- AES-256, original wiped", 0);
    fs.changed = 1;
}

static void do_unlock(struct console *con)
{
    const char *nm = fs.names[fs.sel];
    busy(con, "unlocking (stretching the password)...");
    uint32_t size = 0;
    const char *data = ramfs_read(nm, &size);
    char orig[RAMFS_NAME_MAX];
    uint32_t plen = 0;
    uint8_t *plain = data ? safe_unlock((const uint8_t *)data, size,
                                        fs.pw, (uint32_t)fs.pwn,
                                        orig, sizeof orig, &plen) : 0;
    clear_pw();
    if (!plain) {
        say("wrong password, or the file was changed", 1);
        return;
    }
    if (ramfs_read(orig, 0)) {
        safe_free(plain, plen);
        say("a file with the original name is in the way", 1);
        return;
    }
    int rc = ramfs_write(orig, (const char *)plain, plen);
    safe_free(plain, plen);
    if (rc != 0) {
        say("could not save the unlocked file", 1);
        return;
    }
    ramfs_delete(nm);
    finish_store(con);
    scan();
    say("unlocked -- lock it again when you're done", 0);
    fs.changed = 1;
}

void filesafe_open(struct console *con)
{
    fs.mode = FS_LIST;
    fs.sel = 0;
    fs.msg[0] = 0;
    clear_pw();
    scan();
    draw(con);
}

void filesafe_repaint(struct console *con)
{
    draw(con);
}

static void pw_key(struct console *con, char c)
{
    if (c == 27) {                      // ESC cancels the prompt only
        clear_pw();
        fs.mode = FS_LIST;
        say("cancelled", 0);
        return;
    }
    if (c == '\b') {
        if (fs.pwn)
            fs.pw[--fs.pwn] = 0;
        return;
    }
    if (c >= 32 && c < 127) {
        if (fs.pwn < FS_PW_MAX - 1)
            fs.pw[fs.pwn++] = c;
        return;
    }
    if (c != '\n')
        return;
    if (fs.pwn < 4) {
        say("use at least 4 characters", 1);
        return;
    }
    const char *nm = fs.names[fs.sel];
    if (is_safe(nm)) {
        fs.mode = FS_LIST;
        do_unlock(con);
    } else if (fs.mode == FS_PW) {      // locking: ask twice
        for (int i = 0; i < FS_PW_MAX; i++) fs.pw1[i] = fs.pw[i];
        fs.pw1n = fs.pwn;
        secure_zero(fs.pw, sizeof fs.pw);
        fs.pwn = 0;
        fs.mode = FS_PW2;
        say("", 0);
    } else {
        int same = fs.pwn == fs.pw1n;
        for (int i = 0; same && i < fs.pwn; i++)
            same = fs.pw[i] == fs.pw1[i];
        fs.mode = FS_LIST;
        if (!same) {
            clear_pw();
            say("the passwords didn't match -- nothing was locked", 1);
        } else {
            do_lock(con);
        }
    }
}

// FileSafe eats ESC itself while a password prompt is open
int filesafe_wants_esc(void)
{
    return fs.mode != FS_LIST;
}

void filesafe_input(struct console *con, char c)
{
    if (fs.mode != FS_LIST) {
        pw_key(con, c);
    } else if (c == KEY_UP) {
        if (fs.sel > 0) fs.sel--;
    } else if (c == KEY_DOWN) {
        if (fs.sel < fs.n - 1) fs.sel++;
    } else if (c == '\n' && fs.n) {
        clear_pw();
        fs.mode = FS_PW;
        fs.msg[0] = 0;
    }
    draw(con);
    if (fs.changed) {
        fs.changed = 0;
        desktop_repaint();              // desktop icons follow the files
    }
}
