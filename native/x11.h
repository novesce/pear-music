// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Optional X11 transport for the existing CPU compositor.
struct x11;
struct xevent {
    enum { X_REDRAW, X_RESIZE, X_POINT, X_LEAVE, X_BUTTON, X_KEY, X_FOCUS, X_CLOSE } kind;
    int x, y;
    unsigned button, mods, sym;
    bool down;
};
struct x11 *x11_open(unsigned w, unsigned h, int *fd);
bool x11_next(struct x11 *, struct xevent *);
void x11_size(struct x11 *, unsigned w, unsigned h, bool mini);
void x11_visible(struct x11 *, bool);
uint32_t *x11_pixels(struct x11 *, unsigned w, unsigned h);
void x11_present(struct x11 *, const int32_t *damage);
void x11_close(struct x11 *);
