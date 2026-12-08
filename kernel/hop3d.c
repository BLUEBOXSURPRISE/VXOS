#include "hop3d.h"
#include "r3d.h"
#include "gfx.h"
#include "font.h"
#include "kb.h"
#include "timer.h"
#include "settings.h"
#include "wm.h"

// Physics runs in fixed 16 ms steps (the same game on any machine), in
// fixed point: positions in 1/256 units, vertical speed in 1/4096 units
// per step. The camera trails behind the player and turns with Q / E.

#define STEP_MS     16
#define U           R3D_ONE             // one unit
#define HALF_W      (U * 3 / 10)        // the player is a 0.6 unit cube
#define HALF_H      (U * 3 / 10)
#define RUN         20                  // units/256 per step (~5 units/s)
#define GRAVITY     27                  // per step, in 1/4096 units
#define JUMP_V      640
#define MAX_FALL    1400
#define COYOTE      6                   // steps you can still jump after a ledge
#define TURN        14                  // camera turn per step (angle units)
#define CAM_BACK    (U * 5)
#define CAM_UP      (U * 22 / 10)
#define CAM_PITCH   60                  // looking down ~21 degrees
#define DEATH_Y     (-14 * U)
#define N_STARS     5

#define COL_PLAYER  0xF2552C
#define COL_STAR    0xFFD23F
#define COL_GOAL    0xF2C230
#define COL_CHECK   0xFF9F43
#define COL_POLE    0xEDEDED
#define COL_FLAG    0xE53935

struct plat { int16_t x0, y0, z0, x1, y1, z1; uint32_t col; uint8_t kind; };

enum { P_NORMAL, P_CHECK, P_GOAL };

// the course, in tenths of a unit
static const struct plat course[] = {
    { -30, -10, -30, 30, 0, 30, 0x6BC46D, P_NORMAL },     // start
    { -15, -10, 50, 15, 0, 80, 0x7FB3E8, P_NORMAL },
    { 20, 0, 100, 50, 10, 130, 0xE89A7F, P_NORMAL },
    { -20, 10, 150, 10, 20, 180, 0xB79AE8, P_NORMAL },
    { -6, 10, 200, 6, 16, 260, 0xE8D07F, P_NORMAL },        // the beam
    { -30, 15, 280, 0, 25, 310, 0x7FE8C9, P_NORMAL },
    { 20, 25, 320, 50, 35, 350, 0xE87FA9, P_NORMAL },
    { 60, 35, 370, 90, 45, 400, 0x9FD46B, P_NORMAL },
    { 100, 45, 410, 130, 55, 440, 0x7FB3E8, P_NORMAL },
    { 80, 55, 470, 110, 65, 500, COL_CHECK, P_CHECK },      // checkpoint
    { 60, 65, 515, 75, 75, 530, 0xE89A7F, P_NORMAL },       // pillars
    { 35, 75, 545, 50, 85, 560, 0xB79AE8, P_NORMAL },
    { 10, 85, 575, 25, 95, 590, 0x7FE8C9, P_NORMAL },
    { -40, 95, 610, 10, 105, 660, COL_GOAL, P_GOAL },       // the goal
};
#define N_PLATS (int)(sizeof course / sizeof course[0])

static const int16_t star_at[N_STARS][3] = {       // tenths of a unit
    { 35, 25, 115 }, { 0, 31, 250 }, { 35, 49, 335 }, { 42, 99, 552 },
    { 115, 69, 425 },
};

static struct console *hop_con;         // our window (outlives the reset)

static struct {
    uint8_t open;
    uint32_t bx, by;                    // where the window body is
    int32_t x, y, z;                    // the player's centre
    int32_t vy;                         // 1/4096 units per step
    int yaw;                            // camera + movement direction
    int ground, coyote, jump_held;
    int32_t spawn_x, spawn_y, spawn_z;
    uint8_t got[N_STARS];
    int stars, falls, won;
    uint32_t steps, won_steps, best;
    uint64_t last_ms;
    int drag, drag_x;
    int spin;
    char banner[48];
    uint32_t banner_until;
} G;

static int32_t T(int v) { return (int32_t)v * U / 10; }    // tenths -> fixed

