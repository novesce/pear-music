// SPDX-License-Identifier: GPL-3.0-only
// See ../decoder/assets/MIT-KEMAR-data.txt for measurement attribution.
.section .rodata
.balign 64
.global pear_kemar
.hidden pear_kemar
pear_kemar:
.incbin "../decoder/assets/kemar-7.1.4.f32le"
.size pear_kemar,.-pear_kemar
.section .note.GNU-stack,"",@progbits
