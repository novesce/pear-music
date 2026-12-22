// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "app.h"

// Bit positions persist in settings. Fold the remaining cards into the
// available space, giving an odd last card the whole row.
enum widget { W_UP_NEXT, W_TOOLS, W_HISTORY, W_FAVORITES, W_COUNT };
struct widget_rect {
    int x, y, w, h;
};
static inline int widget_page(int widget) {
    switch (widget) {
    case W_UP_NEXT: return QUEUE;
    case W_HISTORY: return HISTORY;
    case W_FAVORITES: return FAVORITES;
    default: return -1;
    }
}
static inline int widget_layout(struct widget_rect cards[W_COUNT], unsigned hidden, int w, int h) {
    int n = 0, index = 0;
    for (int i = 0; i < W_COUNT; i++) n += !(hidden & (1u << i));
    int gap = 14, half = (w - gap) / 2, row = n > 2 ? (h - gap) / 2 : h;
    for (int i = 0; i < W_COUNT; i++) {
        cards[i] = (struct widget_rect){0};
        if (hidden & (1u << i)) continue;
        bool full = index % 2 == 0 && index + 1 == n;
        cards[i] = (struct widget_rect){index % 2 * (half + gap), index / 2 * (row + gap),
                                        full ? w : half, row};
        index++;
    }
    return n;
}
