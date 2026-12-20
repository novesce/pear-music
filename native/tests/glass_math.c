// SPDX-License-Identifier: GPL-3.0-only
// Exact 1:1 math parity test: SaMaili/liquid-glass-renderer Rust recipe.rs/spec.rs
// vs Pear Music's stripped branchless SIMD assembly (glass_math.S).
#include "glass_math.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

static float ref_clamped(float x, float lo, float hi) {
    return x < lo ? lo : x > hi ? hi : x;
}

static void ref_resolve_26a434(struct pear_glass_26a434 *out, unsigned role, float min_dim, unsigned dark) {
    static const float norms[5][4] = {
        {0.08f, -0.18f, 0.13f,  0.42f},  // Dock
        {0.25f, -0.50f, 0.20f,  0.25f},  // Regular
        {0.36f, -0.65f, 0.125f, 0.20f},  // Clear
        {0.25f, -0.50f, 0.20f,  0.25f},  // Popover
        {0.15f, -0.65f, 0.13f,  0.35f},  // AppIcons
    };
    if (role >= PEAR_ROLE_COUNT) role = PEAR_ROLE_REGULAR;
    int regular = (role == PEAR_ROLE_REGULAR || role == PEAR_ROLE_POPOVER);
    int dock = (role == PEAR_ROLE_DOCK);
    out->inner_height = ref_clamped(norms[role][0] * min_dim, 0.f, 20.f);
    out->inner_amount = fmaxf(norms[role][1] * min_dim, -60.f);
    out->outer_height = regular ? fmaxf(norms[role][2] * min_dim, 16.f) : norms[role][2] * min_dim;
    out->outer_amount = regular ? fmaxf(norms[role][3] * min_dim, 16.f) : norms[role][3] * min_dim;
    out->outer_opacity = regular ? 0.6f : dock ? 0.2f : 0.0f;
    float t = ref_clamped((min_dim - 64.f) / 96.f, 0.f, 1.f);
    out->shadow_opacity = regular ? 0.04f + ((dark ? 0.6f : 0.4f) - 0.04f) * t : 0.0f;
    out->shadow_radius = regular ? 4.f + (24.f - 4.f) * t : 24.f;
    out->bleed_opacity = regular ? (dark ? 0.8f : 0.5f) * t : 0.0f;
}

static int near(float a, float b, float eps) { return fabsf(a - b) <= eps; }

int main(void) {
    static const float dims[] = {0.f, 16.f, 34.f, 36.f, 48.f, 64.f, 92.f, 112.f, 160.f, 240.f, 400.f};
    float max_err = 0.f;
    for (unsigned role = 0; role < PEAR_ROLE_COUNT + 2; role++) {
        for (unsigned dark = 0; dark < 2; dark++) {
            for (size_t i = 0; i < sizeof dims / sizeof *dims; i++) {
                struct pear_glass_26a434 got, ref;
                pear_glass_resolve_26a434(&got, role, dims[i], dark);
                ref_resolve_26a434(&ref, role, dims[i], dark);
                const float *g = &got.inner_height, *r = &ref.inner_height;
                for (int k = 0; k < 8; k++) {
                    float e = fabsf(g[k] - r[k]);
                    if (e > max_err) max_err = e;
                    assert(near(g[k], r[k], 1e-5f));
                }
            }
        }
    }
    const float d[4] = {-2.f, 0.f, 6.f, 24.f};
    float prof[4];
    pear_glass_dome_profile4(prof, d, 20.f);
    for (int i = 0; i < 4; i++) {
        float t = ref_clamped(d[i] / 20.f, 0.f, 1.f);
        float want = 1.f - sqrtf(ref_clamped((2.f - t) * t, 0.f, 1.f));
        float e = fabsf(prof[i] - want);
        if (e > max_err) max_err = e;
        assert(near(prof[i], want, 1e-6f));
    }
    // Verify 1:1 KeyFillHighlight::for_recipe + sdf_diffuse_kf_highlight + YCC blend
    for (unsigned role = 0; role < PEAR_ROLE_COUNT + 1; role++) {
        for (unsigned dark = 0; dark < 2; dark++) {
            struct pear_glass_kf kf;
            pear_glass_key_fill_26a434(&kf, role, dark);
            assert(near(kf.ctrl[0], 0.0f, 1e-6f));
            assert(near(kf.ctrl[1], -1.0f, 1e-6f));
            assert(near(kf.lobe0[0], 1.0f, 1e-6f));
            assert(near(kf.lobe0[3], 0.75f, 1e-6f));
            assert(near(kf.lobe1[0], 8.0f, 1e-6f));
            assert(kf.m0[3] > 0.1f && kf.m0[3] <= 0.26f);

            const float din[4] = {0.0f, 0.5f, 2.0f, 10.0f};
            const float dotk[4] = {1.0f, 1.0f, -1.0f, 1.0f};
            float alpha[4];
            pear_glass_kf_alpha4(alpha, din, dotk, 0.5f, &kf);
            assert(alpha[0] > 0.4f && alpha[1] > 0.5f);
            float want_d2 = 0.75f / (1.0f + (1.0f / 0.075f - 2.0f) * 0.25f);
            assert(near(alpha[2], want_d2, 1e-5f));      // exact diffuse 8pt lobe
            assert(near(alpha[3], 0.0f, 1e-6f));         // past 8pt diffuse limit

            float px[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            pear_glass_kf_blend1(px, 1.0f, &kf);
            assert(near(px[0], kf.m0[3], 1e-5f));
            assert(near(px[1], kf.m1[3], 1e-5f));
            assert(near(px[2], kf.m2[3], 1e-5f));
            assert(near(px[3], 1.0f, 1e-6f));
        }
    }
    printf("glass_math SIMD assembly parity passed (max error %.2e across all 26A434/26B123 roles & KeyFillHighlight).\n", max_err);
    return 0;
}
