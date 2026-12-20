// SPDX-License-Identifier: GPL-3.0-only
// Hand-optimized branchless SIMD assembly lowering of SaMaili/liquid-glass-renderer
// Apple 26A434 material/recipe.rs & material/spec.rs (zero Rust runtime / panic / Result).
#if defined(__x86_64__)
.text
.macro fun name
.p2align 4
.globl \name
.type \name,@function
\name:
    endbr64
.endm

// void pear_glass_resolve_26a434(struct pear_glass_26a434 *out, unsigned role,
//                                float min_dim, unsigned dark)
// SysV ABI: rdi = out, esi = role, xmm0 = min_dim, edx = dark
fun pear_glass_resolve_26a434
    cmp $4, %esi
    jbe 1f
    mov $1, %esi                   // clamp invalid role -> Regular
1:
    mov %esi, %eax
    shl $4, %eax                   // offset = role * 16 bytes
    shufps $0x00, %xmm0, %xmm0     // xmm0 = [min_dim, min_dim, min_dim, min_dim]

    // Vector 0: [inner_height, inner_amount, outer_height, outer_amount]
    // Exact BoundedDistance::resolve: clamp(norm * min_dim, lo, hi)
    lea norm_tbl(%rip), %rcx
    movaps (%rcx,%rax,1), %xmm1
    mulps %xmm0, %xmm1
    lea lo_tbl(%rip), %rcx
    maxps (%rcx,%rax,1), %xmm1
    lea hi_tbl(%rip), %rcx
    minps (%rcx,%rax,1), %xmm1
    movups %xmm1, 0(%rdi)

    // Compute ClampedLinear parameter t = clamp((min_dim - 64) * (1/96), 0, 1)
    movaps %xmm0, %xmm2
    subps c_64(%rip), %xmm2
    mulps c_inv96(%rip), %xmm2
    xorps %xmm3, %xmm3
    maxps %xmm3, %xmm2
    minps c_one(%rip), %xmm2       // xmm2 = [t, t, t, t]

    // Vector 1: [outer_opacity, shadow_opacity, shadow_radius, bleed_opacity]
    // base + delta * t, where row = role * 2 + (dark != 0)
    test %edx, %edx
    setnz %dl
    movzbl %dl, %edx
    lea (%esi,%esi,1), %eax
    add %edx, %eax
    shl $4, %eax                   // row_offset = (role * 2 + dark) * 16

    lea base_tbl(%rip), %rcx
    movaps (%rcx,%rax,1), %xmm3
    lea delta_tbl(%rip), %rcx
    movaps (%rcx,%rax,1), %xmm4
    mulps %xmm2, %xmm4
    addps %xmm4, %xmm3
    movups %xmm3, 16(%rdi)
    ret
.size pear_glass_resolve_26a434,.-pear_glass_resolve_26a434

// void pear_glass_dome_profile4(float out[4], const float d[4], float bevel)
// SysV ABI: rdi = out, rsi = d, xmm0 = bevel
fun pear_glass_dome_profile4
    maxss c_eps(%rip), %xmm0
    shufps $0x00, %xmm0, %xmm0     // xmm0 = [bevel, bevel, bevel, bevel]
    movups (%rsi), %xmm1           // xmm1 = d[0..3]
    divps %xmm0, %xmm1             // t = d / bevel
    xorps %xmm2, %xmm2
    maxps %xmm2, %xmm1             // t = max(t, 0)
    movaps c_one(%rip), %xmm3
    minps %xmm3, %xmm1             // t = min(t, 1)
    movaps c_two(%rip), %xmm4
    subps %xmm1, %xmm4             // 2 - t
    mulps %xmm1, %xmm4             // (2 - t) * t
    maxps %xmm2, %xmm4             // clamp >= 0 before sqrt
    sqrtps %xmm4, %xmm4            // sqrt((2 - t) * t)
    minps %xmm3, %xmm4
    subps %xmm4, %xmm3             // 1 - sqrt((2 - t) * t)
    movups %xmm3, (%rdi)
    ret
.size pear_glass_dome_profile4,.-pear_glass_dome_profile4

.section .rodata
.balign 16
c_64:    .float 64.0, 64.0, 64.0, 64.0
c_inv96: .float 0.010416666977107525, 0.010416666977107525, 0.010416666977107525, 0.010416666977107525
c_one:   .float 1.0, 1.0, 1.0, 1.0
c_two:   .float 2.0, 2.0, 2.0, 2.0
c_eps:   .float 0.0001, 0.0001, 0.0001, 0.0001

