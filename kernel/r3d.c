#include "r3d.h"

// The pipeline, per box face: 4 corners -> camera space (move, turn, tilt)
// -> clip against the near plane -> project -> fill triangles with edge
// functions, keeping the nearest surface per pixel (1/z in a depth buffer).
// Faces pointing away from the eye are skipped before any of that.

#define FOCAL     250                   // pixels: the lens (about 77 degrees wide)
#define NEAR      24                    // closest surface drawn (~0.1 units)
#define SUB       4                     // subpixel bits for edges
#define FOG_NEAR  (14 * R3D_ONE)
#define FOG_FAR   (60 * R3D_ONE)
#define SKY_TOP   0x4A8FE0
#define SKY_MID   0xA9D3F5
#define SKY_LOW   0xE3F1FC

static uint32_t pix[R3D_W * R3D_H];
static uint32_t zbuf[R3D_W * R3D_H];
static struct r3d_cam C;
static int cy_s, sy_s, cp_s, sp_s;      // camera yaw / pitch, * 16384

// --- trig (Bhaskara's sine: within 0.2%, plenty for a game) ---------------

int r3d_sin(int a)
{
    a &= R3D_TURN - 1;
    int neg = a >= R3D_TURN / 2;
    if (neg)
        a -= R3D_TURN / 2;
    int64_t u = a;                      // 0..511 = 0..180 degrees
    int64_t p = u * (512 - u);
    int v = (int)(4 * p * 16384 / (327680 - p));
    return neg ? -v : v;
}

int r3d_cos(int a)
{
    return r3d_sin(a + R3D_TURN / 4);
}

// --- camera -----------------------------------------------------------------

static uint32_t mix(uint32_t a, uint32_t b, int t)   // t: 0..256
{
    uint32_t r = (((a >> 16) & 255) * (uint32_t)(256 - t) + ((b >> 16) & 255) * (uint32_t)t) >> 8;
    uint32_t g = (((a >> 8) & 255) * (uint32_t)(256 - t) + ((b >> 8) & 255) * (uint32_t)t) >> 8;
    uint32_t bl = ((a & 255) * (uint32_t)(256 - t) + (b & 255) * (uint32_t)t) >> 8;
    return (r << 16) | (g << 8) | bl;
}

void r3d_begin(const struct r3d_cam *cam)
{
    C = *cam;
    cy_s = r3d_cos(C.yaw);
    sy_s = r3d_sin(C.yaw);
    cp_s = r3d_cos(C.pitch);
    sp_s = r3d_sin(C.pitch);
    // the sky: a gradient around where the horizon sits for this tilt
    int horizon = R3D_H / 2 + (int)((int64_t)FOCAL * sp_s / (cp_s ? cp_s : 1));
    for (int y = 0; y < R3D_H; y++) {
        uint32_t c;
        int d = y - horizon;
        if (d < 0) {
            int t = 256 + d * 256 / (R3D_H / 2 + 40);
            if (t < 0) t = 0;
            c = mix(SKY_TOP, SKY_MID, t);
        } else {
            int t = d * 256 / 60;
            if (t > 256) t = 256;
            c = mix(SKY_MID, SKY_LOW, t);
        }
        uint32_t *row = pix + y * R3D_W;
        for (int x = 0; x < R3D_W; x++)
            row[x] = c;
    }
    for (int i = 0; i < R3D_W * R3D_H; i++)
        zbuf[i] = 0;
}

struct v3 { int32_t x, y, z; };

static struct v3 to_cam(int32_t x, int32_t y, int32_t z)
{
    int64_t dx = x - C.x, dy = y - C.y, dz = z - C.z;
    int64_t x1 = (dx * cy_s - dz * sy_s) >> 14;
    int64_t z1 = (dx * sy_s + dz * cy_s) >> 14;
    struct v3 r;
    r.x = (int32_t)x1;
    r.y = (int32_t)((dy * cp_s + z1 * sp_s) >> 14);
    r.z = (int32_t)((-dy * sp_s + z1 * cp_s) >> 14);
    return r;
}

int r3d_project(int32_t x, int32_t y, int32_t z, int *sx, int *sy)
{
    struct v3 v = to_cam(x, y, z);
    if (v.z < NEAR)
        return 0;
    *sx = R3D_W / 2 + (int)((int64_t)v.x * FOCAL / v.z);
    *sy = R3D_H / 2 - (int)((int64_t)v.y * FOCAL / v.z);
    return *sx >= 0 && *sx < R3D_W && *sy >= 0 && *sy < R3D_H;
}

