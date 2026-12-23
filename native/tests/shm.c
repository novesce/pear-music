// SPDX-License-Identifier: GPL-3.0-only
// Exercise buffer ownership and damage history without a Wayland display.
#include "../shm.c"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    uint32_t pixels[2];
    struct shm_out s = {.map = pixels};
    s.b[0].pixels = pixels;
    s.b[1].pixels = pixels + 1;
    const int32_t left[] = {1, 50, 30, 75}, right[] = {40, 2, 90, 11}, both[] = {1, 2, 90, 75};

    // Newly allocated buffers need a full paint even on a partial frame.
    assert(soft_next(&s) == pixels);
    assert(!soft_repaint(&s, left));
    s.b[0].valid = s.b[0].busy = true;
    assert(soft_next(&s) == pixels + 1);
    assert(!soft_repaint(&s, left));
    s.b[1].valid = s.b[1].busy = true;
    assert(!soft_next(&s));

    // The compositor releases the newer buffer first. The older buffer
    // must include both changes when it becomes available again.
    released(&s.b[1], NULL);
    assert(soft_next(&s) == pixels + 1);
    assert(!memcmp(soft_repaint(&s, right), right, sizeof right));
    released(&s.b[0], NULL);
    s.b[1].busy = true;
    assert(soft_next(&s) == pixels);
    assert(!memcmp(soft_repaint(&s, right), both, sizeof both));
    assert(!soft_repaint(&s, NULL));
    assert(!s.b[1].valid && !s.b[0].valid);
    puts("Shared buffer release order, damage union and invalidation passed.");
    return 0;
}
