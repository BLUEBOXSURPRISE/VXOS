#include "logo.h"
#include "gfx.h"

// Every measurement is a fraction of `size` (in 1/32nds), so the board
// looks the same from 16px to 256px.

#define LOGO_BOARD   0x1E2433        // the board itself
#define LOGO_RIM     0x3A4357        // header strip across the top
#define LOGO_EDGE    0x5B6782        // outline: the board reads on dark bars
#define LOGO_CARD_A  0x4F8CFF        // to do    (blue)
#define LOGO_CARD_B  0xFFB020        // doing    (amber)
#define LOGO_CARD_C  0x2FC48D        // done     (green)

static uint32_t u(uint32_t size, uint32_t n) { return size * n / 32; }

void logo_draw(uint32_t x, uint32_t y, uint32_t size)
{
    if (size < 12)
        size = 12;
    uint32_t e = size >= 64 ? 2 : 1;                 // outline thickness
    gfx_fill_rect_r(x - e, y - e, size + 2 * e, size + 2 * e, u(size, 7) + e,
                    LOGO_EDGE);
    gfx_fill_rect_r(x, y, size, size, u(size, 7), LOGO_BOARD);
    gfx_fill_rect_top_r(x, y, size, u(size, 6), u(size, 7), LOGO_RIM);

    // three columns; each column's cards show how far the work has got
    static const uint32_t col_cards[3] = {3, 2, 1};
    static const uint32_t col_rgb[3] = {LOGO_CARD_A, LOGO_CARD_B, LOGO_CARD_C};
    uint32_t pad = u(size, 4), gap = u(size, 2);
    if (!gap) gap = 1;
    uint32_t cw = (size - 2 * pad - 2 * gap) / 3;
    uint32_t ch = u(size, 5);
    if (ch < 2) ch = 2;
    uint32_t top = y + u(size, 9);
    for (uint32_t c = 0; c < 3; c++) {
        uint32_t cx = x + pad + c * (cw + gap);
        for (uint32_t k = 0; k < col_cards[c]; k++)
            gfx_fill_rect_r(cx, top + k * (ch + gap), cw, ch,
                            u(size, 1), col_rgb[c]);
    }
}
