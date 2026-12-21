// SPDX-License-Identifier: GPL-3.0-only
// Stripped Apple 26A434 / 26B123 Liquid Glass math (derived 1:1 from
// SaMaili/liquid-glass-renderer material/recipe.rs, material/spec.rs,
// material/color.rs, and controls.rs) lowered to branchless SIMD assembly.
#ifndef PEAR_GLASS_MATH_H
#define PEAR_GLASS_MATH_H
#include <stdint.h>

enum pear_glass_role {
    PEAR_ROLE_DOCK = 0,
    PEAR_ROLE_REGULAR = 1,
    PEAR_ROLE_CLEAR = 2,
    PEAR_ROLE_POPOVER = 3,
    PEAR_ROLE_APP_ICONS = 4,
    PEAR_ROLE_COUNT = 5
};

struct pear_glass_26a434 {
    float inner_height;   // BoundedDistance(norm_ih, [0, 20])
    float inner_amount;   // BoundedDistance(norm_ia, [-60, +inf])
    float outer_height;   // BoundedDistance(norm_oh, [16,+inf] if regular else unbounded)
    float outer_amount;   // BoundedDistance(norm_oa, [16,+inf] if regular else unbounded)
    float outer_opacity;  // 0.6 Regular/Popover, 0.2 Dock, 0.0 Clear/AppIcons
    float shadow_opacity; // ClampedLinear([64,160] -> [0.04, dark?0.6:0.4]) Regular else 0
    float shadow_radius;  // ClampedLinear([64,160] -> [4, 24]) Regular else 24
    float bleed_opacity;  // ClampedLinear([64,160] -> [0, dark?0.8:0.5]) Regular else 0
};
_Static_assert(sizeof(struct pear_glass_26a434) == 32, "26A434 SIMD struct layout");

// Exact 26A434/26B123 CASDFKeyFillHighlightEffect payload (recipe.rs:14-76).
// 96 bytes, 16-byte aligned: 3x4 YCC (+ DodgeFill) matrix, ctrl, and 2 lobes.
struct pear_glass_kf {
    float m0[4];    // [m00, m01, m02, m04] highlight matrix row 0
    float m1[4];    // [m10, m11, m12, m14] highlight matrix row 1
    float m2[4];    // [m20, m21, m22, m24] highlight matrix row 2
    float ctrl[4];  // [keyDir.x, keyDir.y, clampMax, opacity]
    float lobe0[4]; // [sharpHeight, cos(80 deg), 1/0.5 - 2, curvature (0.75)]
    float lobe1[4]; // [diffuseHeight, cos(52 deg), 1/0.075 - 2, inset (0.0)]
};
_Static_assert(sizeof(struct pear_glass_kf) == 96, "KeyFillHighlight SIMD struct layout");

// Branchless 4-wide SIMD resolver matching SdrRecipe + MaterialSpec::resolve()
// with zero Rust std/Result/panic overhead.
void pear_glass_resolve_26a434(struct pear_glass_26a434 *out, unsigned role,
                               float min_dim, unsigned dark);

// Vectorized 4-wide 26A434 circular-arc convex dome profile:
// out[i] = 1 - sqrt(clamp((2 - t) * t, 0, 1)), t = clamp(d[i] / max(bevel, 1e-4), 0, 1).
void pear_glass_dome_profile4(float out[4], const float d[4], float bevel);

// Branchless SIMD table lookup for bit-exact KeyFillHighlight::for_recipe(role, dark).
void pear_glass_key_fill_26a434(struct pear_glass_kf *out, unsigned role, unsigned dark);

// Branchless 4-wide SIMD evaluation of sdf_diffuse_kf_highlight (controls.rs:2841-2871).
// Evaluates 4 pixels simultaneously (d_in[4], dot_k[4]) with aa_w = 1/scale.
void pear_glass_kf_alpha4(float out_alpha[4], const float d_in[4], const float dot_k[4],
                          float aa_w, const struct pear_glass_kf *kf);

// Branchless SIMD evaluation of backdrop_aware_vibrant_color_matrix_sover (controls.rs:2877-2892).
// Transforms linear rgb[0..2] by kf->m0..m2, clamps [-0.75, clampMax], blends by alpha in-place.
void pear_glass_kf_blend1(float rgb[4], float alpha, const struct pear_glass_kf *kf);

// Hand-written SIMD (x86-64 SSE2 / AArch64 NEON) live overlay refraction kernels:
// 1. Scan [w x h] RGBA region (stride in pixels); returns 1 if any pixel differs from base[0], else 0.
int pear_overlay_has_variation(const uint32_t *base, uint32_t stride, uint32_t w, uint32_t h);
// 2. 2x2 RGBA premultiplied box downsample using hardware pavgb / urhadd.
void pear_overlay_downsample2x(const uint32_t *src, uint32_t src_stride,
                               uint32_t *dst, uint32_t dw, uint32_t dh);
// 3. Sliding-window 4-channel u16 SIMD horizontal box blur (recip_q16 = round(65536 / (2*r + 1))).
void pear_overlay_blur_row_h(const uint32_t *src, uint32_t *dst,
                             uint32_t w, uint32_t r, uint32_t recip_q16);

#endif
