// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "controls.h"

// Calculate in logical surface units. The compositor already accounts for
// monitor DPI. Use only half of the space above a typical laptop window for
// larger controls and keep the other half for more music. Five-point steps
// keep the font cache stable while resizing.
static inline int zoom(const struct app *a) {
    if (!a->controls || !a->scale || !a->controls->view.zoom) return 100;
    int w = a->width / a->scale, h = a->height / a->scale;
    const struct preferences *p = &a->controls->view;
    if (a->mini) return p->zoom < 100 ? p->zoom : 100;
    int z = p->zoom;
    if (p->auto_scale && z == 100) {
        int room = w / 16 < h / 9 ? w / 16 : h / 9;
        if (room > 100) z += ((room - 100 + 5) / 10) * 5;
        if (z > 200) z = 200;
    }
    int limit = w * 100 / 800 < h * 100 / 560 ? w * 100 / 800 : h * 100 / 560;
    if (limit < 75) limit = 75;
    return z < limit ? z : limit;
}

// Measure once per row. Use these same bounds for art, labels, scrolling,
// pointer targets and prefetch. Share fractional pixels between the gutters.
struct tile_grid {
    int columns, size, span;
};
static inline struct tile_grid tile_grid(int width, int gap, int target, int largest, int available) {
    if (width < 1) width = 1;
    int columns = (width + gap + (target + gap) / 2) / (target + gap);
    if (columns < 1) columns = 1;
    if ((width + gap) / columns - gap > largest) columns++;
    if (available > 0 && columns > available) columns = available;
    int size = (width + gap) / columns - gap;
    int span = width;
    if (size > largest) {
        size = largest;
        span = columns * (size + gap) - gap;
    }
    return (struct tile_grid){columns, size, span};
}
static inline int tile_left(struct tile_grid grid, int index) {
    return grid.columns > 1 ? index * (grid.span - grid.size) / (grid.columns - 1) : 0;
}
