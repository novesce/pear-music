// SPDX-License-Identifier: GPL-3.0-only
// Hand-optimized branchless SIMD assembly lowering of SaMaili/liquid-glass-renderer
// Apple 26A434 / 26B123 material/recipe.rs, material/spec.rs, material/color.rs,
// and controls.rs KeyFillHighlight (zero Rust runtime / panic / Result).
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
    mov $1, %eax
    cmp $4, %esi
    cmova %eax, %esi               // branchless clamp invalid role -> Regular
    mov %esi, %eax
    shl $4, %eax                   // offset = role * 16 bytes
    shufps $0x00, %xmm0, %xmm0     // xmm0 = [min_dim; 4]

    // Vector 0: [inner_height, inner_amount, outer_height, outer_amount]
    lea norm_tbl(%rip), %rcx
    movaps (%rcx,%rax,1), %xmm1
    mulps %xmm0, %xmm1
    lea lo_tbl(%rip), %rcx
    maxps (%rcx,%rax,1), %xmm1
    lea hi_tbl(%rip), %rcx
    minps (%rcx,%rax,1), %xmm1
    movups %xmm1, 0(%rdi)

    // ClampedLinear t = clamp((min_dim - 64) * (1/96), 0, 1)
    movaps %xmm0, %xmm2
    subps c_64(%rip), %xmm2
    mulps c_inv96(%rip), %xmm2
    xorps %xmm3, %xmm3
    maxps %xmm3, %xmm2
    minps c_one(%rip), %xmm2

    // Vector 1: [outer_opacity, shadow_opacity, shadow_radius, bleed_opacity]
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
    shufps $0x00, %xmm0, %xmm0
    movups (%rsi), %xmm1
    divps %xmm0, %xmm1
    xorps %xmm2, %xmm2
    maxps %xmm2, %xmm1
    movaps c_one(%rip), %xmm3
    minps %xmm3, %xmm1
    movaps c_two(%rip), %xmm4
    subps %xmm1, %xmm4
    mulps %xmm1, %xmm4
    maxps %xmm2, %xmm4
    sqrtps %xmm4, %xmm4
    minps %xmm3, %xmm4
    subps %xmm4, %xmm3
    movups %xmm3, (%rdi)
    ret
.size pear_glass_dome_profile4,.-pear_glass_dome_profile4

// void pear_glass_key_fill_26a434(struct pear_glass_kf *out, unsigned role, unsigned dark)
// SysV ABI: rdi = out, esi = role, edx = dark
// Branchless 128-bit SIMD table copy of bit-exact Rust KeyFillHighlight::for_recipe.
fun pear_glass_key_fill_26a434
    mov $1, %eax
    cmp $4, %esi
    cmova %eax, %esi               // invalid role -> Regular
    test %edx, %edx
    setnz %dl
    movzbl %dl, %edx
    lea (%esi,%esi,1), %eax
    add %edx, %eax                 // idx = role * 2 + dark (0..9)
    lea (%eax,%eax,2), %eax        // idx * 3
    shl $4, %eax                   // idx * 48 bytes (3 x vec4 per matrix)

    lea kf_mat_tbl(%rip), %rcx
    movaps 0(%rcx,%rax,1), %xmm0
    movaps 16(%rcx,%rax,1), %xmm1
    movaps 32(%rcx,%rax,1), %xmm2
    movaps kf_ctrl_lobes+0(%rip), %xmm3
    movaps kf_ctrl_lobes+16(%rip), %xmm4
    movaps kf_ctrl_lobes+32(%rip), %xmm5
    movups %xmm0, 0(%rdi)
    movups %xmm1, 16(%rdi)
    movups %xmm2, 32(%rdi)
    movups %xmm3, 48(%rdi)
    movups %xmm4, 64(%rdi)
    movups %xmm5, 80(%rdi)
    ret
.size pear_glass_key_fill_26a434,.-pear_glass_key_fill_26a434

