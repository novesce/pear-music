// SPDX-License-Identifier: GPL-3.0-only
// Stripped Apple 26A434 Liquid Glass math (derived from SaMaili/liquid-glass-renderer
// material/recipe.rs & material/spec.rs) lowered to branchless SIMD assembly.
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

// Branchless 4-wide SIMD resolver matching SdrRecipe + MaterialSpec::resolve()
// with zero Rust std/Result/panic overhead.
void pear_glass_resolve_26a434(struct pear_glass_26a434 *out, unsigned role,
                               float min_dim, unsigned dark);

// Vectorized 4-wide 26A434 circular-arc convex dome profile:
// out[i] = 1 - sqrt(clamp((2 - t) * t, 0, 1)), t = clamp(d[i] / max(bevel, 1e-4), 0, 1).
void pear_glass_dome_profile4(float out[4], const float d[4], float bevel);

#endif
