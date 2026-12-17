// SPDX-License-Identifier: GPL-3.0-only
#include "pear.h"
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
#endif
