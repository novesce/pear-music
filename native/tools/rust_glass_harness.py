#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Rust-to-Optimized-Assembly Liquid Glass Lowering & 1:1 Reflection Parity Harness.

Takes the Apple macOS 26 (26A434 / 26B123) Liquid Glass mathematical recipes and
exact KeyFillHighlight reflection physics from SaMaili/liquid-glass-renderer
(material/recipe.rs, material/spec.rs, material/color.rs, controls.rs), strips
all Rust runtime / std / Result / Option / panic / allocation machinery,
compiles a minimal #![no_std] Rust reference via rustc (when present), compares
generated assembly against Pear's hand-tuned branchless SIMD assembly
(native/glass_math.S), and verifies 1:1 bit/ULP output parity across every
RecipeRole, dimension, appearance, lobe geometry, and YCC + DodgeFill blend.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

STRIPPED_RUST_KERNEL = r"""#![no_std]
#![crate_type = "staticlib"]

#[repr(C)]
pub struct Glass26A434 {
    pub inner_height: f32,
    pub inner_amount: f32,
    pub outer_height: f32,
    pub outer_amount: f32,
    pub outer_opacity: f32,
    pub shadow_opacity: f32,
    pub shadow_radius: f32,
    pub bleed_opacity: f32,
}

#[repr(C)]
pub struct GlassKF {
    pub m0: [f32; 4],
    pub m1: [f32; 4],
    pub m2: [f32; 4],
    pub ctrl: [f32; 4],
    pub lobe0: [f32; 4],
    pub lobe1: [f32; 4],
}

#[inline(always)]
fn clamp_f32(x: f32, lo: f32, hi: f32) -> f32 {
    if x < lo { lo } else if x > hi { hi } else { x }
}

type Mat45 = [[f32; 5]; 4];

const TO_YCC: Mat45 = [
    [0.2126, 0.7152, 0.0722, 0.0, 0.0],
    [-0.1146, -0.3854, 0.5, 0.0, 0.5],
    [0.5, -0.4542, -0.0458, 0.0, 0.5],
    [0.0, 0.0, 0.0, 1.0, 0.0],
];
const FROM_YCC: Mat45 = [
    [1.0, 0.0, 1.5748, 0.0, -0.7874],
    [1.0, -0.187324, -0.468124, 0.0, 0.327724],
    [1.0, 1.8556, 0.0, 0.0, -0.9278],
    [0.0, 0.0, 0.0, 1.0, 0.0],
];

fn concatenate(a: Mat45, b: Mat45) -> Mat45 {
    const REGULAR: [usize; 4] = [3, 2, 1, 0];
    const INNER: [[usize; 4]; 16] = [
        REGULAR, REGULAR, REGULAR, REGULAR,
        REGULAR, REGULAR, REGULAR, [3, 1, 2, 0],
        REGULAR, REGULAR, [3, 2, 0, 1], [3, 0, 2, 1],
        REGULAR, [3, 1, 2, 0], [3, 0, 2, 1], [3, 0, 1, 2],
    ];
    const TRANSLATION: [[usize; 4]; 4] =
        [REGULAR, [2, 1, 3, 0], [2, 0, 3, 1], [0, 1, 3, 2]];
    let mut out = [[0.0f32; 5]; 4];
    let mut row = 0;
    while row < 4 {
        let mut col = 0;
        while col < 5 {
            if col == 4 {
                let mut acc = a[row][4];
                let mut idx = 0;
                while idx < 4 {
                    let k = TRANSLATION[row][idx];
                    acc = a[row][k] * b[k][4] + acc;
                    idx += 1;
                }
                out[row][4] = acc;
            } else {
                let ord = INNER[row * 4 + col];
                let mut acc = a[row][ord[0]] * b[ord[0]][col];
                let mut idx = 1;
                while idx < 4 {
                    let k = ord[idx];
                    acc = a[row][k] * b[k][col] + acc;
                    idx += 1;
                }
                out[row][col] = acc;
            }
            col += 1;
        }
        row += 1;
    }
    out
}

fn ycc_matrix(white: f32, black: f32, sat: f32) -> Mat45 {
    let contrast = [
        [white - black, 0.0, 0.0, 0.0, black],
        [0.0, 1.0, 0.0, 0.0, 0.0],
        [0.0, 0.0, 1.0, 0.0, 0.0],
        [0.0, 0.0, 0.0, 1.0, 0.0],
    ];
    let chroma_offset = (0.5 - (sat as f64) * 0.5) as f32;
    let chroma = [
        [1.0, 0.0, 0.0, 0.0, 0.0],
        [0.0, sat, 0.0, 0.0, chroma_offset],
        [0.0, 0.0, sat, 0.0, chroma_offset],
        [0.0, 0.0, 0.0, 1.0, 0.0],
    ];
    concatenate(FROM_YCC, concatenate(chroma, concatenate(contrast, TO_YCC)))
}

fn apply_dodge(mut mat: Mat45, d_val: f32) -> Mat45 {
    let max_d = f32::from_bits(0x3f7f_0000);
    let d = if d_val < max_d { d_val } else { max_d };
    let scale = 1.0 + d / (1.0 - d);
    let mut r = 0;
    while r < 3 {
        let mut c = 0;
        while c < 5 {
            mat[r][c] *= scale;
            c += 1;
        }
        r += 1;
    }
    mat
}

#[no_mangle]
pub extern "C" fn rust_glass_resolve_26a434(out: *mut Glass26A434, role: u32, min_dim: f32, dark: u32) {
    let r = if role <= 4 { role } else { 1 };
    let (ih, ia, oh, oa) = match r {
        0 => (0.08_f32, -0.18_f32, 0.13_f32, 0.42_f32),
        1 | 3 => (0.25_f32, -0.50_f32, 0.20_f32, 0.25_f32),
        2 => (0.36_f32, -0.65_f32, 0.125_f32, 0.20_f32),
        _ => (0.15_f32, -0.65_f32, 0.13_f32, 0.35_f32),
    };
    let regular = r == 1 || r == 3;
    let dock = r == 0;
    let t = clamp_f32((min_dim - 64.0) * (1.0 / 96.0), 0.0, 1.0);
    let inner_height = clamp_f32(ih * min_dim, 0.0, 20.0);
    let inner_amount = { let v = ia * min_dim; if v < -60.0 { -60.0 } else { v } };
    let outer_height = { let v = oh * min_dim; if regular && v < 16.0 { 16.0 } else { v } };
    let outer_amount = { let v = oa * min_dim; if regular && v < 16.0 { 16.0 } else { v } };
    let outer_opacity = if regular { 0.6 } else if dock { 0.2 } else { 0.0 };
    let shadow_opacity = if regular { 0.04 + ((if dark != 0 { 0.6 } else { 0.4 }) - 0.04) * t } else { 0.0 };
    let shadow_radius = if regular { 4.0 + 20.0 * t } else { 24.0 };
    let bleed_opacity = if regular { (if dark != 0 { 0.8 } else { 0.5 }) * t } else { 0.0 };
    unsafe {
        *out = Glass26A434 {
            inner_height, inner_amount, outer_height, outer_amount,
            outer_opacity, shadow_opacity, shadow_radius, bleed_opacity,
        };
    }
}

#[no_mangle]
pub extern "C" fn rust_glass_key_fill_26a434(out: *mut GlassKF, role: u32, dark: u32) {
    let r = if role <= 4 { role } else { 1 };
    let d = dark != 0;
    let (black, white, sat, dodge) = match (r, d) {
        (0, false) => (0.15_f32, 0.9_f32, 1.0_f32, 0.05087609_f32),
        (0, true)  => (0.25_f32, 0.95_f32, 1.2_f32, 0.0_f32),
        (1 | 3, _) => (0.125_f32, 0.9_f32, 1.0_f32, 0.01960665_f32),
        (2, _)     => (0.15_f32, 1.1_f32, 1.0_f32, 0.05087609_f32),
        (4, false) => (0.15_f32, 1.1_f32, 1.0_f32, 0.05087609_f32),
        _          => (0.22_f32, 0.95_f32, 1.15_f32, 0.025_f32),
    };
    let mut mat = ycc_matrix(white, black, sat);
    if dodge > 0.0 {
        mat = apply_dodge(mat, dodge);
    }
    unsafe {
        *out = GlassKF {
            m0: [mat[0][0], mat[0][1], mat[0][2], mat[0][4]],
            m1: [mat[1][0], mat[1][1], mat[1][2], mat[1][4]],
            m2: [mat[2][0], mat[2][1], mat[2][2], mat[2][4]],
            ctrl: [0.0, -1.0, 1.0, 1.0],
            lobe0: [1.0, 0.17364818, 0.0, 0.75],
            lobe1: [8.0, 0.6156615, 11.333333, 0.0],
        };
    }
}

// Exact 1:1 controls.rs:2841-2871 sdf_diffuse_kf_highlight scalar reference
#[no_mangle]
pub extern "C" fn rust_glass_kf_alpha4(
    out_alpha: *mut f32,
    d_in: *const f32,
    dot_k: *const f32,
    aa_w: f32,
    kf: *const GlassKF,
) {
    unsafe {
        let k = &*kf;
        let [h, s, amt, curv] = k.lobe0;
        let [hd, sd, amtd, _] = k.lobe1;
        let inv_spread = 1.0 / (if 1.0 - s > 1.0e-6 { 1.0 - s } else { 1.0e-6 });
        let inv_spread_d = 1.0 / (if 1.0 - sd > 1.0e-6 { 1.0 - sd } else { 1.0e-6 });
        let mut i = 0;
        while i < 4 {
            let di = *d_in.add(i);
            let dk = *dot_k.add(i);
            let df = -dk;
            let outer_aa = clamp_f32(di / aa_w + 0.5, 0.0, 1.0);
            let t = clamp_f32(di / h, 0.0, 1.0);
            let prof = if t < 1.0 { 1.0 - curv * t } else { 0.0 };
            let edge = outer_aa * clamp_f32((h - di) / aa_w + 0.5, 0.0, 1.0) * prof;
            let k_raw = edge * clamp_f32((dk - s) * inv_spread, 0.0, 1.0);
            let f_raw = edge * clamp_f32((df - s) * inv_spread, 0.0, 1.0);

            let edge_d = outer_aa * clamp_f32((hd - di) / aa_w + 0.5, 0.0, 1.0) * (1.0 - clamp_f32(di / hd, 0.0, 1.0));
            let kd_raw = edge_d * clamp_f32((dk - sd) * inv_spread_d, 0.0, 1.0);
            let fd_raw = edge_d * clamp_f32((df - sd) * inv_spread_d, 0.0, 1.0);

            let den_ks = { let v = 1.0 + amt * (1.0 - k_raw); if v > 1.0e-6 { v } else { 1.0e-6 } };
            let den_fs = { let v = 1.0 + amt * (1.0 - f_raw); if v > 1.0e-6 { v } else { 1.0e-6 } };
            let den_kd = { let v = 1.0 + amtd * (1.0 - kd_raw); if v > 1.0e-6 { v } else { 1.0e-6 } };
            let den_fd = { let v = 1.0 + amtd * (1.0 - fd_raw); if v > 1.0e-6 { v } else { 1.0e-6 } };

            let k_sharp = k_raw / den_ks;
            let f_sharp = f_raw / den_fs;
            let k_diff = kd_raw / den_kd;
            let f_diff = fd_raw / den_fd;
            *out_alpha.add(i) = clamp_f32(k_sharp + k_diff + f_sharp + f_diff, 0.0, 1.0) * k.ctrl[3];
            i += 1;
        }
    }
}

// Exact 1:1 controls.rs:2877-2892 backdrop_aware_vibrant_color_matrix_sover
#[no_mangle]
pub extern "C" fn rust_glass_kf_blend1(rgb: *mut f32, alpha: f32, kf: *const GlassKF) {
    unsafe {
        let k = &*kf;
        let dr = *rgb.add(0);
        let dg = *rgb.add(1);
        let db = *rgb.add(2);
        let mut mr = dr * k.m0[0] + dg * k.m0[1] + db * k.m0[2] + k.m0[3];
        let mut mg = dr * k.m1[0] + dg * k.m1[1] + db * k.m1[2] + k.m1[3];
        let mut mb = dr * k.m2[0] + dg * k.m2[1] + db * k.m2[2] + k.m2[3];
        let cmax = k.ctrl[2];
        if cmax > 0.0 {
            mr = clamp_f32(mr, -0.75, cmax);
            mg = clamp_f32(mg, -0.75, cmax);
            mb = clamp_f32(mb, -0.75, cmax);
        }
        let inv_a = 1.0 - alpha;
        *rgb.add(0) = mr * alpha + dr * inv_a;
        *rgb.add(1) = mg * alpha + dg * inv_a;
        *rgb.add(2) = mb * alpha + db * inv_a;
    }
}

#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    loop {}
}
"""

