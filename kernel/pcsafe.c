#include "pcsafe.h"
#include "pcsafe_rules.h"
#include "sha256.h"
#include "ramfs.h"
#include "files.h"
#include "store.h"
#include "term.h"
#include "appbar.h"

#define PC_ACCENT   0x16A34A
#define PC_LOG_MAX  8
#define PC_ROW0     4

static char killed[PC_LOG_MAX][RAMFS_NAME_MAX];   // newest first
static int nkilled;                               // total since boot
static int alert;
static int last_scan_kills = -1;                  // -1 = no scan yet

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

int pcsafe_is_program(const char *path)
{
    if (ends_with(path, ".js") || ends_with(path, ".app"))
        return 1;
    uint32_t n = 0;                      // 2.2: ELF executables (ring 3)
    const char *d = files_read(path, &n);
    return d && n >= 4 && d[0] == 0x7F && d[1] == 'E' && d[2] == 'L' &&
           d[3] == 'F';
}

int pcsafe_rule_count(void)
{
    return PCSAFE_RULE_COUNT;
}

static int official(const char *data, uint32_t size)
{
    uint8_t h[32];
    sha256(data, size, h);
    for (int r = 0; r < PCSAFE_RULE_COUNT; r++) {
        int same = 1;
        for (int i = 0; same && i < 32; i++)
            same = h[i] == pcsafe_rules[r][i];
        if (same)
            return 1;
    }
    return 0;
}

static void note_kill(const char *path)
{
    for (int i = PC_LOG_MAX - 1; i > 0; i--)
        for (int k = 0; k < RAMFS_NAME_MAX; k++)
            killed[i][k] = killed[i - 1][k];
    int k = 0;
    for (; path[k] && k < RAMFS_NAME_MAX - 1; k++)
        killed[0][k] = path[k];
    killed[0][k] = 0;
    nkilled++;
    alert = 1;
}

// kill = zero + delete from the writable filesystem. Base-system files
// (read-only initramfs) are official by construction, so a non-matching
// program always lives in ramfs.
static int kill(const char *path)
{
    if (ramfs_delete(path) != 0)
        return 0;
    note_kill(path);
    return 1;
}

int pcsafe_guard(const char *path)
{
    if (!pcsafe_is_program(path))
        return 1;                      // not a program: nothing to rule on
    uint32_t size = 0;
    const char *data = files_read(path, &size);
    if (!data)
        return 0;
    if (official(data, size))
        return 1;
    if (kill(path))
        store_flush();                 // the kill survives reboot
    return 0;
}

int pcsafe_scan(void)
{
    int kills = 0;
    for (int i = 0; ; ) {
        const char *nm;
        uint32_t sz;
        int dir;
        if (!ramfs_enum(i, &nm, &sz, &dir))
            break;
        if (!dir && pcsafe_is_program(nm)) {
            const char *data = ramfs_read(nm, &sz);
            if (data && !official(data, sz)) {
                char path[RAMFS_NAME_MAX];
                int k = 0;
                for (; nm[k] && k < RAMFS_NAME_MAX - 1; k++)
                    path[k] = nm[k];
                path[k] = 0;
                if (kill(path)) {
                    kills++;
                    continue;          // the table shifted: same index again
                }
            }
        }
        i++;
    }
    if (kills)
        store_flush();
    last_scan_kills = kills;
    return kills;
}

int pcsafe_take_alert(void)
{
    int a = alert;
    alert = 0;
    return a;
}

// --- the PCsafe window ---------------------------------------------------------

static void put_num(int v)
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
    appbar_paint(con, "PCsafe", nkilled ? "threats stopped" : "protected",
                 nkilled ? 0xE5484D : PC_ACCENT);

    term_goto(con, 0, PC_ROW0);
    term_setcolor(0x02);
    term_puts("  ON  -- only official programs may run on this PC");
    term_goto(con, 0, PC_ROW0 + 1);
    term_setcolor(0x07);
    term_puts("  rules: ");
    put_num(PCSAFE_RULE_COUNT);
    term_puts(" official program fingerprints (SHA-256)");
    term_goto(con, 0, PC_ROW0 + 2);
    term_puts("  last scan: ");
    if (last_scan_kills < 0)
        term_puts("not yet");
    else if (last_scan_kills == 0)
        term_puts("clean");
    else {
        put_num(last_scan_kills);
        term_puts(" killed");
    }

    term_goto(con, 0, PC_ROW0 + 4);
    term_setcolor(nkilled ? 0x04 : 0x08);
    if (!nkilled)
        term_puts("  nothing has been killed since boot");
    else {
        term_puts("  killed since boot: ");
        put_num(nkilled);
        int show = nkilled < PC_LOG_MAX ? nkilled : PC_LOG_MAX;
        for (int i = 0; i < show; i++) {
            term_goto(con, 0, PC_ROW0 + 5 + i);
            term_puts("    x  ");
            term_puts(killed[i]);
            term_puts("  (not an official program)");
        }
    }

    term_goto(con, 0, PC_ROW0 + 15);
    term_setcolor(0x07);
    term_puts("  s = scan the whole disk now   esc closes");
}

void pcsafe_app_open(struct console *con)
{
    draw(con);
}

void pcsafe_app_repaint(struct console *con)
{
    draw(con);
}

void pcsafe_app_input(struct console *con, char c)
{
    if (c == 's' || c == 'S')
        pcsafe_scan();
    draw(con);
}