// void pear_glass_kf_alpha4(float out_alpha[4], const float d_in[4], const float dot_k[4],
//                           float aa_w, const struct pear_glass_kf *kf)
// SysV ABI: rdi = out_alpha, rsi = d_in, rdx = dot_k, xmm0 = aa_w, rcx = kf
// Exact 1:1 branchless 4-wide SSE lowering of controls.rs:2841-2871.
fun pear_glass_kf_alpha4
    // inv_aa = [1/aa_w; 4], xmm1 = d_in, xmm2 = dot_k, xmm3 = -dot_k
    movaps c_one(%rip), %xmm14     // xmm14 = 1.0
    xorps %xmm15, %xmm15           // xmm15 = 0.0
    shufps $0x00, %xmm0, %xmm0     // xmm0 = [aa_w; 4]
    movaps %xmm14, %xmm4
    divps %xmm0, %xmm4             // xmm4 = inv_aa
    movups (%rsi), %xmm1           // xmm1 = d_in
    movups (%rdx), %xmm2           // xmm2 = dot_k
    movaps %xmm15, %xmm3
    subps %xmm2, %xmm3             // xmm3 = dot_f = -dot_k

    // outer_aa = clamp(d_in * inv_aa + 0.5, 0, 1) -> xmm5
    movaps %xmm1, %xmm5
    mulps %xmm4, %xmm5
    addps c_half(%rip), %xmm5
    maxps %xmm15, %xmm5
    minps %xmm14, %xmm5

    // --- Sharp key & fill lobes (kf->lobe0 = [h, s, amt, curv] at offset 64) ---
    movss 64(%rcx), %xmm6
    shufps $0x00, %xmm6, %xmm6     // xmm6 = [h; 4]
    movaps %xmm1, %xmm7
    divps %xmm6, %xmm7             // t = d_in / h
    maxps %xmm15, %xmm7
    minps %xmm14, %xmm7            // t = clamp(t, 0, 1)

    // prof = (t < 1.0) ? (1.0 - curv * t) : 0.0 -> xmm8 (fully branchless!)
    movaps %xmm7, %xmm9
    cmpltps %xmm14, %xmm9          // mask = (t < 1.0)
    movss 76(%rcx), %xmm8
    shufps $0x00, %xmm8, %xmm8     // curv
    mulps %xmm7, %xmm8             // curv * t
    movaps %xmm14, %xmm10
    subps %xmm8, %xmm10            // 1.0 - curv * t
    andps %xmm9, %xmm10            // prof in xmm10

    // inner_aa_s = clamp((h - d_in) * inv_aa + 0.5, 0, 1)
    movaps %xmm6, %xmm8
    subps %xmm1, %xmm8
    mulps %xmm4, %xmm8
    addps c_half(%rip), %xmm8
    maxps %xmm15, %xmm8
    minps %xmm14, %xmm8
    mulps %xmm5, %xmm8             // outer_aa * inner_aa_s
    mulps %xmm10, %xmm8            // edge in xmm8

    // inv_spread = 1 / max(1 - s, 1e-6) -> xmm9, s -> xmm7
    movss 68(%rcx), %xmm7
    shufps $0x00, %xmm7, %xmm7     // s
    movaps %xmm14, %xmm9
    subps %xmm7, %xmm9
    maxps c_1e6(%rip), %xmm9
    movaps %xmm14, %xmm10
    divps %xmm9, %xmm10            // inv_spread in xmm10

    // k_raw = edge * clamp((dot_k - s) * inv_spread, 0, 1) -> xmm9
    movaps %xmm2, %xmm9
    subps %xmm7, %xmm9
    mulps %xmm10, %xmm9
    maxps %xmm15, %xmm9
    minps %xmm14, %xmm9
    mulps %xmm8, %xmm9             // k_raw

    // f_raw = edge * clamp((dot_f - s) * inv_spread, 0, 1) -> xmm11
    movaps %xmm3, %xmm11
    subps %xmm7, %xmm11
    mulps %xmm10, %xmm11
    maxps %xmm15, %xmm11
    minps %xmm14, %xmm11
    mulps %xmm8, %xmm11            // f_raw

    // k_sharp = k_raw / max(1 + amt * (1 - k_raw), 1e-6)
    movss 72(%rcx), %xmm12
    shufps $0x00, %xmm12, %xmm12   // amt
    movaps %xmm14, %xmm13
    subps %xmm9, %xmm13            // 1 - k_raw
    mulps %xmm12, %xmm13
    addps %xmm14, %xmm13
    maxps c_1e6(%rip), %xmm13
    divps %xmm13, %xmm9            // k_sharp in xmm9

    // f_sharp = f_raw / max(1 + amt * (1 - f_raw), 1e-6)
    movaps %xmm14, %xmm13
    subps %xmm11, %xmm13           // 1 - f_raw
    mulps %xmm12, %xmm13
    addps %xmm14, %xmm13
    maxps c_1e6(%rip), %xmm13
    divps %xmm13, %xmm11           // f_sharp in xmm11
    addps %xmm11, %xmm9            // accum = k_sharp + f_sharp in xmm9

    // --- Diffuse key & fill lobes (kf->lobe1 = [hd, sd, amtd, inset] at offset 80) ---
    movss 80(%rcx), %xmm6
    shufps $0x00, %xmm6, %xmm6     // hd
    movaps %xmm1, %xmm7
    divps %xmm6, %xmm7             // d_in / hd
    maxps %xmm15, %xmm7
    minps %xmm14, %xmm7
    movaps %xmm14, %xmm10
    subps %xmm7, %xmm10            // 1 - clamp(d_in/hd, 0, 1)

    // inner_aa_d = clamp((hd - d_in) * inv_aa + 0.5, 0, 1)
    movaps %xmm6, %xmm8
    subps %xmm1, %xmm8
    mulps %xmm4, %xmm8
    addps c_half(%rip), %xmm8
    maxps %xmm15, %xmm8
    minps %xmm14, %xmm8
    mulps %xmm5, %xmm8
    mulps %xmm10, %xmm8            // edge_d in xmm8

    // inv_spread_d = 1 / max(1 - sd, 1e-6)
    movss 84(%rcx), %xmm7
    shufps $0x00, %xmm7, %xmm7     // sd
    movaps %xmm14, %xmm11
    subps %xmm7, %xmm11
    maxps c_1e6(%rip), %xmm11
    movaps %xmm14, %xmm10
    divps %xmm11, %xmm10           // inv_spread_d in xmm10

    // kd_raw & fd_raw
    movaps %xmm2, %xmm2
    subps %xmm7, %xmm2
    mulps %xmm10, %xmm2
    maxps %xmm15, %xmm2
    minps %xmm14, %xmm2
    mulps %xmm8, %xmm2             // kd_raw in xmm2

    subps %xmm7, %xmm3
    mulps %xmm10, %xmm3
    maxps %xmm15, %xmm3
    minps %xmm14, %xmm3
    mulps %xmm8, %xmm3             // fd_raw in xmm3

    // k_diff & f_diff with amtd
    movss 88(%rcx), %xmm12
    shufps $0x00, %xmm12, %xmm12   // amtd
    movaps %xmm14, %xmm13
    subps %xmm2, %xmm13
    mulps %xmm12, %xmm13
    addps %xmm14, %xmm13
    maxps c_1e6(%rip), %xmm13
    divps %xmm13, %xmm2            // k_diff

    movaps %xmm14, %xmm13
    subps %xmm3, %xmm13
    mulps %xmm12, %xmm13
    addps %xmm14, %xmm13
    maxps c_1e6(%rip), %xmm13
    divps %xmm13, %xmm3            // f_diff

    // alpha = clamp(k_sharp + f_sharp + k_diff + f_diff, 0, 1) * opacity
    addps %xmm2, %xmm9
    addps %xmm3, %xmm9
    maxps %xmm15, %xmm9
    minps %xmm14, %xmm9
    movss 60(%rcx), %xmm6          // kf->ctrl[3] = opacity
    shufps $0x00, %xmm6, %xmm6
    mulps %xmm6, %xmm9
    movups %xmm9, (%rdi)
    ret
