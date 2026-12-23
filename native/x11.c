// SPDX-License-Identifier: GPL-3.0-only
#include "x11.h"
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <dlfcn.h>
#include <stdlib.h>

// A Wayland-only installation does not need libX11 at runtime.
#define X_API(F) F(XOpenDisplay) F(XCloseDisplay) F(XCreateSimpleWindow) F(XDestroyWindow) \
    F(XSelectInput) F(XMapRaised) F(XIconifyWindow) F(XStoreName) F(XSetClassHint) \
    F(XSetWMNormalHints) F(XInternAtom) F(XSetWMProtocols) F(XPending) F(XNextEvent) \
    F(XLookupString) F(XResizeWindow) F(XCreateImage) F(XPutImage) F(XFlush)
struct x11 {
    void *lib;
    Display *d;
    Window window;
    Atom protocols, close;
    XImage *image;
#define FIELD(name) __typeof__(&name) name;
    X_API(FIELD)
#undef FIELD
};

void x11_close(struct x11 *x) {
    if (!x) return;
    if (x->image) XDestroyImage(x->image);
    if (x->window) x->XDestroyWindow(x->d, x->window);
    if (x->d) x->XCloseDisplay(x->d);
    if (x->lib) dlclose(x->lib);
    free(x);
}

void x11_size(struct x11 *x, unsigned w, unsigned h, bool mini) {
    XSizeHints hints = {.flags=PMinSize, .min_width=mini ? 820 : 680, .min_height=mini ? 210 : 476};
    if (mini) {
        hints.flags |= PMaxSize;
        hints.max_width = 820;
        hints.max_height = 210;
    }
    x->XSetWMNormalHints(x->d, x->window, &hints);
    x->XResizeWindow(x->d, x->window, w, h);
}

void x11_visible(struct x11 *x, bool show) {
    if (show) x->XMapRaised(x->d, x->window);
    else x->XIconifyWindow(x->d, x->window, DefaultScreen(x->d));
    x->XFlush(x->d);
}

struct x11 *x11_open(unsigned w, unsigned h, int *fd) {
    struct x11 *x = calloc(1, sizeof *x);
    if (!x) return NULL;
    if (!(x->lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL))) goto fail;
#define LOAD(name) if (!(x->name = dlsym(x->lib, #name))) goto fail;
    X_API(LOAD)
#undef LOAD
    if (!(x->d = x->XOpenDisplay(NULL))) goto fail;
    Display *d = x->d;
    x->window = x->XCreateSimpleWindow(d, DefaultRootWindow(d), 0, 0, w, h, 0, 0, 0);
    if (!x->window) goto fail;
    x->XStoreName(d, x->window, "Pear Music");
    XClassHint hint = {"pear-music", "pear-music"};
    x->XSetClassHint(d, x->window, &hint);
    x->protocols = x->XInternAtom(d, "WM_PROTOCOLS", False);
    x->close = x->XInternAtom(d, "WM_DELETE_WINDOW", False);
    x->XSetWMProtocols(d, x->window, &x->close, 1);
    x->XSelectInput(d, x->window, ExposureMask | StructureNotifyMask | FocusChangeMask |
                    EnterWindowMask | LeaveWindowMask | PointerMotionMask | KeyPressMask |
                    ButtonPressMask | ButtonReleaseMask);
    x11_size(x, w, h, false);
    x11_visible(x, true);
    *fd = ConnectionNumber(d);
    return x;
fail:
    x11_close(x);
    return NULL;
}

bool x11_next(struct x11 *x, struct xevent *out) {
    while (x->XPending(x->d)) {
        XEvent e;
        x->XNextEvent(x->d, &e);
        if (e.xany.window != x->window) continue;
        switch (e.type) {
        case Expose: *out = (struct xevent){.kind=X_REDRAW}; break;
        case ConfigureNotify:
            *out = (struct xevent){.kind=X_RESIZE, .x=e.xconfigure.width, .y=e.xconfigure.height};
            break;
        case EnterNotify: *out = (struct xevent){.kind=X_POINT, .x=e.xcrossing.x, .y=e.xcrossing.y}; break;
        case MotionNotify: *out = (struct xevent){.kind=X_POINT, .x=e.xmotion.x, .y=e.xmotion.y}; break;
        case LeaveNotify:
            if (e.xcrossing.state & Button1Mask) continue;
            *out = (struct xevent){.kind=X_LEAVE};
            break;
        case ButtonPress:
        case ButtonRelease:
            *out = (struct xevent){.kind=X_BUTTON, .x=e.xbutton.x, .y=e.xbutton.y,
                                   .button=e.xbutton.button, .down=e.type == ButtonPress};
            break;
        case KeyPress: {
            KeySym sym = NoSymbol;
            char buf[32];
            x->XLookupString(&e.xkey, buf, sizeof buf, &sym, NULL);
            unsigned mask = e.xkey.state;
            *out = (struct xevent){.kind=X_KEY, .sym=sym,
                .mods=!!(mask & ControlMask) + 2*!!(mask & ShiftMask) +
                      4*!!(mask & Mod1Mask) + 8*!!(mask & Mod4Mask)};
            break;
        }
        case FocusIn:
        case FocusOut: *out = (struct xevent){.kind=X_FOCUS, .down=e.type == FocusIn}; break;
        case ClientMessage:
            if (e.xclient.message_type != x->protocols || e.xclient.format != 32 ||
                (Atom)e.xclient.data.l[0] != x->close) continue;
            *out = (struct xevent){.kind=X_CLOSE};
            break;
        default: continue;
        }
        return true;
    }
    return false;
}

uint32_t *x11_pixels(struct x11 *x, unsigned w, unsigned h) {
    if (x->image && (x->image->width != (int)w || x->image->height != (int)h)) {
        XDestroyImage(x->image);
        x->image = NULL;
    }
    if (!x->image) {
        int screen = DefaultScreen(x->d);
        XImage *im = x->XCreateImage(x->d, DefaultVisual(x->d, screen), DefaultDepth(x->d, screen),
                                    ZPixmap, 0, NULL, w, h, 32, 0);
        if (!im) return NULL;
        if (im->bits_per_pixel != 32 || im->bytes_per_line != (int)(4*w) ||
            im->red_mask != 0xff0000 || im->green_mask != 0xff00 || im->blue_mask != 0xff ||
            !(im->data = malloc((size_t)w * h * 4))) {
            XDestroyImage(im);
            return NULL;
        }
        x->image = im;
    }
    return (uint32_t *)x->image->data;
}

void x11_present(struct x11 *x, const int32_t *damage) {
    int left = damage ? damage[0] : 0, top = damage ? damage[1] : 0;
    int right = damage ? damage[2] : x->image->width, bottom = damage ? damage[3] : x->image->height;
    x->XPutImage(x->d, x->window, DefaultGC(x->d, DefaultScreen(x->d)), x->image,
                 left, top, left, top, right - left, bottom - top);
    x->XFlush(x->d);
}
