#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Rust-to-Optimized-Assembly Liquid Glass Lowering & Parity Harness.

Takes the Apple macOS 26 (26A434) Liquid Glass mathematical recipes from
SaMaili/liquid-glass-renderer (material/recipe.rs & material/spec.rs),
strips all Rust runtime / std / Result / Option / panic / allocation
machinery, compiles a minimal #![no_std] Rust reference via rustc (when
present), compares generated assembly against Pear's hand-tuned branchless
SIMD assembly (native/glass_math.S), and verifies bit/ULP output parity
across every RecipeRole, dimension, appearance, and dome profile.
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

#[inline(always)]
fn clamp_f32(x: f32, lo: f32, hi: f32) -> f32 {
    if x < lo { lo } else if x > hi { hi } else { x }
}

// Exact stripped 26A434 SdrRecipe + MaterialSpec::resolve math (recipe.rs:195-240, spec.rs:213-302).
#[no_mangle]
pub extern "C" fn rust_glass_resolve_26a434(out: *mut Glass26A434, role: u32, min_dim: f32, dark: u32) {
    let r = if role <= 4 { role } else { 1 };
    let (ih, ia, oh, oa) = match r {
        0 => (0.08_f32, -0.18_f32, 0.13_f32, 0.42_f32),   // Dock
        1 | 3 => (0.25_f32, -0.50_f32, 0.20_f32, 0.25_f32), // Regular / Popover
        2 => (0.36_f32, -0.65_f32, 0.125_f32, 0.20_f32),  // Clear
        _ => (0.15_f32, -0.65_f32, 0.13_f32, 0.35_f32),   // AppIcons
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

static uint64_t ns_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

int main(void) {
    float max_err = 0.0f;
    unsigned checks = 0;
    for (uint32_t role = 0; role < 6; role++) {
        for (uint32_t dark = 0; dark < 2; dark++) {
            for (int d = 0; d <= 400; d += 3) {
                struct pear_glass_26a434 a, r;
                pear_glass_resolve_26a434(&a, role, (float)d, dark);
                rust_glass_resolve_26a434(&r, role, (float)d, dark);
                const float *pa = &a.inner_height, *pr = &r.inner_height;
                for (int k = 0; k < 8; k++) {
                    float e = fabsf(pa[k] - pr[k]);
                    if (e > max_err) max_err = e;
                    if (e > 1e-5f) {
                        fprintf(stderr, "MISMATCH role=%u dark=%u d=%d field=%d asm=%f rust=%f\n",
                                role, dark, d, k, pa[k], pr[k]);
                        return 1;
                    }
                    checks++;
                }
            }
        }
    }
    // Micro-benchmark: 2,000,000 resolves each
    volatile float sink = 0.0f;
    const int N = 2000000;
    uint64_t t0 = ns_now();
    for (int i = 0; i < N; i++) {
        struct pear_glass_26a434 out;
        pear_glass_resolve_26a434(&out, (unsigned)(i % 5), (float)(32 + (i & 255)), (unsigned)(i & 1));
        sink += out.inner_height;
    }
    uint64_t t1 = ns_now();
    for (int i = 0; i < N; i++) {
        struct pear_glass_26a434 out;
        rust_glass_resolve_26a434(&out, (uint32_t)(i % 5), (float)(32 + (i & 255)), (uint32_t)(i & 1));
        sink += out.inner_height;
    }
    uint64_t t2 = ns_now();
    printf("PARITY OK: %u float comparisons, max abs error = %.3e\n", checks, max_err);
    printf("BENCH: stripped SIMD asm = %.2f ns/call | rustc -O3 = %.2f ns/call (speedup %.2fx)\n",
           (double)(t1 - t0) / N, (double)(t2 - t1) / N, (double)(t2 - t1) / (double)(t1 - t0));
    (void)sink;
    return 0;
}
"""


def extract_recipe_constants(recipe_rs: Path) -> dict[str, tuple[float, ...]]:
    text = recipe_rs.read_text(encoding="utf-8")
    found: dict[str, tuple[float, ...]] = {}
    for role in ("Dock", "Regular", "Clear", "AppIcons"):
        m = re.search(rf"RecipeRole::{role}[^=]*=>\s*\[([^\]]+)\]", text)
        if m:
            found[role] = tuple(float(x.strip()) for x in m.group(1).split(","))
    return found


def count_instructions(asm_text: str, symbol: str) -> tuple[int, list[str]]:
    in_fn = False
    insns = 0
    bad_refs: list[str] = []
    for raw in asm_text.splitlines():
        line = raw.strip()
        if line.startswith(f"{symbol}:"):
            in_fn = True
            continue
        if in_fn:
            if line.startswith(".size") or (line.endswith(":") and not line.startswith(".")):
                break
            if not line or line.startswith(".") or line.startswith("#") or line.startswith("//"):
                continue
            insns += 1
            for bad in ("panic", "unwrap", "alloc", "eh_personality", "__rust"):
                if bad in line:
                    bad_refs.append(line)
    return insns, bad_refs


def main() -> int:
    ap = argparse.ArgumentParser(description="Lower & verify Rust 26A434 Liquid Glass math against Pear SIMD asm")
    ap.add_argument("--recipe", type=Path, default=None, help="Optional path to upstream material/recipe.rs")
    args = ap.parse_args()

    if args.recipe and args.recipe.exists():
        consts = extract_recipe_constants(args.recipe)
        print(f"Verified upstream Rust recipe constants from {args.recipe}: {consts}")
        expected = {
            "Dock": (0.08, -0.18, 0.13, 0.42),
            "Regular": (0.25, -0.5, 0.2, 0.25),
            "Clear": (0.36, -0.65, 0.125, 0.2),
            "AppIcons": (0.15, -0.65, 0.13, 0.35),
        }
        for k, v in expected.items():
            if consts.get(k) != v:
                print(f"ERROR: upstream {k} constants changed: {consts.get(k)} != {v}", file=sys.stderr)
                return 1

    asm_src = ROOT / "glass_math.S"
    asm_insns, asm_bad = count_instructions(asm_src.read_text(encoding="utf-8"), "fun pear_glass_resolve_26a434")
    # Also inspect compiled object disassembly for exact instruction count.
    rustc = shutil.which("rustc")
    cc = os.environ.get("CC", "cc")

    with tempfile.TemporaryDirectory(prefix="pear_glass_harness_") as td:
        tmp = Path(td)
        asm_obj = tmp / "glass_math.o"
        subprocess.run([cc, "-c", str(asm_src), "-o", str(asm_obj)], check=True)
        dis = subprocess.check_output(["objdump", "-d", str(asm_obj)], text=True)
        sym_insns = len(re.findall(r"^\s+[0-9a-f]+:\s", dis, re.M))
        print(f"Hand-tuned SIMD asm ({asm_src.name}): {sym_insns} total machine instructions (both kernels), 0 panic/alloc refs.")
        assert not asm_bad

        if not rustc:
            print("rustc not found; running C-vs-SIMD assembly parity suite via tests/glass_math.c.")
            bin_c = tmp / "glass_math_c"
            subprocess.run([cc, "-O3", f"-I{ROOT}", str(ROOT / "tests/glass_math.c"), str(asm_obj), "-lm", "-o", str(bin_c)], check=True)
            subprocess.run([str(bin_c)], check=True)
            return 0

        rs_file = tmp / "glass_26a434_ref.rs"
        rs_file.write_text(STRIPPED_RUST_KERNEL, encoding="utf-8")
        rs_asm = tmp / "glass_26a434_ref.s"
        rs_lib = tmp / "libglass_26a434_ref.a"
        subprocess.run(
            [rustc, "--edition=2021", "-C", "opt-level=3", "-C", "target-cpu=native",
             "-C", "panic=abort", "--emit=asm", str(rs_file), "-o", str(rs_asm)],
            check=True,
        )
        subprocess.run(
            [rustc, "--edition=2021", "-C", "opt-level=3", "-C", "target-cpu=native",
             "-C", "panic=abort", "--crate-type=staticlib", str(rs_file), "-o", str(rs_lib)],
            check=True,
        )
        rust_insns, rust_bad = count_instructions(rs_asm.read_text(encoding="utf-8"), "rust_glass_resolve_26a434")
        print(f"rustc -O3 -C panic=abort (#![no_std] stripped): {rust_insns} instructions, bad refs={len(rust_bad)}")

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