.size pear_glass_kf_alpha4,.-pear_glass_kf_alpha4

// void pear_glass_kf_blend1(float rgb[4], float alpha, const struct pear_glass_kf *kf)
// SysV ABI: rdi = rgb, xmm0 = alpha, rsi = kf
// Exact 1:1 branchless SSE lowering of controls.rs:2877-2892.
fun pear_glass_kf_blend1
    movups (%rdi), %xmm1           // xmm1 = [dr, dg, db, da]
    movaps %xmm1, %xmm2
    shufps $0x00, %xmm2, %xmm2     // [dr; 4]
    movaps %xmm1, %xmm3
    shufps $0x55, %xmm3, %xmm3     // [dg; 4]
    movaps %xmm1, %xmm4
    shufps $0xAA, %xmm4, %xmm4     // [db; 4]

    // Transpose-free 3x4 dot products using packed rows m0, m1, m2:
    // Load m0, m1, m2 and accumulate [mr, mg, mb, 0]
    movups 0(%rsi), %xmm5          // m0 = [m00, m01, m02, m03]
    movups 16(%rsi), %xmm6         // m1 = [m10, m11, m12, m13]
    movups 32(%rsi), %xmm7         // m2 = [m20, m21, m22, m23]

    // Column-broadcast dot: col0=[m00,m10,m20,0], col1=[m01,m11,m21,0], col2=[m02,m12,m22,0], col3=[m03,m13,m23,0]
    // Use 4x4 SSE transpose (8 unpack/mov instructions, zero horizontal stalls!)
    xorps %xmm8, %xmm8             // row3 = 0
    movaps %xmm5, %xmm9
    unpcklps %xmm6, %xmm9          // [m00, m10, m01, m11]
    movaps %xmm7, %xmm10
    unpcklps %xmm8, %xmm10         // [m20, 0,   m21, 0  ]
    movaps %xmm5, %xmm11
    unpckhps %xmm6, %xmm11         // [m02, m12, m03, m13]
    movaps %xmm7, %xmm12
    unpckhps %xmm8, %xmm12         // [m22, 0,   m23, 0  ]

    movaps %xmm9, %xmm5
    movlhps %xmm10, %xmm5          // col0 = [m00, m10, m20, 0]
    movaps %xmm10, %xmm6
    movhlps %xmm9, %xmm6           // col1 = [m01, m11, m21, 0]
    movaps %xmm11, %xmm7
    movlhps %xmm12, %xmm7          // col2 = [m02, m12, m22, 0]
    movaps %xmm12, %xmm8
    movhlps %xmm11, %xmm8          // col3 = [m03, m13, m23, 0]

    mulps %xmm2, %xmm5             // dr * col0
    mulps %xmm3, %xmm6             // dg * col1
    mulps %xmm4, %xmm7             // db * col2
    addps %xmm6, %xmm5
    addps %xmm7, %xmm5
    addps %xmm8, %xmm5             // [mr, mg, mb, 0] in xmm5

    // Clamp [-0.75, clamp_max] when clamp_max > 0
    movss 56(%rsi), %xmm6          // kf->ctrl[2] = clamp_max
    xorps %xmm7, %xmm7
    ucomiss %xmm7, %xmm6
    jbe 1f
    shufps $0x00, %xmm6, %xmm6
    maxps c_neg075(%rip), %xmm5
    minps %xmm6, %xmm5
1:
    // out = mapped * alpha + orig * (1 - alpha); preserve orig.a in lane 3
    shufps $0x00, %xmm0, %xmm0     // [alpha; 4]
    movaps c_one(%rip), %xmm7
    subps %xmm0, %xmm7             // [1 - alpha; 4]
    mulps %xmm0, %xmm5
    mulps %xmm1, %xmm7
    addps %xmm7, %xmm5             // blended rgb in lanes 0..2
    // Preserve rgb[3] (alpha channel)
    movss 12(%rdi), %xmm6
    movups %xmm5, (%rdi)
    movss %xmm6, 12(%rdi)
    ret
.size pear_glass_kf_blend1,.-pear_glass_kf_blend1

// int pear_overlay_has_variation(base: %rdi, stride: %esi, w: %edx, h: %ecx)
// Returns 1 if any pixel in [w x h] differs from base[0], else 0.
fun pear_overlay_has_variation
    test %edx, %edx
    jz .Lvar_no
    test %ecx, %ecx
    jz .Lvar_no
    mov (%rdi), %r8d               // first = base[0]
    movd %r8d, %xmm0
    pshufd $0, %xmm0, %xmm0        // [first, first, first, first]
    mov %esi, %r9d
    shl $2, %r9                    // row_bytes = stride * 4
.Lvar_row:
    mov %rdi, %r10
    mov %edx, %r11d
.Lvar_vec:
    cmp $4, %r11d
    jb .Lvar_tail
    movdqu (%r10), %xmm1
    pcmpeqd %xmm0, %xmm1
    pmovmskb %xmm1, %eax
    cmp $0xffff, %eax
    jne .Lvar_yes
    add $16, %r10
    sub $4, %r11d
    jmp .Lvar_vec
.Lvar_tail:
    test %r11d, %r11d
    jz .Lvar_next
.Lvar_tail_lp:
    cmp %r8d, (%r10)
    jne .Lvar_yes
    add $4, %r10
    dec %r11d
    jnz .Lvar_tail_lp
.Lvar_next:
    add %r9, %rdi
    dec %ecx
    jnz .Lvar_row
.Lvar_no:
    xor %eax, %eax
    ret
.Lvar_yes:
    mov $1, %eax
    ret
.size pear_overlay_has_variation,.-pear_overlay_has_variation