// --- triangles ----------------------------------------------------------------

struct sv { int32_t x, y; uint32_t iz; };   // screen (subpixel) + 1/z

static int64_t edge(const struct sv *a, const struct sv *b, int32_t px, int32_t py)
{
    return (int64_t)(b->x - a->x) * (py - a->y) - (int64_t)(b->y - a->y) * (px - a->x);
}

static void tri(struct sv a, struct sv b, struct sv c, uint32_t col)
{
    int64_t area = edge(&a, &b, c.x, c.y);
    if (area == 0)
        return;
    if (area < 0) {                      // make every triangle the same way round
        struct sv t = b; b = c; c = t;
        area = -area;
    }
    int32_t minx = a.x, maxx = a.x, miny = a.y, maxy = a.y;
    if (b.x < minx) minx = b.x;
    if (c.x < minx) minx = c.x;
    if (b.x > maxx) maxx = b.x;
    if (c.x > maxx) maxx = c.x;
    if (b.y < miny) miny = b.y;
    if (c.y < miny) miny = c.y;
    if (b.y > maxy) maxy = b.y;
    if (c.y > maxy) maxy = c.y;
    int x0 = minx >> SUB, x1 = (maxx >> SUB) + 1;
    int y0 = miny >> SUB, y1 = (maxy >> SUB) + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > R3D_W) x1 = R3D_W;
    if (y1 > R3D_H) y1 = R3D_H;
    if (x0 >= x1 || y0 >= y1)
        return;
    const int32_t half = 1 << (SUB - 1);
    // edge values step by these per pixel
    int64_t a0x = -(int64_t)(c.y - b.y) << SUB, a1x = -(int64_t)(a.y - c.y) << SUB,
            a2x = -(int64_t)(b.y - a.y) << SUB;
    for (int y = y0; y < y1; y++) {
        int32_t py = (y << SUB) + half;
        int32_t px = (x0 << SUB) + half;
        int64_t w0 = edge(&b, &c, px, py);
        int64_t w1 = edge(&c, &a, px, py);
        int64_t w2 = edge(&a, &b, px, py);
        uint32_t *prow = pix + y * R3D_W;
        uint32_t *zrow = zbuf + y * R3D_W;
        for (int x = x0; x < x1; x++) {
            if ((w0 | w1 | w2) >= 0) {
                uint32_t iz = (uint32_t)(((int64_t)w0 * a.iz + (int64_t)w1 * b.iz +
                                          (int64_t)w2 * c.iz) / area);
                if (iz > zrow[x]) {
                    zrow[x] = iz;
                    prow[x] = col;
                }
            }
            w0 += a0x;
            w1 += a1x;
            w2 += a2x;
        }
    }
}

// a convex polygon in camera space: clip at the near plane, then fan it
static void poly(struct v3 *v, int n, uint32_t col)
{
    struct v3 o[8];
    int m = 0;
    for (int i = 0; i < n; i++) {
        struct v3 p = v[i], q = v[(i + 1) % n];
        int pin = p.z >= NEAR, qin = q.z >= NEAR;
        if (pin)
            o[m++] = p;
        if (pin != qin && m < 8) {       // the edge crosses the plane
            int64_t t = ((int64_t)(NEAR - p.z) << 16) / (q.z - p.z);
            struct v3 r;
            r.x = p.x + (int32_t)(((int64_t)(q.x - p.x) * t) >> 16);
            r.y = p.y + (int32_t)(((int64_t)(q.y - p.y) * t) >> 16);
            r.z = NEAR;
            o[m++] = r;
        }
    }
    if (m < 3)
        return;
    struct sv s[8];
    int64_t zsum = 0;
    for (int i = 0; i < m; i++) {
        s[i].x = (R3D_W / 2 << SUB) + (int32_t)(((int64_t)o[i].x * FOCAL << SUB) / o[i].z);
        s[i].y = (R3D_H / 2 << SUB) - (int32_t)(((int64_t)o[i].y * FOCAL << SUB) / o[i].z);
        s[i].iz = (uint32_t)(((int64_t)1 << 30) / o[i].z);
        zsum += o[i].z;
    }
    // fog: far faces melt into the sky
    int32_t z = (int32_t)(zsum / m);
    if (z > FOG_NEAR) {
        int t = (int)((int64_t)(z - FOG_NEAR) * 256 / (FOG_FAR - FOG_NEAR));
        if (t > 230) t = 230;
        col = mix(col, SKY_MID, t);
    }
    for (int i = 1; i + 1 < m; i++)
        tri(s[0], s[i], s[i + 1], col);
}