// --- collision ------------------------------------------------------------------

static int overlaps(int i)
{
    const struct plat *p = &course[i];
    return G.x + HALF_W > T(p->x0) && G.x - HALF_W < T(p->x1) &&
           G.y + HALF_H > T(p->y0) && G.y - HALF_H < T(p->y1) &&
           G.z + HALF_W > T(p->z0) && G.z - HALF_W < T(p->z1);
}

static void move_axis(int axis, int32_t d)
{
    if (!d)
        return;
    int32_t *v = axis == 0 ? &G.x : axis == 1 ? &G.y : &G.z;
    int32_t half = axis == 1 ? HALF_H : HALF_W;
    *v += d;
    for (int i = 0; i < N_PLATS; i++) {
        if (!overlaps(i))
            continue;
        const struct plat *p = &course[i];
        int32_t lo = axis == 0 ? T(p->x0) : axis == 1 ? T(p->y0) : T(p->z0);
        int32_t hi = axis == 0 ? T(p->x1) : axis == 1 ? T(p->y1) : T(p->z1);
        if (d > 0)
            *v = lo - half;
        else
            *v = hi + half;
        if (axis == 1) {
            if (d < 0) {                 // landed on top
                G.ground = 1;
                G.coyote = COYOTE;
                if (p->kind == P_CHECK && G.spawn_z != T(485)) {
                    G.spawn_x = T(95); G.spawn_y = T(65) + HALF_H; G.spawn_z = T(485);
                    G.banner_until = G.steps + 120;
                    const char *m = "Checkpoint!";
                    int k = 0;
                    for (; m[k]; k++) G.banner[k] = m[k];
                    G.banner[k] = 0;
                }
                if (p->kind == P_GOAL && !G.won) {
                    G.won = 1;
                    G.won_steps = G.steps;
                    if (!G.best || G.steps < G.best) {
                        G.best = G.steps;
                        char v[12];
                        int n = 0;
                        uint32_t s = G.best;
                        char d2[12];
                        int dn = 0;
                        do { d2[dn++] = (char)('0' + s % 10); s /= 10; } while (s);
                        while (dn) v[n++] = d2[--dn];
                        v[n] = 0;
                        settings_set("hop3d_best", v);
                    }
                }
            }
            G.vy = 0;
        }
    }
}

static void respawn(void)
{
    G.x = G.spawn_x;
    G.y = G.spawn_y;
    G.z = G.spawn_z;
    G.vy = 0;
}

static void restart(void)
{
    G.spawn_x = 0;
    G.spawn_y = HALF_H + 1;
    G.spawn_z = 0;
    respawn();
    G.yaw = 0;
    G.stars = 0;
    G.falls = 0;
    G.won = 0;
    G.steps = 0;
    G.won_steps = 0;
    G.banner_until = 0;
    for (int i = 0; i < N_STARS; i++)
        G.got[i] = 0;
}

static void step(void)
{
    G.steps++;
    G.spin = (G.spin + 6) & (R3D_TURN - 1);
    if (G.won)
        return;
    // turn
    if (kb_held(SC_Q) || kb_held(SC_LEFT))  G.yaw -= TURN;
    if (kb_held(SC_E) || kb_held(SC_RIGHT)) G.yaw += TURN;
    G.yaw &= R3D_TURN - 1;
    // run, relative to where the camera looks
    int fwd = (kb_held(SC_W) || kb_held(SC_UP)) - (kb_held(SC_S) || kb_held(SC_DOWN));
    int side = kb_held(SC_D) - kb_held(SC_A);
    int s = r3d_sin(G.yaw), c = r3d_cos(G.yaw);
    int32_t dx = (int32_t)(((int64_t)fwd * s + (int64_t)side * c) * RUN >> 14);
    int32_t dz = (int32_t)(((int64_t)fwd * c - (int64_t)side * s) * RUN >> 14);
    if (fwd && side) { dx = dx * 7 / 10; dz = dz * 7 / 10; }
    move_axis(0, dx);
    move_axis(2, dz);
    // jump (held space doesn't bunny-hop: one press, one jump)
    int space = kb_held(SC_SPACE);
    if (space && !G.jump_held && G.coyote > 0) {
        G.vy = JUMP_V;
        G.coyote = 0;
    }
    G.jump_held = space;
    // fall
    G.vy -= GRAVITY;
    if (G.vy < -MAX_FALL) G.vy = -MAX_FALL;
    G.ground = 0;
    move_axis(1, G.vy / 16);
    if (!G.ground && G.coyote > 0)
        G.coyote--;
    if (G.y < DEATH_Y) {
        G.falls++;
        respawn();
    }
    // stars
    for (int i = 0; i < N_STARS; i++) {
        if (G.got[i])
            continue;
        int32_t ddx = G.x - T(star_at[i][0]), ddy = G.y - T(star_at[i][1]),
                ddz = G.z - T(star_at[i][2]);
        if (ddx < U / 2 && ddx > -U / 2 && ddy < U * 6 / 10 && ddy > -U * 6 / 10 &&
            ddz < U / 2 && ddz > -U / 2) {
            G.got[i] = 1;
            G.stars++;
        }
    }
}