// void pear_overlay_downsample2x(src: %rdi, src_stride: %esi, dst: %rdx, dw: %ecx, dh: %r8d)
// 2x2 RGBA box downsample using SSE2 pavgb (2 output pixels per vector iteration).
fun pear_overlay_downsample2x
    test %ecx, %ecx
    jz .Lds_done
    test %r8d, %r8d
    jz .Lds_done
    mov %esi, %r9d
    shl $2, %r9                    // row_bytes = src_stride * 4
    lea (%r9, %r9, 1), %rax        // step = 2 * row_bytes
.Lds_row:
    mov %rdi, %r10                 // row 2y
    lea (%rdi, %r9, 1), %r11       // row 2y + 1
    push %rcx
.Lds_vec:
    cmp $2, %ecx
    jb .Lds_tail
    movdqu (%r10), %xmm0           // [p0, p1, p2, p3]
    movdqu (%r11), %xmm1           // [q0, q1, q2, q3]
    pavgb %xmm1, %xmm0             // vertical avg: [v0, v1, v2, v3]
    pshufd $0xf5, %xmm0, %xmm1     // [v1, v1, v3, v3]
    pavgb %xmm1, %xmm0             // [avg01, _, avg23, _]
    pshufd $0xd8, %xmm0, %xmm0     // [avg01, avg23, _, _]
    movq %xmm0, (%rdx)
    add $16, %r10
    add $16, %r11
    add $8, %rdx
    sub $2, %ecx
    jmp .Lds_vec
.Lds_tail:
    test %ecx, %ecx
    jz .Lds_next
    movq (%r10), %xmm0             // [p0, p1, 0, 0]
    movq (%r11), %xmm1             // [q0, q1, 0, 0]
    pavgb %xmm1, %xmm0
    pshufd $0x55, %xmm0, %xmm1     // [v1, v1, v1, v1]
    pavgb %xmm1, %xmm0
    movd %xmm0, (%rdx)
    add $4, %rdx
.Lds_next:
    pop %rcx
    add %rax, %rdi
    dec %r8d
    jnz .Lds_row
.Lds_done:
    ret
.size pear_overlay_downsample2x,.-pear_overlay_downsample2x

// void pear_overlay_blur_row_h(src: %rdi, dst: %rsi, w: %edx, r: %ecx, recip_q16: %r8d)
// Sliding-window 4-channel u16 SSE2 box blur with branchless interior loop.
// Assumes w >= 1 and r <= 16 (max sum = 33 * 255 = 8415 < 65535).
fun pear_overlay_blur_row_h
    test %edx, %edx
    jz .Lbh_done
    test %ecx, %ecx
    jz .Lbh_copy
    push %rbx
    push %r12
    pxor %xmm7, %xmm7              // zero register for byte->u16 unpack
    movd %r8d, %xmm6
    pshuflw $0, %xmm6, %xmm6       // [recip, recip, recip, recip] in u16
    movd (%rdi), %xmm0
    punpcklbw %xmm7, %xmm0         // u16[4] = src[0]
    lea 1(%rcx), %eax
    movd %eax, %xmm1
    pshuflw $0, %xmm1, %xmm1
    pmullw %xmm1, %xmm0            // sum = (r + 1) * src[0]
    lea -1(%rdx), %r12d            // w_minus_1
    mov $1, %r9d                   // k = 1..r
.Lbh_init:
    cmp %ecx, %r9d
    ja .Lbh_init_done
    mov %r9d, %eax
    cmp %r12d, %eax
    cmova %r12d, %eax
    movd (%rdi, %rax, 4), %xmm1
    punpcklbw %xmm7, %xmm1
    paddw %xmm1, %xmm0
    inc %r9d
    jmp .Lbh_init
.Lbh_init_done:
    xor %r9d, %r9d                 // x = 0
    mov %ecx, %r10d
    cmp %edx, %r10d
    cmova %edx, %r10d
.Lbh_left:
    cmp %r10d, %r9d
    jae .Lbh_mid_prep
    movdqa %xmm0, %xmm2
    pmulhuw %xmm6, %xmm2
    packuswb %xmm2, %xmm2
    movd %xmm2, (%rsi, %r9, 4)
    movd (%rdi), %xmm3
    punpcklbw %xmm7, %xmm3
    psubw %xmm3, %xmm0
    lea 1(%r9, %rcx, 1), %eax
    cmp %r12d, %eax
    cmova %r12d, %eax
    movd (%rdi, %rax, 4), %xmm4
    punpcklbw %xmm7, %xmm4
    paddw %xmm4, %xmm0
    inc %r9d
    jmp .Lbh_left
.Lbh_mid_prep:
    mov %edx, %r11d
    sub %ecx, %r11d
    dec %r11d                      // mid_end = w - r - 1
    cmp %r11d, %r9d
    jge .Lbh_right
    mov %r9d, %ebx
    sub %ecx, %ebx                 // sub_idx = x - r
    lea 1(%r9, %rcx, 1), %eax      // add_idx = x + r + 1
.Lbh_mid:
    movdqa %xmm0, %xmm2
    pmulhuw %xmm6, %xmm2
    packuswb %xmm2, %xmm2
    movd %xmm2, (%rsi, %r9, 4)
    movd (%rdi, %rbx, 4), %xmm3
    punpcklbw %xmm7, %xmm3
    movd (%rdi, %rax, 4), %xmm4
    punpcklbw %xmm7, %xmm4
    psubw %xmm3, %xmm0
    paddw %xmm4, %xmm0
    inc %rbx
    inc %rax
    inc %r9d
    cmp %r11d, %r9d
    jl .Lbh_mid
