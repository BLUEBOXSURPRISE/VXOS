#include "skyhop.h"
#include "gfx.h"
#include "font.h"
#include "timer.h"
#include "kb.h"
#include "settings.h"

// Fixed-step physics (one step per STEP_MS) in 1/256-pixel fixed point,
// so it plays the same at any frame rate. Only the play field is redrawn
// each frame -- a few hundred KB of RAM writes -- then gfx_present ships
// just that rectangle.

#define STEP_MS      16
#define FP           256               // fixed-point scale
#define GRAVITY      (FP * 34 / 100)   // per step^2
#define FLAP_V       (-FP * 6)         // flap velocity
#define MAX_FALL     (FP * 9)
#define SPEED        2                 // tower scroll px per step
#define BIRD_X       110
#define BIRD_R       11
#define TOWER_W      58
#define CAP_H        16
#define GAP          140
#define SPACING      210
#define N_TOWERS     3
#define GROUND_H     56
#define FIELD_SKY    (SKYHOP_H - GROUND_H)
#define DEAD_WAIT_MS 600

#define COL_SKY_TOP  0x6EC6FF
#define COL_SKY_BOT  0xCDEFFF
#define COL_TOWER    0x2FB36B
#define COL_TOWER_HI 0x5CD68E
#define COL_TOWER_DK 0x1F7A49
#define COL_GROUND   0xE9C46A
#define COL_GRASS    0x7BC950
#define COL_BIRD     0xFFC93C
#define COL_WING     0xF4A300
#define COL_BEAK     0xFF7A1A
#define COL_EYE      0x1C1F26
#define COL_TEXT     0xFFFFFF
#define COL_SHADOW   0x1C1F26

enum hop_state { HOP_READY, HOP_PLAY, HOP_DEAD };

static struct {
    enum hop_state state;
    int32_t y, vy;                     // bird, fixed point
    int32_t tx[N_TOWERS], gap_y[N_TOWERS];
    uint8_t passed[N_TOWERS];
    int score, best;
    uint64_t last_ms, dead_ms;
    uint32_t seed;
    uint32_t bx, by;                   // field origin on screen
    int ground_off;
    uint8_t open;
} g;

static uint32_t rnd(void)
{
    g.seed = g.seed * 1103515245u + 12345u;
    return g.seed >> 8;
}

static int32_t new_gap(void)
{
    int32_t lo = 70, hi = FIELD_SKY - 70 - GAP;
    return lo + (int32_t)(rnd() % (uint32_t)(hi - lo));
}

static void reset(void)
{
    g.state = HOP_READY;
    g.y = (FIELD_SKY / 2 - 20) * FP;
    g.vy = 0;
    g.score = 0;
    for (int i = 0; i < N_TOWERS; i++) {
        g.tx[i] = SKYHOP_W + 80 + i * SPACING;
        g.gap_y[i] = new_gap();
        g.passed[i] = 0;
    }
}

// --- drawing ------------------------------------------------------------------

static void text_c(uint32_t y, const char *s, int scale)
{
    int n = 0;
    while (s[n]) n++;
    uint32_t w = (uint32_t)(n * 8 * scale);
    uint32_t x = g.bx + (SKYHOP_W - w) / 2;
    gfx_text_scaled(x + 2, y + 2, s, COL_SHADOW, scale, 0);
    gfx_text_scaled(x, y, s, COL_TEXT, scale, 0);
}

static void num_str(int v, char *out)
{
    char d[12];
    int n = 0;
    if (!v) d[n++] = '0';
    while (v) { d[n++] = (char)('0' + v % 10); v /= 10; }
    int k = 0;
    while (n) out[k++] = d[--n];
    out[k] = 0;
}

