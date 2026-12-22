// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_DESKTOP_H
#define PEAR_DESKTOP_H
#include <stdbool.h>
#include <stdint.h>

struct app;
struct desktop;
enum { DESKTOP_START = 15100, DESKTOP_END = 15179 };

enum desktop_pick_kind {
    PICK_NONE,
    PICK_MUSIC_FOLDER,
    PICK_LYRICS_FILE,
    PICK_SETTINGS_IMPORT,
    PICK_SETTINGS_EXPORT,
    PICK_REPLAY_CARD
};

struct desktop *desktop_open(struct app *a);
void desktop_event(struct desktop *d, uint64_t tag, int res, bool more);
void desktop_update(struct desktop *d);
void desktop_close(struct desktop *d);
void desktop_notify(struct desktop *d, const char *title, const char *body, const char *icon_hint);
bool desktop_pick_file(struct desktop *d, enum desktop_pick_kind kind);
// Returns 0=unknown, 1=prefer-dark, 2=prefer-light (XDG portal color-scheme).
int desktop_color_scheme(const struct desktop *d);
// Returns true and writes 0xAARRGGBB into *out_argb if the XDG portal advertised
// a valid org.freedesktop.appearance accent-color (ddd) in [0, 1].
bool desktop_accent_color(const struct desktop *d, uint32_t *out_argb);
// Pure helper to validate and pack an XDG portal (r, g, b) double triple into 0xAARRGGBB.
bool desktop_parse_accent_rgb(double r, double g, double b, uint32_t *out_argb);
bool desktop_inhibiting(const struct desktop *d);
const char *desktop_status(const struct desktop *d);
#endif