static uint32_t shade(uint32_t rgb, int light)   // light: 0..256
{
    uint32_t r = ((rgb >> 16) & 255) * (uint32_t)light >> 8;
    uint32_t g = ((rgb >> 8) & 255) * (uint32_t)light >> 8;
    uint32_t b = (rgb & 255) * (uint32_t)light >> 8;
    return (r << 16) | (g << 8) | b;
}

void r3d_box(int32_t cx, int32_t cy, int32_t cz, int32_t hx, int32_t hy,
             int32_t hz, int yaw, uint32_t rgb)
{
    int c = r3d_cos(yaw), s = r3d_sin(yaw);
    // the 8 corners in the world, then in camera space
    struct v3 w[8], k[8];
    for (int i = 0; i < 8; i++) {
        int32_t lx = (i & 1) ? hx : -hx;
        int32_t ly = (i & 2) ? hy : -hy;
        int32_t lz = (i & 4) ? hz : -hz;
        w[i].x = cx + (int32_t)(((int64_t)lx * c + (int64_t)lz * s) >> 14);
        w[i].y = cy + ly;
        w[i].z = cz + (int32_t)((-(int64_t)lx * s + (int64_t)lz * c) >> 14);
        k[i] = to_cam(w[i].x, w[i].y, w[i].z);
    }
    // faces: corners, outward normal (local), light
    static const int F[6][4] = {
        { 2, 3, 7, 6 },                 // top    (+y)
        { 0, 4, 5, 1 },                 // bottom (-y)
        { 1, 5, 7, 3 },                 // +x
        { 0, 2, 6, 4 },                 // -x
        { 4, 6, 7, 5 },                 // +z
        { 0, 1, 3, 2 },                 // -z
    };
    static const int N[6][3] = {
        { 0, 1, 0 }, { 0, -1, 0 }, { 1, 0, 0 }, { -1, 0, 0 }, { 0, 0, 1 }, { 0, 0, -1 },
    };
    static const int LIGHT[6] = { 256, 120, 205, 165, 185, 150 };
    for (int f = 0; f < 6; f++) {
        // facing the eye? (normal . (eye - face centre) > 0)
        int32_t nx = (int32_t)(((int64_t)N[f][0] * c + (int64_t)N[f][2] * s));
        int32_t nz = (int32_t)((-(int64_t)N[f][0] * s + (int64_t)N[f][2] * c));
        int32_t ny = N[f][1] * 16384;
        int64_t fx = 0, fy = 0, fz = 0;
        for (int i = 0; i < 4; i++) {
            fx += w[F[f][i]].x; fy += w[F[f][i]].y; fz += w[F[f][i]].z;
        }
        fx /= 4; fy /= 4; fz /= 4;
        int64_t dot = (C.x - fx) * nx + (C.y - fy) * ny + (C.z - fz) * nz;
        if (dot <= 0)
            continue;
        struct v3 q[4];
        for (int i = 0; i < 4; i++)
            q[i] = k[F[f][i]];
        poly(q, 4, shade(rgb, LIGHT[f]));
    }
}

void r3d_shadow(int32_t cx, int32_t y, int32_t cz, int32_t half)
{
    if (C.y <= y)
        return;                          // seen from below: no shadow
    // an octagon: rounder than a square, still cheap
    struct v3 q[8];
    static const int ox[8] = { 2, 5, 5, 2, -2, -5, -5, -2 };
    static const int oz[8] = { 5, 2, -2, -5, -5, -2, 2, 5 };
    for (int i = 0; i < 8; i++)
        q[i] = to_cam(cx + half * ox[i] / 5, y + 3, cz + half * oz[i] / 5);
    poly(q, 8, 0x3C4A3A);
}

const uint32_t *r3d_pixels(void)
{
    return pix;
}