static void draw_tower(int32_t x, int32_t gy)
{
    int32_t x0 = x < 0 ? 0 : x;
    int32_t x1 = x + TOWER_W > SKYHOP_W ? SKYHOP_W : x + TOWER_W;
    if (x1 <= x0)
        return;
    uint32_t sx = g.bx + (uint32_t)x0, w = (uint32_t)(x1 - x0);
    // top tower: 0 .. gy, bottom tower: gy + GAP .. ground
    gfx_fill_rect(sx, g.by, w, (uint32_t)gy, COL_TOWER);
    gfx_fill_rect(sx, g.by + (uint32_t)(gy + GAP), w,
                  (uint32_t)(FIELD_SKY - gy - GAP), COL_TOWER);
    if (x + 6 >= 0 && x + 12 <= SKYHOP_W) {          // a shine stripe
        gfx_fill_rect(g.bx + (uint32_t)(x + 6), g.by, 6, (uint32_t)gy,
                      COL_TOWER_HI);
        gfx_fill_rect(g.bx + (uint32_t)(x + 6), g.by + (uint32_t)(gy + GAP),
                      6, (uint32_t)(FIELD_SKY - gy - GAP), COL_TOWER_HI);
    }
    // caps, a little wider, at the gap edges
    int32_t c0 = x - 4 < 0 ? 0 : x - 4;
    int32_t c1 = x + TOWER_W + 4 > SKYHOP_W ? SKYHOP_W : x + TOWER_W + 4;
    if (c1 > c0) {
        gfx_fill_rect(g.bx + (uint32_t)c0, g.by + (uint32_t)(gy - CAP_H),
                      (uint32_t)(c1 - c0), CAP_H, COL_TOWER_DK);
        gfx_fill_rect(g.bx + (uint32_t)c0, g.by + (uint32_t)(gy + GAP),
                      (uint32_t)(c1 - c0), CAP_H, COL_TOWER_DK);
    }
}

static void draw_bird(void)
{
    uint32_t cx = g.bx + BIRD_X, cy = g.by + (uint32_t)(g.y / FP);
    gfx_fill_circle(cx, cy, BIRD_R, COL_BIRD);
    int flap_up = g.vy < 0;                            // wing up when rising
    gfx_fill_rect_r(cx - 12, cy + (flap_up ? -4 : 1), 12, 7, 3, COL_WING);
    gfx_fill_circle(cx + 5, cy - 4, 3, 0xFFFFFF);
    gfx_fill_circle(cx + 6, cy - 4, 1, COL_EYE);
    gfx_fill_rect_r(cx + 8, cy, 9, 5, 2, COL_BEAK);
}

static void draw(void)
{
    if (!g.open)
        return;
    gfx_set_clip((int32_t)g.bx, (int32_t)g.by, SKYHOP_W, SKYHOP_H);
    for (uint32_t r = 0; r < FIELD_SKY; r += 4) {      // sky in 4px bands
        uint32_t t = r * 255 / FIELD_SKY;
        uint32_t c = ((((COL_SKY_TOP >> 16) & 0xFF) * (255 - t) +
                       ((COL_SKY_BOT >> 16) & 0xFF) * t) / 255) << 16 |
                     ((((COL_SKY_TOP >> 8) & 0xFF) * (255 - t) +
                       ((COL_SKY_BOT >> 8) & 0xFF) * t) / 255) << 8 |
                     (((COL_SKY_TOP & 0xFF) * (255 - t) +
                       (COL_SKY_BOT & 0xFF) * t) / 255);
        gfx_fill_rect(g.bx, g.by + r, SKYHOP_W, 4, c);
    }
    for (int i = 0; i < N_TOWERS; i++)
        draw_tower(g.tx[i], g.gap_y[i]);
    // ground with a scrolling grass edge
    gfx_fill_rect(g.bx, g.by + FIELD_SKY, SKYHOP_W, GROUND_H, COL_GROUND);
    gfx_fill_rect(g.bx, g.by + FIELD_SKY, SKYHOP_W, 8, COL_GRASS);
    for (int x = -g.ground_off; x < SKYHOP_W; x += 24)
        if (x >= 0)
            gfx_fill_rect(g.bx + (uint32_t)x, g.by + FIELD_SKY + 8, 12, 4,
                          COL_GRASS);
    draw_bird();

    char s[16];
    num_str(g.score, s);
    text_c(g.by + 24, s, 3);
    if (g.state == HOP_READY) {
        text_c(g.by + 150, "SkyHop", 4);
        text_c(g.by + 300, "space / click to flap", 1);
    } else if (g.state == HOP_DEAD) {
        text_c(g.by + 150, "Game over", 3);
        char b[24] = "best ";
        num_str(g.best, b + 5);
        text_c(g.by + 210, b, 2);
        if (timer_uptime_ms() - g.dead_ms >= DEAD_WAIT_MS)
            text_c(g.by + 300, "flap to play again", 1);
    }
    gfx_clear_clip();
}

