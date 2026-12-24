// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "pear.h"

// A small amount of headroom keeps the same mapping during interactive
// resize. Release it on a large shrink. Do not move guarded allocations
// or Vulkan mappings with mremap.
enum { GLASS_SLACK = 2u << 20 };
static inline size_t glass_capacity(size_t bytes) {
    size_t block = bytes < 4 * GLASS_SLACK ? 64u << 10 : GLASS_SLACK;
    return (bytes + block - 1) & ~(block - 1);
}

struct glass_optics {
    float refraction;  // optical bend multiplier (1.0 = Apple 26A434 baseline)
    float dispersion;  // spectral aberration (<0 = preset default, >=0 = 0..1)
    float specular;    // dual-lobe specular rim gain (1.0 = baseline)
    float fresnel;     // grazing Fresnel meniscus & edge bleed gain (1.0 = baseline)
    float key_x;       // key light unit vector X (cos angle)
    float key_y;       // key light unit vector Y (sin angle)
    float saturation;  // adaptive refracted chroma vibrancy (1.0 = baseline)
    float outer_catch; // outer rim catch refraction (<0 = preset default, >=0 = 0..1)
    float shadow;      // 3D outer squircle drop shadow strength (0..1)
    float caustic;     // 3D thick-glass inner bevel caustic & glass wall (0..1)
    float rim_width;   // specular rim thickness multiplier (1.0 = baseline)
    float magnify;     // convex dome lens magnification (0..0.14)
    // Exact 26A434/26B123 CASDFKeyFillHighlightEffect (YCC + DodgeFill matrix & 2 lobes).
    float kf_m0[4];    // highlight matrix row 0 [m00, m01, m02, m04]
    float kf_m1[4];    // highlight matrix row 1 [m10, m11, m12, m14]
    float kf_m2[4];    // highlight matrix row 2 [m20, m21, m22, m24]
    float kf_lobe0[4]; // sharp lobe [height, cos(80 deg), 1/0.5 - 2, curvature]
    float kf_lobe1[4]; // diffuse lobe [height, cos(52 deg), 1/0.075 - 2, inset]
};
_Static_assert(sizeof(struct glass_optics) == 128, "glass_optics SPIR-V layout");

// Both compositors use exactly the same push constants.
struct glass_material {
    float softness, dock_softness, strength, look, spread, scale;
};
static inline struct glass_material glass_material(unsigned look, unsigned diffusion, unsigned intensity,
                                                   unsigned scale) {
    struct glass_material m;
    // LiquidGlass.Render mixes a softened field with the original at each
    // pixel. Regular uses a clearer recipe for the low, wide player dock.
    float d = (diffusion > 100 ? 100 : diffusion) * .01f;
    if (look > 6) look = 2;
    m.look = (float)look;
    m.strength = look ? (intensity > 100 ? 100 : intensity) * .01f : 0.f;
    m.scale = (float)(scale < 1 ? 1 : scale > 8 ? 8 : scale);
    switch (look) {
    case 1:
        m.softness = .65f + .35f * d;
        break;
    case 3:
        m.softness = .72f * d;
        break;
    case 4:
        m.softness = .80f + .20f * d;
        break;
    case 5:
        m.softness = .88f * d;
        break;
    case 6:
        m.softness = .03f + .52f * d;
        break;
    default:
        m.softness = .50f + .50f * d;
        break;
    }
    m.dock_softness = look == 2 ? .82f * d : m.softness;
    // Preserve the four half-pixel reduction taps at every setting to
    // suppress checkerboard aliasing. Vary only the reconstruction taps.
    float spread = .75f + 1.05f * d + .3f * (m.scale - 1.f);
    if (spread > 2.f) spread = 2.f;
    m.spread = spread;
    return m;
}
