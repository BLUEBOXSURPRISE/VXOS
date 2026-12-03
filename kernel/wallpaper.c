#include "wallpaper.h"
#include "gfx.h"
#include "settings.h"
#include "version.h"

struct theme {
    const char *name;
    uint32_t top, bottom, mark;
};

static const struct theme themes[] = {
    { "Ocean",    0x3B5BDB, 0x101A3A, 0x2A3D7A },
    { "Sunset",   0xF0766E, 0x3A1C71, 0x6B2F6E },
    { "Forest",   0x2F9E6E, 0x0B2A1F, 0x1F5C44 },
    { "Graphite", 0x4A5568, 0x111318, 0x353C4A },
    { "Grape",    0x8E44AD, 0x1B1036, 0x4A2A6E },
};
#define N_THEMES (int)(sizeof themes / sizeof themes[0])

static int cur;

void wallpaper_load(void)
{
    char v[8];
    if (settings_get("wallpaper", v, sizeof v) == 0 && v[0] >= '0' &&
        v[0] < '0' + N_THEMES)
        cur = v[0] - '0';
}

void wallpaper_next(void)
{
    cur = (cur + 1) % N_THEMES;
    char v[2] = { (char)('0' + cur), 0 };
    settings_set("wallpaper", v);
}

const char *wallpaper_name(void)
{
    return themes[cur].name;
}

static uint32_t mix(uint32_t a, uint32_t b, uint32_t t)   // t = 0..255
{
    uint32_t r = (((a >> 16) & 0xFF) * (255 - t) + ((b >> 16) & 0xFF) * t) / 255;
    uint32_t g = (((a >> 8) & 0xFF) * (255 - t) + ((b >> 8) & 0xFF) * t) / 255;
    uint32_t bl = ((a & 0xFF) * (255 - t) + (b & 0xFF) * t) / 255;
    return (r << 16) | (g << 8) | bl;
}

void wallpaper_paint(uint32_t w, uint32_t h)
{
    const struct theme *t = &themes[cur];
    for (uint32_t y = 0; y < h; y++)
        gfx_fill_rect(0, y, w, 1, mix(t->top, t->bottom, y * 255 / h));
    gfx_text_scaled(w - 4 * 8 * 5 - 40, h - 16 * 5 - 30, OS_NAME, t->mark,
                    5, 0);
}
