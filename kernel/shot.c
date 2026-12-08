#include "shot.h"
#include "gfx.h"
#include "png.h"
#include "heap.h"
#include "files.h"
#include "ramfs.h"
#include "store.h"

#define SHOT_SCALE 3                   // 1400x900 -> 466x300 (Paint-sized)

static char name[32];

static void pick_name(void)
{
    for (int i = 1; i < 100; i++) {
        int k = 0;
        const char *pre = "/Pictures/shot";   // 2.2: off the desktop
        while (pre[k]) { name[k] = pre[k]; k++; }
        if (i >= 10) name[k++] = (char)('0' + i / 10);
        name[k++] = (char)('0' + i % 10);
        name[k++] = '.'; name[k++] = 'p'; name[k++] = 'n'; name[k++] = 'g';
        name[k] = 0;
        if (!files_read(name, 0) && !files_read(name + 9, 0))
            return;                     // (1.x shots lived at the top)
    }
}

const char *shot_take(void)
{
    uint32_t w = gfx_width() / SHOT_SCALE, h = gfx_height() / SHOT_SCALE;
    uint32_t rgb_n = w * h * 3, out_max = h * (1 + w * 3) + 4096;
    uint8_t *rgb = kmalloc(rgb_n);
    uint8_t *out = rgb ? kmalloc(out_max) : 0;
    if (!out) {
        if (rgb) kfree(rgb);
        return 0;
    }
    // box filter: each output pixel is the average of a 3x3 block
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint32_t r = 0, g = 0, b = 0;
            for (uint32_t dy = 0; dy < SHOT_SCALE; dy++)
                for (uint32_t dx = 0; dx < SHOT_SCALE; dx++) {
                    uint32_t p = gfx_read_rgb(x * SHOT_SCALE + dx,
                                              y * SHOT_SCALE + dy);
                    r += (p >> 16) & 0xFF;
                    g += (p >> 8) & 0xFF;
                    b += p & 0xFF;
                }
            uint8_t *d = rgb + (y * w + x) * 3;
            d[0] = (uint8_t)(r / (SHOT_SCALE * SHOT_SCALE));
            d[1] = (uint8_t)(g / (SHOT_SCALE * SHOT_SCALE));
            d[2] = (uint8_t)(b / (SHOT_SCALE * SHOT_SCALE));
        }
    int32_t n = png_encode(rgb, w, h, out, out_max);
    kfree(rgb);
    pick_name();
    int ok = n > 0 && ramfs_write(name, (const char *)out, (uint32_t)n) == 0;
    kfree(out);
    if (!ok)
        return 0;
    store_flush();
    return name;
}
