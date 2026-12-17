// SPDX-License-Identifier: GPL-3.0-only
#if defined(__x86_64__)
.text
.macro fun name
.p2align 4
.globl \name
.type \name,@function
\name:
    endbr64
.endm
fun pear_pack_push
    movdqu 0(%rsi),%xmm0
    movdqu 16(%rsi),%xmm1
    movdqu 32(%rsi),%xmm2
    movdqu 48(%rsi),%xmm3
    movdqu %xmm0,0(%rdi)
    movdqu %xmm1,16(%rdi)
    movdqu %xmm2,32(%rdi)
    movdqu %xmm3,48(%rdi)
    ret
.size pear_pack_push,.-pear_pack_push
fun pear_pack_lens
    movups (%rsi),%xmm0
    movups (%rdx),%xmm1
    movaps %xmm0,%xmm2
    shufps $0xee,%xmm2,%xmm2
    mulps half(%rip),%xmm2
    addps %xmm2,%xmm0
    movlhps %xmm2,%xmm0
    movups %xmm0,(%rdi)
    movups %xmm1,16(%rdi)
    ret
.size pear_pack_lens,.-pear_pack_lens
fun pear_expand
    movd %edx,%xmm1
    pshufd $0,%xmm1,%xmm1
    pxor %xmm2,%xmm2
    psubd %xmm1,%xmm2
    movdqu (%rsi),%xmm0
    punpcklqdq %xmm1,%xmm2
    paddd %xmm2,%xmm0
    movdqu %xmm0,(%rdi)
    ret
.size pear_expand,.-pear_expand
.section .rodata
.balign 16
half: .float 0.5,0.5,0.5,0.5
#elif defined(__aarch64__)
.text
.macro fun name
.p2align 4
.globl \name
.type \name,%function
\name:
    hint #34
.endm
fun pear_pack_push
    ldp q0,q1,[x1]
    ldp q2,q3,[x1,#32]
    stp q0,q1,[x0]
    stp q2,q3,[x0,#32]
    ret
.size pear_pack_push,.-pear_pack_push
fun pear_pack_lens
    ldr d0,[x1]
    ldr d1,[x1,#8]
    ldr q2,[x2]
    fmov v3.2s,#0.5
    fmul v1.2s,v1.2s,v3.2s
    fadd v0.2s,v0.2s,v1.2s
    stp d0,d1,[x0]
    str q2,[x0,#16]
    ret
.size pear_pack_lens,.-pear_pack_lens
fun pear_expand
    ldp d0,d1,[x1]
    dup v2.2s,w2
    sub v0.2s,v0.2s,v2.2s
    add v1.2s,v1.2s,v2.2s
    stp d0,d1,[x0]
    ret
.size pear_expand,.-pear_expand
#endif
.section .note.GNU-stack,"",%progbits
