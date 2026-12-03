#include "appbar.h"
#include "gfx.h"
#include "font.h"

#define BAR_BG     0xF7F7FA
#define BAR_LINE   0xD8D8DE
#define BAR_TITLE  0x28282E
#define BAR_STATUS 0x8A8A92
#define BAR_H      (APPBAR_ROWS * FONT_H)   // 48px

static int str_len(const char *s) { int n = 0; while (s[n]) n++; return n; }

// VXOS: windows overlap and move, so every console's last appbar is kept
// here and can be put back after the wm re-renders the console's text.
#define BAR_SLOTS 12
#define BAR_TXT   40

static struct {
    const struct console *con;
    char title[BAR_TXT], status[BAR_TXT];
    uint32_t accent;
} saved[BAR_SLOTS];

static void keep(char *dst, const char *src)
{
    int i = 0;
    for (; src && src[i] && i < BAR_TXT - 1; i++)
        dst[i] = src[i];
    dst[i] = 0;
}

static void remember(struct console *con, const char *title,
                     const char *status, uint32_t accent)
{
    int slot = -1;
    for (int i = 0; i < BAR_SLOTS; i++)
        if (saved[i].con == con) { slot = i; break; }
    for (int i = 0; slot < 0 && i < BAR_SLOTS; i++)
        if (!saved[i].con) slot = i;
    if (slot < 0)
        slot = 0;
    saved[slot].con = con;
    if (saved[slot].title != title)         // restore passes our own copy
        keep(saved[slot].title, title);
    if (saved[slot].status != status)
        keep(saved[slot].status, status);
    saved[slot].accent = accent;
}

void appbar_restore(struct console *con)
{
    for (int i = 0; i < BAR_SLOTS; i++)
        if (saved[i].con == con) {
            appbar_paint(con, saved[i].title, saved[i].status,
                         saved[i].accent);
            return;
        }
}

void appbar_forget(struct console *con)
{
    for (int i = 0; i < BAR_SLOTS; i++)
        if (saved[i].con == con)
            saved[i].con = 0;
}

void appbar_paint(struct console *con, const char *title,
                  const char *status, uint32_t accent)
{
    remember(con, title, status, accent);
    uint32_t vx, vy, vw, vh;
    term_view(con, &vx, &vy, &vw, &vh);
    (void)vh;

    gfx_fill_rect(vx, vy, vw, BAR_H, BAR_BG);
    gfx_fill_rect(vx, vy + BAR_H, vw, 1, BAR_LINE);

    // accent dot + title
    gfx_fill_circle(vx + 22, vy + BAR_H / 2, 6, accent);
    gfx_text(vx + 38, vy + (BAR_H - FONT_H) / 2, title,
             BAR_TITLE, BAR_BG);

    // status, right-aligned
    if (status && status[0]) {
        int n = str_len(status);
        uint32_t sw = (uint32_t)n * FONT_W;
        gfx_text(vx + vw - sw - 16, vy + (BAR_H - FONT_H) / 2, status,
                 BAR_STATUS, BAR_BG);
    }
}
