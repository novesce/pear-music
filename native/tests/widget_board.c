// SPDX-License-Identifier: GPL-3.0-only
#include "widget_board.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
    assert(widget_page(W_UP_NEXT) == QUEUE && widget_page(W_HISTORY) == HISTORY);
    assert(widget_page(W_FAVORITES) == FAVORITES && widget_page(W_TOOLS) < 0);
    assert(widget_page(-1) < 0 && widget_page(W_COUNT) < 0);
    for (unsigned mask = 0; mask < 1u << W_COUNT; mask++) {
        struct widget_rect r[W_COUNT];
        int count = widget_layout(r, mask, 481, 298);
        for (int i = 0; i < W_COUNT; i++) {
            if (mask & (1u << i)) {
                assert(!r[i].w);
                continue;
            }
            assert(r[i].w >= 230 && r[i].h >= 140);
            assert(r[i].x + r[i].w <= 481 && r[i].y + r[i].h <= 298);
            for (int j = 0; j < i; j++)
                assert(!r[j].w || r[j].x + r[j].w < r[i].x || r[j].y + r[j].h < r[i].y);
            count--;
        }
        assert(count == 0);
    }
    puts("Widget layout, visibility and source lists passed.");
}
