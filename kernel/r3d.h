#ifndef VXOS_R3D_H
#define VXOS_R3D_H

#include <stdint.h>

// r3d: VXOS's software 3D renderer. Whole-number maths only (the kernel
// has no floating point): positions are fixed point, 256 = one unit;
// angles go 0..1023 for a full turn. Draws boxes (axis-aligned or spun
// around their upright axis) into its own picture with a depth buffer,
// light from above, and fog that fades far things into the sky.

#define R3D_W   400
#define R3D_H   260
#define R3D_ONE 256                     // one world unit
#define R3D_TURN 1024                   // angle units per full turn

struct r3d_cam {
    int32_t x, y, z;                    // where the eye is
    int yaw;                            // 0 = looking along +z
    int pitch;                          // > 0 = looking down
};

int  r3d_sin(int a);                    // * 16384
int  r3d_cos(int a);
void r3d_begin(const struct r3d_cam *cam);
// a box: centre, half sizes, spin around the up axis, colour
void r3d_box(int32_t cx, int32_t cy, int32_t cz, int32_t hx, int32_t hy,
             int32_t hz, int yaw, uint32_t rgb);
// a dark disc-ish square lying flat at height y (shadows)
void r3d_shadow(int32_t cx, int32_t y, int32_t cz, int32_t half);
const uint32_t *r3d_pixels(void);
int  r3d_project(int32_t x, int32_t y, int32_t z, int *sx, int *sy); // 1 = on screen

#endif