.Lbh_right:
    cmp %edx, %r9d
    jae .Lbh_pop
    movdqa %xmm0, %xmm2
    pmulhuw %xmm6, %xmm2
    packuswb %xmm2, %xmm2
    movd %xmm2, (%rsi, %r9, 4)
    mov %r9d, %ebx
    sub %ecx, %ebx
    xor %eax, %eax
    cmp $0, %ebx
    cmovl %eax, %ebx
    movd (%rdi, %rbx, 4), %xmm3
    punpcklbw %xmm7, %xmm3
    movd (%rdi, %r12, 4), %xmm4
    punpcklbw %xmm7, %xmm4
    psubw %xmm3, %xmm0
    paddw %xmm4, %xmm0
    inc %r9d
    jmp .Lbh_right
.Lbh_pop:
    pop %r12
    pop %rbx
    ret
.Lbh_copy:
    xor %eax, %eax
.Lbh_copy_lp:
    mov (%rdi, %rax, 4), %r9d
    mov %r9d, (%rsi, %rax, 4)
    inc %rax
    cmp %edx, %eax
    jb .Lbh_copy_lp
.Lbh_done:
    ret
.size pear_overlay_blur_row_h,.-pear_overlay_blur_row_h

.section .rodata
.balign 16
c_64:     .float 64.0, 64.0, 64.0, 64.0
c_inv96:  .float 0.010416666977107525, 0.010416666977107525, 0.010416666977107525, 0.010416666977107525
c_one:    .float 1.0, 1.0, 1.0, 1.0
c_two:    .float 2.0, 2.0, 2.0, 2.0
c_half:   .float 0.5, 0.5, 0.5, 0.5
c_eps:    .float 0.0001, 0.0001, 0.0001, 0.0001
c_1e6:    .float 0.000001, 0.000001, 0.000001, 0.000001
c_neg075: .float -0.75, -0.75, -0.75, -0.75

// Exact bit-for-bit KeyFillHighlight::for_recipe(role, dark) matrices from
// SaMaili/liquid-glass-renderer (material/color.rs + material/recipe.rs).
// 10 entries (role * 2 + dark), 3 x vec4 = 48 bytes each.
.balign 16
kf_mat_tbl:
    // 0: Dock Light
    .long 0x3f7f62fd, 0xbe40fc47, 0xbc9b26d1, 0x3e21d55d
    .long 0xbd655956, 0x3f5d8022, 0xbc9bfb19, 0x3e21d55d
    .long 0xbd659868, 0xbe40d97e, 0x3f846d4d, 0x3e21d55f
    // 1: Dock Dark
    .long 0x3f8bfe5d, 0xbeb72304, 0xbd138048, 0x3e800000
    .long 0xbdd9b076, 0x3f57a8d4, 0xbd13f92e, 0x3e800000
    .long 0xbdd9d466, 0xbeb70f36, 0x3f94faad, 0x3e800000
    // 2: Regular Light
    .long 0x3f78a108, 0xbe2827ae, 0xbc871eef, 0x3e028f52
    .long 0xbd47d410, 0x3f5b1ac9, 0xbc87ec72, 0x3e028f52
    .long 0xbd48111f, 0xbe280601, 0x3f80705c, 0x3e028f52
    // 3: Regular Dark
    .long 0x3f78a108, 0xbe2827ae, 0xbc871eef, 0x3e028f52
    .long 0xbd47d410, 0x3f5b1ac9, 0xbc87ec72, 0x3e028f52
    .long 0xbd48111f, 0xbe280601, 0x3f80705c, 0x3e028f52
    // 4: Clear Light
    .long 0x3f856d79, 0xbd1aa4f1, 0xbb742574, 0x3e21d55d
    .long 0xbc3767da, 0x3f820a73, 0xbb7ac7bb, 0x3e21d55d
    .long 0xbc38641f, 0xbd1a19cd, 0x3f865fd6, 0x3e21d55f
    // 5: Clear Dark
    .long 0x3f856d79, 0xbd1aa4f1, 0xbb742574, 0x3e21d55d
    .long 0xbc3767da, 0x3f820a73, 0xbb7ac7bb, 0x3e21d55d
    .long 0xbc38641f, 0xbd1a19cd, 0x3f865fd6, 0x3e21d55f
    // 6: Popover Light
    .long 0x3f78a108, 0xbe2827ae, 0xbc871eef, 0x3e028f52
    .long 0xbd47d410, 0x3f5b1ac9, 0xbc87ec72, 0x3e028f52
    .long 0xbd48111f, 0xbe280601, 0x3f80705c, 0x3e028f52
    // 7: Popover Dark
    .long 0x3f78a108, 0xbe2827ae, 0xbc871eef, 0x3e028f52
    .long 0xbd47d410, 0x3f5b1ac9, 0xbc87ec72, 0x3e028f52
    .long 0xbd48111f, 0xbe280601, 0x3f80705c, 0x3e028f52
    // 8: AppIcons Light
    .long 0x3f856d79, 0xbd1aa4f1, 0xbb742574, 0x3e21d55d
    .long 0xbc3767da, 0x3f820a73, 0xbb7ac7bb, 0x3e21d55d
    .long 0xbc38641f, 0xbd1a19cd, 0x3f865fd6, 0x3e21d55f
    // 9: AppIcons Dark
    .long 0x3f8b407f, 0xbe9dc8ed, 0xbcfe1135, 0x3e670e72
    .long 0xbdbb8bd0, 0x3f5f156d, 0xbcfefede, 0x3e670e72
    .long 0xbdbbaf1c, 0xbe9db575, 0x3f92fe4d, 0x3e670e70

.balign 16
kf_ctrl_lobes:
    .long 0x00000000, 0xbf800000, 0x3f800000, 0x3f800000 // [0.0, -1.0, 1.0, 1.0]
    .long 0x3f800000, 0x3e31d0d4, 0x00000000, 0x3f400000 // [1.0, cos(80), 0.0, 0.75]
    .long 0x41000000, 0x3f1d9bfe, 0x41355555, 0x00000000 // [8.0, cos(52), 11.333333, 0.0]

// RecipeRole normalized [inner_height, inner_amount, outer_height, outer_amount]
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