// --- drawing --------------------------------------------------------------------

static void num(char *out, int *k, uint32_t v)
{
    char d[12];
    int n = 0;
    do { d[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) out[(*k)++] = d[--n];
}

static void time_str(uint32_t steps, char *out, int *k)
{
    uint32_t ms = steps * STEP_MS;
    num(out, k, ms / 60000);
    out[(*k)++] = ':';
    uint32_t s = ms / 1000 % 60;
    out[(*k)++] = (char)('0' + s / 10);
    out[(*k)++] = (char)('0' + s % 10);
    out[(*k)++] = '.';
    out[(*k)++] = (char)('0' + ms / 100 % 10);
}

static void text_shadow(uint32_t x, uint32_t y, const char *s, int scale)
{
    if (scale == 1) {
        gfx_text_fg(x + 1, y + 1, s, 0x1C2433);
        gfx_text_fg(x, y, s, 0xFFFFFF);
    } else {
        gfx_text_scaled(x + 2, y + 2, s, 0x1C2433, scale, 0);
        gfx_text_scaled(x, y, s, 0xFFFFFF, scale, 0);
    }
}

static void draw(void)
{
    uint32_t w, h;
    if (!hop_con || !wm_body(hop_con, &G.bx, &G.by, &w, &h))
        return;                          // minimised: nothing to show
    // the camera trails behind and above the player
    struct r3d_cam cam;
    int s = r3d_sin(G.yaw), c = r3d_cos(G.yaw);
    cam.x = G.x - (int32_t)((int64_t)CAM_BACK * s >> 14);
    cam.z = G.z - (int32_t)((int64_t)CAM_BACK * c >> 14);
    cam.y = G.y + CAM_UP;
    cam.yaw = G.yaw;
    cam.pitch = CAM_PITCH;
    r3d_begin(&cam);

    int32_t shadow_y = -100000;
    for (int i = 0; i < N_PLATS; i++) {
        const struct plat *p = &course[i];
        int32_t x0 = T(p->x0), x1 = T(p->x1), y0 = T(p->y0), y1 = T(p->y1),
                z0 = T(p->z0), z1 = T(p->z1);
        r3d_box((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2, (x1 - x0) / 2,
                (y1 - y0) / 2, (z1 - z0) / 2, 0, p->col);
        // the highest platform right under the player gets the shadow
        if (G.x > x0 && G.x < x1 && G.z > z0 && G.z < z1 && y1 <= G.y &&
            y1 > shadow_y)
            shadow_y = y1;
    }
    // the goal's flag
    r3d_box(T(-15), T(130), T(635), U / 14, T(25), U / 14, 0, COL_POLE);
    r3d_box(T(-15) + T(5), T(147), T(635), T(5), T(7), U / 20, 0, COL_FLAG);
    for (int i = 0; i < N_STARS; i++)
        if (!G.got[i])
            r3d_box(T(star_at[i][0]), T(star_at[i][1]), T(star_at[i][2]),
                    U / 5, U / 5, U / 5, G.spin + i * 100, COL_STAR);
    if (shadow_y > -100000)
        r3d_shadow(G.x, shadow_y, G.z, HALF_W + U / 10);
    r3d_box(G.x, G.y, G.z, HALF_W, HALF_H, HALF_W, G.yaw, COL_PLAYER);

    gfx_blit2x((int32_t)G.bx, (int32_t)G.by, r3d_pixels(), R3D_W, R3D_H);

    // HUD
    char line[80];
    int k = 0;
    const char *a = "Stars ";
    for (int i = 0; a[i]; i++) line[k++] = a[i];
    num(line, &k, (uint32_t)G.stars);
    line[k++] = '/';
    num(line, &k, N_STARS);
    a = "    Time ";
    for (int i = 0; a[i]; i++) line[k++] = a[i];
    time_str(G.won ? G.won_steps : G.steps, line, &k);
    if (G.falls) {
        a = "    Falls ";
        for (int i = 0; a[i]; i++) line[k++] = a[i];
        num(line, &k, (uint32_t)G.falls);
    }
    if (G.best) {
        a = "    Best ";
        for (int i = 0; a[i]; i++) line[k++] = a[i];
        time_str(G.best, line, &k);
    }
    line[k] = 0;
    text_shadow(G.bx + 14, G.by + 12, line, 1);
    if (G.steps < 400 && !G.won)
        text_shadow(G.bx + 14, G.by + HOP3D_H - 28,
                    "W A S D move   Q E or drag to turn   Space jump   R restart", 1);
    if (G.banner_until > G.steps)
        text_shadow(G.bx + (HOP3D_W - 11 * 24) / 2, G.by + 70, G.banner, 3);
    if (G.won) {
        gfx_fill_rect_blend(G.bx + 200, G.by + 170, 400, 150, 0x1C2433, 150);
        text_shadow(G.bx + 400 - 11 * 16 / 2 * 2 / 2 - 80, G.by + 196, "You made it!", 2);
        char t[48];
        int n = 0;
        a = "Time ";
        for (int i = 0; a[i]; i++) t[n++] = a[i];
        time_str(G.won_steps, t, &n);
        a = "   Stars ";
        for (int i = 0; a[i]; i++) t[n++] = a[i];
        num(t, &n, (uint32_t)G.stars);
        t[n++] = '/';
        num(t, &n, N_STARS);
        t[n] = 0;
        text_shadow(G.bx + 400 - (uint32_t)n * 4, G.by + 246, t, 1);
        text_shadow(G.bx + 400 - 21 * 4, G.by + 280, "Press R to play again", 1);
    }
}

// --- the app ------------------------------------------------------------------------

void hop3d_open(struct console *con)
{
    hop_con = con;
    for (uint32_t i = 0; i < sizeof G; i++)
        ((uint8_t *)&G)[i] = 0;
    G.open = 1;
    char v[12];
    if (settings_get("hop3d_best", v, sizeof v) == 0)
        for (int i = 0; v[i] >= '0' && v[i] <= '9'; i++)
            G.best = G.best * 10 + (uint32_t)(v[i] - '0');
    restart();
    G.last_ms = timer_uptime_ms();
}

void hop3d_close(void)
{
    G.open = 0;
    hop_con = 0;
}

void hop3d_repaint(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    (void)x; (void)y; (void)w; (void)h;
    draw();
}

void hop3d_input(char c)
{
    if (c == 'r' || c == 'R')
        restart();
}

void hop3d_pointer(int mx, int my, int left)
{
    (void)my;
    if (left && !G.drag) {
        G.drag = 1;
        G.drag_x = mx;
    } else if (left) {
        G.yaw = (G.yaw + (mx - G.drag_x) * 3) & (R3D_TURN - 1);
        G.drag_x = mx;
    } else
        G.drag = 0;
}

void hop3d_tick(void)
{
    if (!G.open)
        return;
    uint64_t now = timer_uptime_ms();
    int n = 0;
    while (now - G.last_ms >= STEP_MS && n < 8) {   // catch up, but not forever
        step();
        G.last_ms += STEP_MS;
        n++;
    }
    if (now - G.last_ms > 200)
        G.last_ms = now;                 // after a long stall: don't fast-forward
    if (n)
        draw();
}