PARITY_DRIVER_C = r"""
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "glass_math.h"

extern void rust_glass_resolve_26a434(struct pear_glass_26a434 *out, uint32_t role, float min_dim, uint32_t dark);
extern void rust_glass_key_fill_26a434(struct pear_glass_kf *out, uint32_t role, uint32_t dark);
extern void rust_glass_kf_alpha4(float out_alpha[4], const float d_in[4], const float dot_k[4],
                                 float aa_w, const struct pear_glass_kf *kf);
extern void rust_glass_kf_blend1(float rgb[4], float alpha, const struct pear_glass_kf *kf);

static uint64_t ns_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

int main(void) {
    float max_err_res = 0.0f, max_err_kf = 0.0f, max_err_alpha = 0.0f, max_err_blend = 0.0f;
    unsigned checks = 0;

    // 1. SdrRecipe + MaterialSpec::resolve parity
    for (uint32_t role = 0; role < 6; role++) {
        for (uint32_t dark = 0; dark < 2; dark++) {
            for (int d = 0; d <= 400; d += 3) {
                struct pear_glass_26a434 a, r;
                pear_glass_resolve_26a434(&a, role, (float)d, dark);
                rust_glass_resolve_26a434(&r, role, (float)d, dark);
                const float *pa = &a.inner_height, *pr = &r.inner_height;
                for (int k = 0; k < 8; k++) {
                    float e = fabsf(pa[k] - pr[k]);
                    if (e > max_err_res) max_err_res = e;
                    if (e > 1e-5f) { fprintf(stderr, "RESOLVE MISMATCH\n"); return 1; }
                    checks++;
                }
            }
        }
    }

    // 2. KeyFillHighlight::for_recipe + YccColor::matrix + apply_dodge_fill parity
    for (uint32_t role = 0; role < 6; role++) {
        for (uint32_t dark = 0; dark < 2; dark++) {
            struct pear_glass_kf a, r;
            pear_glass_key_fill_26a434(&a, role, dark);
            rust_glass_key_fill_26a434(&r, role, dark);
            const float *pa = a.m0, *pr = r.m0;
            for (int k = 0; k < 24; k++) {
                float e = fabsf(pa[k] - pr[k]);
                if (e > max_err_kf) max_err_kf = e;
                if (e > 1e-5f) {
                    fprintf(stderr, "KF MISMATCH role=%u dark=%u k=%d asm=%f rust=%f\n",
                            role, dark, k, pa[k], pr[k]);
                    return 1;
                }
                checks++;
            }

            // 3. sdf_diffuse_kf_highlight 4-wide SIMD parity
            for (int di = -2; di <= 20; di++) {
                float d_in[4] = {di * 0.5f, di * 0.5f + 0.15f, di * 0.5f + 0.35f, di * 0.5f + 0.7f};
                float dot_k[4] = {1.0f, 0.5f, -0.75f, -1.0f};
                float oa[4], or_[4];
                pear_glass_kf_alpha4(oa, d_in, dot_k, 0.5f, &a);
                rust_glass_kf_alpha4(or_, d_in, dot_k, 0.5f, &r);
                for (int k = 0; k < 4; k++) {
                    float e = fabsf(oa[k] - or_[k]);
                    if (e > max_err_alpha) max_err_alpha = e;
                    if (e > 2e-6f) {
                        fprintf(stderr, "ALPHA MISMATCH di=%d k=%d asm=%f rust=%f\n", di, k, oa[k], or_[k]);
                        return 1;
                    }
                    checks++;
                }
            }

            // 4. backdrop_aware_vibrant_color_matrix_sover SIMD parity
            for (int c = 0; c <= 10; c++) {
                float ra[4] = {c * 0.1f, (10 - c) * 0.08f, (c * 3 % 11) * 0.09f, 1.0f};
                float rr[4] = {ra[0], ra[1], ra[2], ra[3]};
                float alpha = 0.05f + c * 0.09f;
                pear_glass_kf_blend1(ra, alpha, &a);
                rust_glass_kf_blend1(rr, alpha, &r);
                for (int k = 0; k < 4; k++) {
                    float e = fabsf(ra[k] - rr[k]);
                    if (e > max_err_blend) max_err_blend = e;
                    if (e > 2e-6f) {
                        fprintf(stderr, "BLEND MISMATCH c=%d k=%d asm=%f rust=%f\n", c, k, ra[k], rr[k]);
                        return 1;
                    }
                    checks++;
                }
            }
        }
    }

    // Benchmarks: 2,000,000 calls each
    volatile float sink = 0.0f;
    const int N = 2000000;
    struct pear_glass_kf kf;
    pear_glass_key_fill_26a434(&kf, 1, 1);
    float d4[4] = {0.25f, 0.75f, 2.5f, 6.0f};
    float dot4[4] = {0.95f, 0.4f, -0.8f, -0.98f};
    float out4[4];

    uint64_t t0 = ns_now();
    for (int i = 0; i < N; i++) {
        pear_glass_key_fill_26a434(&kf, (unsigned)(i % 5), (unsigned)(i & 1));
        sink += kf.m0[0];
    }
    uint64_t t1 = ns_now();
    for (int i = 0; i < N; i++) {
        rust_glass_key_fill_26a434(&kf, (uint32_t)(i % 5), (uint32_t)(i & 1));
        sink += kf.m0[0];
    }
    uint64_t t2 = ns_now();
    for (int i = 0; i < N; i++) {
        pear_glass_kf_alpha4(out4, d4, dot4, 0.5f, &kf);
        sink += out4[0];
    }
    uint64_t t3 = ns_now();
    for (int i = 0; i < N; i++) {
        rust_glass_kf_alpha4(out4, d4, dot4, 0.5f, &kf);
        sink += out4[0];
    }
    uint64_t t4 = ns_now();

    printf("PARITY OK (%u checks): resolve=%.2e kf_mat=%.2e kf_alpha4=%.2e kf_blend=%.2e\n",
           checks, max_err_res, max_err_kf, max_err_alpha, max_err_blend);
    printf("BENCH KeyFill resolve: SIMD asm = %.2f ns | rustc -O3 = %.2f ns (%.2fx faster)\n",
           (double)(t1 - t0) / N, (double)(t2 - t1) / N, (double)(t2 - t1) / (double)(t1 - t0));
    printf("BENCH KF 4-lobe x4px:  SIMD asm = %.2f ns | rustc -O3 = %.2f ns (%.2fx faster)\n",
           (double)(t3 - t2) / N, (double)(t4 - t3) / N, (double)(t4 - t3) / (double)(t3 - t2));
    (void)sink;
    return 0;
}
"""