// void pear_glass_key_fill_26a434(out: x0, role: w1, dark: w2)
fun pear_glass_key_fill_26a434
    cmp w1, #4
    mov w3, #1
    csel w1, w1, w3, ls
    cmp w2, #0
    cset w2, ne
    add w3, w2, w1, lsl #1
    add w3, w3, w3, lsl #1         // idx * 3
    lsl w3, w3, #4                 // idx * 48
    adrp x4, kf_mat_tbl
    add x4, x4, :lo12:kf_mat_tbl
    add x4, x4, w3, uxtw
    ldp q0, q1, [x4]
    ldr q2, [x4, #32]
    adrp x5, kf_ctrl_lobes
    add x5, x5, :lo12:kf_ctrl_lobes
    ldp q3, q4, [x5]
    ldr q5, [x5, #32]
    stp q0, q1, [x0]
    stp q2, q3, [x0, #32]
    stp q4, q5, [x0, #64]
    ret
.size pear_glass_key_fill_26a434,.-pear_glass_key_fill_26a434

// void pear_glass_kf_alpha4(out: x0, d_in: x1, dot_k: x2, aa_w: s0, kf: x3)
fun pear_glass_kf_alpha4
    fmov v16.4s, #1.0
    movi v17.4s, #0
    fmov v18.4s, #0.5
    adrp x4, c_1e6
    add x4, x4, :lo12:c_1e6
    ldr q19, [x4]
    dup v0.4s, v0.s[0]
    fdiv v4.4s, v16.4s, v0.4s      // inv_aa
    ldr q1, [x1]                   // d_in
    ldr q2, [x2]                   // dot_k
    fneg v3.4s, v2.4s              // dot_f

    // outer_aa = clamp(d_in * inv_aa + 0.5, 0, 1) -> v5
    mov v5.16b, v18.16b
    fmla v5.4s, v1.4s, v4.4s
    fmax v5.4s, v5.4s, v17.4s
    fmin v5.4s, v5.4s, v16.4s

    // Sharp lobe (lobe0 at [x3, #64])
    ldr q20, [x3, #64]
    dup v6.4s, v20.s[0]            // h
    fdiv v7.4s, v1.4s, v6.4s
    fmax v7.4s, v7.4s, v17.4s
    fmin v7.4s, v7.4s, v16.4s      // t
    fcmgt v21.4s, v16.4s, v7.4s    // t < 1.0
    dup v22.4s, v20.s[3]           // curv
    mov v23.16b, v16.16b
    fmls v23.4s, v22.4s, v7.4s     // 1 - curv * t
    and v23.16b, v23.16b, v21.16b  // prof

    fsub v8.4s, v6.4s, v1.4s
    mov v24.16b, v18.16b
    fmla v24.4s, v8.4s, v4.4s
    fmax v24.4s, v24.4s, v17.4s
    fmin v24.4s, v24.4s, v16.4s
    fmul v8.4s, v5.4s, v24.4s
    fmul v8.4s, v8.4s, v23.4s      // edge

    dup v7.4s, v20.s[1]            // s
    fsub v24.4s, v16.4s, v7.4s
    fmax v24.4s, v24.4s, v19.4s
    fdiv v24.4s, v16.4s, v24.4s    // inv_spread

    fsub v25.4s, v2.4s, v7.4s
    fmul v25.4s, v25.4s, v24.4s
    fmax v25.4s, v25.4s, v17.4s
    fmin v25.4s, v25.4s, v16.4s
    fmul v25.4s, v25.4s, v8.4s     // k_raw

    fsub v26.4s, v3.4s, v7.4s
    fmul v26.4s, v26.4s, v24.4s
    fmax v26.4s, v26.4s, v17.4s
    fmin v26.4s, v26.4s, v16.4s
    fmul v26.4s, v26.4s, v8.4s     // f_raw

    dup v27.4s, v20.s[2]           // amt
    fsub v28.4s, v16.4s, v25.4s
    mov v29.16b, v16.16b
    fmla v29.4s, v27.4s, v28.4s
    fmax v29.4s, v29.4s, v19.4s
    fdiv v25.4s, v25.4s, v29.4s    // k_sharp

    fsub v28.4s, v16.4s, v26.4s
    mov v29.16b, v16.16b
    fmla v29.4s, v27.4s, v28.4s
    fmax v29.4s, v29.4s, v19.4s
    fdiv v26.4s, v26.4s, v29.4s    // f_sharp
    fadd v25.4s, v25.4s, v26.4s    // accum

    // Diffuse lobe (lobe1 at [x3, #80])
    ldr q20, [x3, #80]
    dup v6.4s, v20.s[0]            // hd
    fdiv v7.4s, v1.4s, v6.4s
    fmax v7.4s, v7.4s, v17.4s
    fmin v7.4s, v7.4s, v16.4s
    fsub v23.4s, v16.4s, v7.4s     // 1 - clamp(d_in/hd, 0, 1)

    fsub v8.4s, v6.4s, v1.4s
    mov v24.16b, v18.16b
    fmla v24.4s, v8.4s, v4.4s
    fmax v24.4s, v24.4s, v17.4s
    fmin v24.4s, v24.4s, v16.4s
    fmul v8.4s, v5.4s, v24.4s
    fmul v8.4s, v8.4s, v23.4s      // edge_d

    dup v7.4s, v20.s[1]            // sd
    fsub v24.4s, v16.4s, v7.4s
    fmax v24.4s, v24.4s, v19.4s
    fdiv v24.4s, v16.4s, v24.4s

    fsub v26.4s, v2.4s, v7.4s
    fmul v26.4s, v26.4s, v24.4s
    fmax v26.4s, v26.4s, v17.4s
    fmin v26.4s, v26.4s, v16.4s
    fmul v26.4s, v26.4s, v8.4s     // kd_raw

    fsub v28.4s, v3.4s, v7.4s
    fmul v28.4s, v28.4s, v24.4s
    fmax v28.4s, v28.4s, v17.4s
    fmin v28.4s, v28.4s, v16.4s
    fmul v28.4s, v28.4s, v8.4s     // fd_raw

    dup v27.4s, v20.s[2]           // amtd
    fsub v29.4s, v16.4s, v26.4s
    mov v30.16b, v16.16b
    fmla v30.4s, v27.4s, v29.4s
    fmax v30.4s, v30.4s, v19.4s
    fdiv v26.4s, v26.4s, v30.4s    // k_diff

    fsub v29.4s, v16.4s, v28.4s
    mov v30.16b, v16.16b
    fmla v30.4s, v27.4s, v29.4s
    fmax v30.4s, v30.4s, v19.4s
    fdiv v28.4s, v28.4s, v30.4s    // f_diff

    fadd v25.4s, v25.4s, v26.4s
    fadd v25.4s, v25.4s, v28.4s
    fmax v25.4s, v25.4s, v17.4s
    fmin v25.4s, v25.4s, v16.4s
    ldr s6, [x3, #60]
    dup v6.4s, v6.s[0]
    fmul v25.4s, v25.4s, v6.4s
    str q25, [x0]
    ret
.size pear_glass_kf_alpha4,.-pear_glass_kf_alpha4

// void pear_glass_kf_blend1(rgb: x0, alpha: s0, kf: x1)
fun pear_glass_kf_blend1
    ldr q1, [x0]                   // [dr, dg, db, da]
    ldp q2, q3, [x1]               // m0, m1
    ldr q4, [x1, #32]              // m2
    ldr q5, [x1, #48]              // ctrl
    // Dot products using fmul + faddp
    fmov s6, #1.0
    ins v1.s[3], v6.s[0]
    fmul v2.4s, v2.4s, v1.4s
    fmul v3.4s, v3.4s, v1.4s
    fmul v4.4s, v4.4s, v1.4s
    faddp v2.4s, v2.4s, v3.4s
    faddp v4.4s, v4.4s, v4.4s
    faddp v2.4s, v2.4s, v4.4s      // [mr, mg, mb, mb]
    fmov s7, w5
    fcmp s5, #0.0                  // check clamp_max via lane 2
    dup v6.4s, v5.s[2]
    fcmgt v7.4s, v6.4s, #0.0
    adrp x2, c_neg075
    add x2, x2, :lo12:c_neg075
    ldr q8, [x2]
    fmax v9.4s, v2.4s, v8.4s
    fmin v9.4s, v9.4s, v6.4s
    bsl v7.16b, v9.16b, v2.16b     // clamped mapped rgb in v7
    ldr q1, [x0]
    dup v0.4s, v0.s[0]
    fmov v6.4s, #1.0
    fsub v6.4s, v6.4s, v0.4s
    fmul v7.4s, v7.4s, v0.4s
    fmla v7.4s, v1.4s, v6.4s
    ins v7.s[3], v1.s[3]
    str q7, [x0]
    ret
.size pear_glass_kf_blend1,.-pear_glass_kf_blend1

// int pear_overlay_has_variation(base: x0, stride: w1, w: w2, h: w3)
fun pear_overlay_has_variation
    cbz w2, .La_var_no
    cbz w3, .La_var_no
    ldr w4, [x0]
    dup v0.4s, w4
    lsl x5, x1, #2
.La_var_row:
    mov x6, x0
    mov w7, w2
.La_var_vec:
    cmp w7, #4
    b.lo .La_var_tail
    ld1 {v1.4s}, [x6], #16
    cmeq v1.4s, v1.4s, v0.4s
    uminv s1, v1.4s
    fmov w8, s1
    cbz w8, .La_var_yes
    sub w7, w7, #4
    b .La_var_vec
.La_var_tail:
    cbz w7, .La_var_next
.La_var_tail_lp:
    ldr w8, [x6], #4
    cmp w8, w4
    b.ne .La_var_yes
    subs w7, w7, #1
    b.ne .La_var_tail_lp
.La_var_next:
    add x0, x0, x5
    subs w3, w3, #1
    b.ne .La_var_row
.La_var_no:
    mov w0, #0
    ret
.La_var_yes:
    mov w0, #1
    ret
.size pear_overlay_has_variation,.-pear_overlay_has_variation

// void pear_overlay_downsample2x(src: x0, src_stride: w1, dst: x2, dw: w3, dh: w4)
fun pear_overlay_downsample2x
    cbz w3, .La_ds_done
    cbz w4, .La_ds_done
    lsl x5, x1, #2
    lsl x6, x5, #1
.La_ds_row:
    mov x7, x0
    add x8, x0, x5
    mov w9, w3
.La_ds_vec:
    cmp w9, #2
    b.lo .La_ds_tail
    ld1 {v0.16b}, [x7], #16
    ld1 {v1.16b}, [x8], #16
    urhadd v0.16b, v0.16b, v1.16b
    uzp1 v1.4s, v0.4s, v0.4s
    uzp2 v2.4s, v0.4s, v0.4s
    urhadd v0.16b, v1.16b, v2.16b
    str d0, [x2], #8
    sub w9, w9, #2
    b .La_ds_vec
.La_ds_tail:
    cbz w9, .La_ds_next
    ldr d0, [x7]
    ldr d1, [x8]
    urhadd v0.8b, v0.8b, v1.8b
    uzp2 v1.2s, v0.2s, v0.2s
    urhadd v0.8b, v0.8b, v1.8b
    str s0, [x2], #4
.La_ds_next:
    add x0, x0, x6
    subs w4, w4, #1
    b.ne .La_ds_row
.La_ds_done:
    ret
.size pear_overlay_downsample2x,.-pear_overlay_downsample2x

// void pear_overlay_blur_row_h(src: x0, dst: x1, w: w2, r: w3, recip_q16: w4)
fun pear_overlay_blur_row_h
    cbz w2, .La_bh_done
    cbz w3, .La_bh_copy
    dup v6.4h, w4
    ldr s0, [x0]
    uxtl v0.8h, v0.8b
    add w5, w3, #1
    dup v1.4h, w5
    mul v0.4h, v0.4h, v1.4h
    sub w6, w2, #1                 // w_minus_1
    mov w7, #1
.La_bh_init:
    cmp w7, w3
    b.hi .La_bh_init_done
    cmp w7, w6
    csel w8, w7, w6, ls
    ldr s1, [x0, w8, uxtw #2]
    uxtl v1.8h, v1.8b
    add v0.4h, v0.4h, v1.4h
    add w7, w7, #1
    b .La_bh_init
.La_bh_init_done:
    mov w7, #0
.La_bh_lp:
    cmp w7, w2
    b.hs .La_bh_done
    umull v2.4s, v0.4h, v6.4h
    shrn v2.4h, v2.4s, #16
    uqxtn v2.8b, v2.8h
    str s2, [x1, w7, uxtw #2]
    subs w8, w7, w3
    csel w8, w8, wzr, ge
    add w9, w7, w3
    add w9, w9, #1
    cmp w9, w6
    csel w9, w9, w6, ls
    ldr s3, [x0, w8, uxtw #2]
    uxtl v3.8h, v3.8b
    ldr s4, [x0, w9, uxtw #2]
    uxtl v4.8h, v4.8b
    sub v0.4h, v0.4h, v3.4h
    add v0.4h, v0.4h, v4.4h
    add w7, w7, #1
    b .La_bh_lp
.La_bh_copy:
    mov w7, #0
.La_bh_copy_lp:
    ldr w8, [x0, w7, uxtw #2]
    str w8, [x1, w7, uxtw #2]
    add w7, w7, #1
    cmp w7, w2
    b.lo .La_bh_copy_lp
.La_bh_done:
    ret
.size pear_overlay_blur_row_h,.-pear_overlay_blur_row_h

.section .rodata
.balign 16
c_64:     .float 64.0, 64.0, 64.0, 64.0
c_inv96:  .float 0.010416666977107525, 0.010416666977107525, 0.010416666977107525, 0.010416666977107525
c_eps:    .float 0.0001
c_1e6:    .float 0.000001, 0.000001, 0.000001, 0.000001
c_neg075: .float -0.75, -0.75, -0.75, -0.75
.balign 16
kf_mat_tbl:
    .long 0x3f7f62fd, 0xbe40fc47, 0xbc9b26d1, 0x3e21d55d
    .long 0xbd655956, 0x3f5d8022, 0xbc9bfb19, 0x3e21d55d
    .long 0xbd659868, 0xbe40d97e, 0x3f846d4d, 0x3e21d55f
    .long 0x3f8bfe5d, 0xbeb72304, 0xbd138048, 0x3e800000
    .long 0xbdd9b076, 0x3f57a8d4, 0xbd13f92e, 0x3e800000
    .long 0xbdd9d466, 0xbeb70f36, 0x3f94faad, 0x3e800000
    .long 0x3f78a108, 0xbe2827ae, 0xbc871eef, 0x3e028f52
    .long 0xbd47d410, 0x3f5b1ac9, 0xbc87ec72, 0x3e028f52
    .long 0xbd48111f, 0xbe280601, 0x3f80705c, 0x3e028f52
    .long 0x3f78a108, 0xbe2827ae, 0xbc871eef, 0x3e028f52
    .long 0xbd47d410, 0x3f5b1ac9, 0xbc87ec72, 0x3e028f52
    .long 0xbd48111f, 0xbe280601, 0x3f80705c, 0x3e028f52
    .long 0x3f856d79, 0xbd1aa4f1, 0xbb742574, 0x3e21d55d
    .long 0xbc3767da, 0x3f820a73, 0xbb7ac7bb, 0x3e21d55d
    .long 0xbc38641f, 0xbd1a19cd, 0x3f865fd6, 0x3e21d55f
    .long 0x3f856d79, 0xbd1aa4f1, 0xbb742574, 0x3e21d55d
    .long 0xbc3767da, 0x3f820a73, 0xbb7ac7bb, 0x3e21d55d
    .long 0xbc38641f, 0xbd1a19cd, 0x3f865fd6, 0x3e21d55f
    .long 0x3f78a108, 0xbe2827ae, 0xbc871eef, 0x3e028f52
    .long 0xbd47d410, 0x3f5b1ac9, 0xbc87ec72, 0x3e028f52
    .long 0xbd48111f, 0xbe280601, 0x3f80705c, 0x3e028f52
    .long 0x3f78a108, 0xbe2827ae, 0xbc871eef, 0x3e028f52
    .long 0xbd47d410, 0x3f5b1ac9, 0xbc87ec72, 0x3e028f52
    .long 0xbd48111f, 0xbe280601, 0x3f80705c, 0x3e028f52
    .long 0x3f856d79, 0xbd1aa4f1, 0xbb742574, 0x3e21d55d
    .long 0xbc3767da, 0x3f820a73, 0xbb7ac7bb, 0x3e21d55d
    .long 0xbc38641f, 0xbd1a19cd, 0x3f865fd6, 0x3e21d55f
    .long 0x3f8b407f, 0xbe9dc8ed, 0xbcfe1135, 0x3e670e72
    .long 0xbdbb8bd0, 0x3f5f156d, 0xbcfefede, 0x3e670e72
    .long 0xbdbbaf1c, 0xbe9db575, 0x3f92fe4d, 0x3e670e70
.balign 16
kf_ctrl_lobes:
    .long 0x00000000, 0xbf800000, 0x3f800000, 0x3f800000
    .long 0x3f800000, 0x3e31d0d4, 0x00000000, 0x3f400000
    .long 0x41000000, 0x3f1d9bfe, 0x41355555, 0x00000000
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