// RecipeRole normalized [inner_height, inner_amount, outer_height, outer_amount]
// Exact constants from SaMaili/liquid-glass-renderer recipe.rs:195-200
.balign 16
norm_tbl:
    .float 0.08, -0.18, 0.13,  0.42    // 0: Dock
    .float 0.25, -0.50, 0.20,  0.25    // 1: Regular
    .float 0.36, -0.65, 0.125, 0.20    // 2: Clear
    .float 0.25, -0.50, 0.20,  0.25    // 3: Popover
    .float 0.15, -0.65, 0.13,  0.35    // 4: AppIcons

.balign 16
lo_tbl:
    .float 0.0, -60.0, -3.40282347e+38, -3.40282347e+38  // 0: Dock
    .float 0.0, -60.0,  16.0,            16.0            // 1: Regular
    .float 0.0, -60.0, -3.40282347e+38, -3.40282347e+38  // 2: Clear
    .float 0.0, -60.0,  16.0,            16.0            // 3: Popover
    .float 0.0, -60.0, -3.40282347e+38, -3.40282347e+38  // 4: AppIcons

.balign 16
hi_tbl:
    .float 20.0, 3.40282347e+38, 3.40282347e+38, 3.40282347e+38
    .float 20.0, 3.40282347e+38, 3.40282347e+38, 3.40282347e+38
    .float 20.0, 3.40282347e+38, 3.40282347e+38, 3.40282347e+38
    .float 20.0, 3.40282347e+38, 3.40282347e+38, 3.40282347e+38
    .float 20.0, 3.40282347e+38, 3.40282347e+38, 3.40282347e+38

// Base values at t = 0 for [outer_opacity, shadow_opacity, shadow_radius, bleed_opacity]
// Indexed by (role * 2 + dark)
.balign 16
base_tbl:
    .float 0.2, 0.0,  24.0, 0.0        // Dock light
    .float 0.2, 0.0,  24.0, 0.0        // Dock dark
    .float 0.6, 0.04,  4.0, 0.0        // Regular light
    .float 0.6, 0.04,  4.0, 0.0        // Regular dark
    .float 0.0, 0.0,  24.0, 0.0        // Clear light
    .float 0.0, 0.0,  24.0, 0.0        // Clear dark
    .float 0.6, 0.04,  4.0, 0.0        // Popover light
    .float 0.6, 0.04,  4.0, 0.0        // Popover dark
    .float 0.0, 0.0,  24.0, 0.0        // AppIcons light
    .float 0.0, 0.0,  24.0, 0.0        // AppIcons dark

// Delta values (output[1] - output[0]) for ClampedLinear([64, 160])
.balign 16
delta_tbl:
    .float 0.0, 0.0,  0.0,  0.0        // Dock light
    .float 0.0, 0.0,  0.0,  0.0        // Dock dark
    .float 0.0, 0.36, 20.0, 0.50       // Regular light (0.04->0.4, 4->24, 0->0.5)
    .float 0.0, 0.56, 20.0, 0.80       // Regular dark  (0.04->0.6, 4->24, 0->0.8)
    .float 0.0, 0.0,  0.0,  0.0        // Clear light
    .float 0.0, 0.0,  0.0,  0.0        // Clear dark
    .float 0.0, 0.36, 20.0, 0.50       // Popover light
    .float 0.0, 0.56, 20.0, 0.80       // Popover dark
    .float 0.0, 0.0,  0.0,  0.0        // AppIcons light
    .float 0.0, 0.0,  0.0,  0.0        // AppIcons dark

#elif defined(__aarch64__)
.text
.macro fun name
.p2align 4
.globl \name
.type \name,%function
\name:
    hint #34
.endm

// void pear_glass_resolve_26a434(out: x0, role: w1, min_dim: s0, dark: w2)
fun pear_glass_resolve_26a434
    cmp w1, #4
    b.ls 1f
    mov w1, #1