// --- game -----------------------------------------------------------------------

static void die(void)
{
    g.state = HOP_DEAD;
    g.dead_ms = timer_uptime_ms();
    if (g.score > g.best) {
        g.best = g.score;                      // a new record: keep it
        char v[12];
        int n = 0, s = g.best;
        char d[12];
        while (s) { d[n++] = (char)('0' + s % 10); s /= 10; }
        int k = 0;
        while (n) v[k++] = d[--n];
        v[k] = 0;
        settings_set("skyhop_best", v);
    }
}

static void step(void)
{
    g.ground_off = (g.ground_off + SPEED) % 24;
    if (g.state != HOP_PLAY)
        return;
    g.vy += GRAVITY;
    if (g.vy > MAX_FALL)
        g.vy = MAX_FALL;
    g.y += g.vy;
    int32_t by = g.y / FP;
    if (by - BIRD_R < 0) {
        g.y = BIRD_R * FP;
        g.vy = 0;
    }
    if (by + BIRD_R >= FIELD_SKY) {
        g.y = (FIELD_SKY - BIRD_R) * FP;
        die();
        return;
    }
    for (int i = 0; i < N_TOWERS; i++) {
        g.tx[i] -= SPEED;
        if (g.tx[i] + TOWER_W < 0) {              // recycle to the back
            int32_t far = g.tx[0];
            for (int k = 1; k < N_TOWERS; k++)
                if (g.tx[k] > far) far = g.tx[k];
            g.tx[i] = far + SPACING;
            g.gap_y[i] = new_gap();
            g.passed[i] = 0;
        }
        // hit test: the bird's box against the tower column outside the gap
        int32_t bx0 = BIRD_X - BIRD_R + 2, bx1 = BIRD_X + BIRD_R - 2;
        if (bx1 > g.tx[i] - 4 && bx0 < g.tx[i] + TOWER_W + 4 &&
            (by - BIRD_R + 2 < g.gap_y[i] ||
             by + BIRD_R - 2 > g.gap_y[i] + GAP)) {
            die();
            return;
        }
        if (!g.passed[i] && g.tx[i] + TOWER_W < BIRD_X - BIRD_R) {
            g.passed[i] = 1;
            g.score++;
        }
    }
}

static void flap(void)
{
    if (g.state == HOP_DEAD) {
        if (timer_uptime_ms() - g.dead_ms < DEAD_WAIT_MS)
            return;                            // no instant accidental restart
        reset();
    }
    if (g.state == HOP_READY)
        g.state = HOP_PLAY;
    g.vy = FLAP_V;
}

void skyhop_open(struct console *con)
{
    (void)con;
    g.seed = (uint32_t)timer_uptime_ms() * 2654435761u + 1;
    g.open = 1;
    char v[12];
    g.best = 0;
    if (settings_get("skyhop_best", v, sizeof v) == 0)
        for (int i = 0; v[i] >= '0' && v[i] <= '9'; i++)
            g.best = g.best * 10 + (v[i] - '0');
    reset();
    g.last_ms = timer_uptime_ms();
    draw();
}

void skyhop_repaint(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    (void)w; (void)h;
    g.bx = x;
    g.by = y;
    draw();
}

void skyhop_input(char c)
{
    if (c == ' ' || c == KEY_UP || c == '\n')
        flap();
}

void skyhop_pointer(int left)
{
    static int was;
    if (left && !was)
        flap();
    was = left;
}

void skyhop_tick(void)
{
    if (!g.open)
        return;
    uint64_t now = timer_uptime_ms();
    if (now - g.last_ms > 120)                 // was paused: no catch-up burst
        g.last_ms = now - STEP_MS;
    int steps = 0;
    while (now - g.last_ms >= STEP_MS) {
        step();
        g.last_ms += STEP_MS;
        steps++;
    }
    if (steps || g.state == HOP_DEAD)
        draw();
}
