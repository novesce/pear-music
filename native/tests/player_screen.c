// SPDX-License-Identifier: GPL-3.0-only
#include "player_screen.h"
#include <assert.h>
#include <stdio.h>

static void layout(int w, int h) {
    struct player_layout l = player_layout(w, h);
    assert(l.ax >= 0 && l.ay >= 0 && l.ax + l.art <= w && l.ay + l.art <= h);
    assert(l.ax + l.art <= l.x || l.ay + l.art <= l.bar - 3 * l.unit);
    for (unsigned i = 0; i < LEN(l.buttons); i++) {
        struct hit b = l.buttons[i];
        assert(b.x >= 0 && b.y >= 0 && b.x + b.w <= w && b.y + b.h <= h);
        assert(player_target(&l, b.x + b.w / 2, b.y + b.h / 2).action == b.action);
        for (unsigned j = 0; j < i; ++j) {
            struct hit q = l.buttons[j];
            assert(b.x + b.w <= q.x || q.x + q.w <= b.x || b.y + b.h <= q.y || q.y + q.h <= b.y);
        }
        l.zoom = 125;
        assert(player_target(&l, (b.x + b.w / 2) * 5 / 4, (b.y + b.h / 2) * 5 / 4).action == b.action);
        l.zoom = 100;
    }
    assert(player_target(&l, -1, -1).action == NO_ACTION);
}
int main(void) {
    for (int w = 320; w <= 4096; w += 29)
        for (int h = 280; h <= 2160; h += 31) layout(w, h);
    layout(820, 632);
    layout(1920, 1080);
    layout(1080, 1920);
    layout(3840, 1080);
    assert(player_scale(3840, 2160, 2) == 2);
    assert(player_scale(5120, 2880, 2) == 1);
    assert(player_scale(9000, 3000, 1) == 0);
    assert(player_scale(1920, 0, 1) == 0);
    puts("Full-screen player layout, scaled controls and buffer limits passed.");
}
