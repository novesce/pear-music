// SPDX-License-Identifier: GPL-3.0-only
#include "pear.h"
#include "glass_math.h"
#include <math.h>
#if !defined(__x86_64__) && !defined(__aarch64__)
void pear_pack_push(struct push *out, const struct push *in) {
    *out = *in;
}
void pear_pack_lens(struct lens *out, const float r[4], const float m[4]) {
    *out = (struct lens){
        r[0] + r[2] * .5f, r[1] + r[3] * .5f, r[2] * .5f, r[3] * .5f, m[0], m[1], m[2], m[3]};
}
void pear_expand(int32_t out[4], const int32_t r[4], int radius) {
    for (int i = 0; i < 4; i++)
        out[i] = r[i] + (i < 2 ? -radius : radius);
}
void pear_glass_resolve_26a434(struct pear_glass_26a434 *out, unsigned role,
                               float min_dim, unsigned dark) {
    static const float norms[5][4] = {
        {0.08f, -0.18f, 0.13f,  0.42f},
        {0.25f, -0.50f, 0.20f,  0.25f},
        {0.36f, -0.65f, 0.125f, 0.20f},
        {0.25f, -0.50f, 0.20f,  0.25f},
        {0.15f, -0.65f, 0.13f,  0.35f},
    };
    if (role >= PEAR_ROLE_COUNT) role = PEAR_ROLE_REGULAR;
    int regular = (role == PEAR_ROLE_REGULAR || role == PEAR_ROLE_POPOVER);
    int dock = (role == PEAR_ROLE_DOCK);
    float ih = norms[role][0] * min_dim;
    out->inner_height = ih < 0.f ? 0.f : ih > 20.f ? 20.f : ih;
    float ia = norms[role][1] * min_dim;
    out->inner_amount = ia < -60.f ? -60.f : ia;
    float oh = norms[role][2] * min_dim;
    out->outer_height = regular && oh < 16.f ? 16.f : oh;
    float oa = norms[role][3] * min_dim;
    out->outer_amount = regular && oa < 16.f ? 16.f : oa;
    out->outer_opacity = regular ? 0.6f : dock ? 0.2f : 0.0f;
    float t = (min_dim - 64.f) * (1.f / 96.f);
    t = t < 0.f ? 0.f : t > 1.f ? 1.f : t;
    out->shadow_opacity = regular ? 0.04f + ((dark ? 0.6f : 0.4f) - 0.04f) * t : 0.0f;
    out->shadow_radius = regular ? 4.f + 20.f * t : 24.f;
    out->bleed_opacity = regular ? (dark ? 0.8f : 0.5f) * t : 0.0f;
}
void pear_glass_dome_profile4(float out[4], const float d[4], float bevel) {
    float b = bevel > 0.0001f ? bevel : 0.0001f;
    for (int i = 0; i < 4; i++) {
        float t = d[i] / b;
        t = t < 0.f ? 0.f : t > 1.f ? 1.f : t;
        float p = (2.f - t) * t;
        float s = sqrtf(p > 0.f ? p : 0.f);
        out[i] = 1.f - (s > 1.f ? 1.f : s);
    }
}
#endif