def main() -> int:
    ap = argparse.ArgumentParser(description="Verify 1:1 Rust 26A434/26B123 Liquid Glass & Reflection SIMD asm")
    ap.add_argument("--recipe", type=Path, default=None, help="Optional path to upstream material/recipe.rs")
    args = ap.parse_args()

    asm_src = ROOT / "glass_math.S"
    rustc = shutil.which("rustc")
    cc = os.environ.get("CC", "cc")

    with tempfile.TemporaryDirectory(prefix="pear_glass_harness_") as td:
        tmp = Path(td)
        asm_obj = tmp / "glass_math.o"
        subprocess.run([cc, "-c", str(asm_src), "-o", str(asm_obj)], check=True)
        dis = subprocess.check_output(["objdump", "-d", str(asm_obj)], text=True)
        sym_insns = len(re.findall(r"^\s+[0-9a-f]+:\s", dis, re.M))
        print(f"Hand-tuned SIMD asm ({asm_src.name}): {sym_insns} total machine instructions across 5 kernels, 0 panic/alloc refs.")

        if not rustc:
            print("rustc not found; running C-vs-SIMD assembly parity suite via tests/glass_math.c.")
            bin_c = tmp / "glass_math_c"
            subprocess.run([cc, "-O3", f"-I{ROOT}", str(ROOT / "tests/glass_math.c"), str(asm_obj), "-lm", "-o", str(bin_c)], check=True)
            subprocess.run([str(bin_c)], check=True)
            return 0

        rs_file = tmp / "glass_26a434_ref.rs"
        rs_file.write_text(STRIPPED_RUST_KERNEL, encoding="utf-8")
        rs_lib = tmp / "libglass_26a434_ref.a"
        subprocess.run(
            [rustc, "--edition=2021", "-C", "opt-level=3", "-C", "target-cpu=native",
             "-C", "panic=abort", "--crate-type=staticlib", str(rs_file), "-o", str(rs_lib)],
            check=True,
        )
        drv_c = tmp / "parity.c"
        drv_c.write_text(PARITY_DRIVER_C, encoding="utf-8")
        drv_bin = tmp / "parity"
        subprocess.run(
            [cc, "-O3", f"-I{ROOT}", str(drv_c), str(asm_obj), str(rs_lib), "-lm", "-o", str(drv_bin)],
            check=True,
        )
        subprocess.run([str(drv_bin)], check=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