1:
    lsl w3, w1, #4
    dup v0.4s, v0.s[0]

    adrp x4, norm_tbl
    add x4, x4, :lo12:norm_tbl
    ldr q1, [x4, w3, uxtw]
    fmul v1.4s, v1.4s, v0.4s
    adrp x4, lo_tbl
    add x4, x4, :lo12:lo_tbl
    ldr q2, [x4, w3, uxtw]
    fmax v1.4s, v1.4s, v2.4s
    adrp x4, hi_tbl
    add x4, x4, :lo12:hi_tbl
    ldr q2, [x4, w3, uxtw]
    fmin v1.4s, v1.4s, v2.4s
    str q1, [x0]

    adrp x4, c_64
    add x4, x4, :lo12:c_64
    ldr q2, [x4]
    fsub v2.4s, v0.4s, v2.4s
    adrp x4, c_inv96
    add x4, x4, :lo12:c_inv96
    ldr q3, [x4]
    fmul v2.4s, v2.4s, v3.4s
    movi v4.4s, #0
    fmax v2.4s, v2.4s, v4.4s
    fmov v5.4s, #1.0
    fmin v2.4s, v2.4s, v5.4s

    cmp w2, #0
    cset w2, ne
    add w3, w2, w1, lsl #1
    lsl w3, w3, #4
    adrp x4, base_tbl
    add x4, x4, :lo12:base_tbl
    ldr q3, [x4, w3, uxtw]
    adrp x4, delta_tbl
    add x4, x4, :lo12:delta_tbl
    ldr q4, [x4, w3, uxtw]
    fmla v3.4s, v4.4s, v2.4s
    str q3, [x0, #16]
    ret
.size pear_glass_resolve_26a434,.-pear_glass_resolve_26a434

// void pear_glass_dome_profile4(out: x0, d: x1, bevel: s0)
fun pear_glass_dome_profile4
    adrp x2, c_eps
    add x2, x2, :lo12:c_eps
    ldr s1, [x2]
    fmax s0, s0, s1
    dup v0.4s, v0.s[0]
    ldr q1, [x1]
    fdiv v1.4s, v1.4s, v0.4s
    movi v2.4s, #0
    fmax v1.4s, v1.4s, v2.4s
    fmov v3.4s, #1.0
    fmin v1.4s, v1.4s, v3.4s
    fmov v4.4s, #2.0
    fsub v4.4s, v4.4s, v1.4s
    fmul v4.4s, v4.4s, v1.4s
    fmax v4.4s, v4.4s, v2.4s
    fsqrt v4.4s, v4.4s
    fmin v4.4s, v4.4s, v3.4s
    fsub v3.4s, v3.4s, v4.4s
    str q3, [x0]
    ret
.size pear_glass_dome_profile4,.-pear_glass_dome_profile4

.section .rodata
.balign 16
c_64:    .float 64.0, 64.0, 64.0, 64.0
c_inv96: .float 0.010416666977107525, 0.010416666977107525, 0.010416666977107525, 0.010416666977107525
c_eps:   .float 0.0001
.balign 16
norm_tbl:
    .float 0.08, -0.18, 0.13,  0.42
    .float 0.25, -0.50, 0.20,  0.25
    .float 0.36, -0.65, 0.125, 0.20
    .float 0.25, -0.50, 0.20,  0.25
    .float 0.15, -0.65, 0.13,  0.35
.balign 16
lo_tbl:
    .float 0.0, -60.0, -3.40282347e+38, -3.40282347e+38
    .float 0.0, -60.0,  16.0,            16.0
    .float 0.0, -60.0, -3.40282347e+38, -3.40282347e+38
    .float 0.0, -60.0,  16.0,            16.0
    .float 0.0, -60.0, -3.40282347e+38, -3.40282347e+38
.balign 16
hi_tbl:
    .float 20.0, 3.40282347e+38, 3.40282347e+38, 3.40282347e+38
    .float 20.0, 3.40282347e+38, 3.40282347e+38, 3.40282347e+38
    .float 20.0, 3.40282347e+38, 3.40282347e+38, 3.40282347e+38
    .float 20.0, 3.40282347e+38, 3.40282347e+38, 3.40282347e+38
    .float 20.0, 3.40282347e+38, 3.40282347e+38, 3.40282347e+38
.balign 16
base_tbl:
    .float 0.2, 0.0,  24.0, 0.0
    .float 0.2, 0.0,  24.0, 0.0
    .float 0.6, 0.04,  4.0, 0.0
    .float 0.6, 0.04,  4.0, 0.0
    .float 0.0, 0.0,  24.0, 0.0
    .float 0.0, 0.0,  24.0, 0.0
    .float 0.6, 0.04,  4.0, 0.0
    .float 0.6, 0.04,  4.0, 0.0
    .float 0.0, 0.0,  24.0, 0.0
    .float 0.0, 0.0,  24.0, 0.0
.balign 16
delta_tbl:
    .float 0.0, 0.0,  0.0,  0.0
    .float 0.0, 0.0,  0.0,  0.0
    .float 0.0, 0.36, 20.0, 0.50
    .float 0.0, 0.56, 20.0, 0.80
    .float 0.0, 0.0,  0.0,  0.0
    .float 0.0, 0.0,  0.0,  0.0
    .float 0.0, 0.36, 20.0, 0.50
    .float 0.0, 0.56, 20.0, 0.80
    .float 0.0, 0.0,  0.0,  0.0
    .float 0.0, 0.0,  0.0,  0.0
#endif
.section .note.GNU-stack,"",@progbits
