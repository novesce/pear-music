// SPDX-License-Identifier: GPL-3.0-only
// The span fill must match the per-pixel blend exactly: snapshots and the
// native self-test compare pixels.
#include "../blend.h"
#include <assert.h>
#include <stdio.h>

static uint64_t state = 0x9e3779b97f4a7c15u;
static uint32_t next(void) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return (uint32_t)(state >> 16);
}

int main(void) {
    for (uint32_t x = 0; x <= 65534; x++)
        assert(div255(x) == x / 255);
    // Every alpha, with random colours and destinations, plus the edges.
    uint32_t dst[67], want[67];
    for (uint32_t alpha = 0; alpha < 256; alpha++)
        for (int round = 0; round < 400; round++) {
            uint32_t color = (next() & 0xffffffu) | alpha << 24;
            bool replace = round % 5 == 0;
            for (int i = 0; i < 67; i++) {
                uint32_t d = round == 1 ? 0 : round == 2 ? 0xffffffffu : next();
                dst[i] = want[i] = d;
                if (replace) want[i] = 0;
                over(&want[i], color, 255);
            }
            over_span(dst, 67, color, replace);
            for (int i = 0; i < 67; i++)
                assert(dst[i] == want[i]);
        }
    uint32_t untouched = 0x12345678u;
    over_span(&untouched, 0, 0xff00ff00u, false);
    assert(untouched == 0x12345678u);
    puts("Span blend matches per-pixel source-over for every alpha, replace and edge value.");
    return 0;
}
