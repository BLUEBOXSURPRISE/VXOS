#include "splash.h"
#include "gfx.h"
#include "font.h"
#include "logo.h"
#include "version.h"
#include "timer.h"

#define SPL_BG       0x11151F
#define SPL_TEXT     0xF2F4F8
#define SPL_SUB      0x8C96AA
#define SPL_TRACK    0x262D3D
#define SPL_FILL     0x4F8CFF
#define SPL_LOGO     160
#define SPL_BAR_W    360
#define SPL_BAR_H    6
#define SPL_MIN_MS   1000             // the logo stays up at least this long

static int strlen_(const char *s) { int n = 0; while (s[n]) n++; return n; }

static uint32_t top(void) { return gfx_height() / 2 - 190; }

void splash_show(void)
{
    if (!gfx_available())
        return;
    uint32_t w = gfx_width(), h = gfx_height();
    gfx_fill_rect(0, 0, w, h, SPL_BG);
    logo_draw((w - SPL_LOGO) / 2, top(), SPL_LOGO);
    const char *k = KERNEL_NAME;
    gfx_text_scaled((w - (uint32_t)strlen_(k) * 8 * 3) / 2,
                    top() + SPL_LOGO + 30, k, SPL_TEXT, 3, 0);
    const char *v = OS_NAME " " OS_VERSION;
    gfx_text_fg((w - (uint32_t)strlen_(v) * FONT_W) / 2,
                top() + SPL_LOGO + 90, v, SPL_SUB);
    splash_step(0, "starting");
}

void splash_step(int percent, const char *what)
{
    if (!gfx_available())
        return;
    uint32_t w = gfx_width();
    uint32_t bx = (w - SPL_BAR_W) / 2, by = top() + SPL_LOGO + 130;
    if (percent > 100) percent = 100;
    gfx_fill_rect_r(bx, by, SPL_BAR_W, SPL_BAR_H, 3, SPL_TRACK);
    uint32_t fw = SPL_BAR_W * (uint32_t)percent / 100;
    if (fw >= SPL_BAR_H)
        gfx_fill_rect_r(bx, by, fw, SPL_BAR_H, 3, SPL_FILL);
    gfx_fill_rect(0, by + 20, w, FONT_H, SPL_BG);
    gfx_text_fg((w - (uint32_t)strlen_(what) * FONT_W) / 2, by + 20, what,
                SPL_SUB);
    gfx_present();
    // the kernel boots in a blink: hold the TaskBoard screen long enough to
    // be seen (only waits if booting was faster; the PIT is running by now)
    if (percent >= 100)
        while (timer_uptime_ms() < SPL_MIN_MS)
            __asm__ volatile ("hlt");
}
