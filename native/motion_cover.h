// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_MOTION_COVER_H
#define PEAR_MOTION_COVER_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct app;
struct motion_cover;

enum {
    MOTION_COVER_START = 16280,
    MOTION_COVER_END = 16319,
    MOTION_COVER_DIM = 256,
    MOTION_COVER_MAX_FRAMES = 24
};

// Pure helpers (unit-tested).
bool motion_cover_url_valid(const char *url);
bool motion_cover_active_allowed(bool setting_on, bool reduce_motion, bool focused, bool playing);
void motion_cover_ken_burns(double t_sec, float *out_scale, float *out_ox, float *out_oy);

// Lifecycle & io_uring integration.
struct motion_cover *motion_cover_open(struct app *a);
void motion_cover_set_url(struct motion_cover *mc, const char *url);
void motion_cover_update(struct motion_cover *mc);
void motion_cover_event(struct motion_cover *mc, uint64_t tag, int res, bool more);
void motion_cover_close(struct motion_cover *mc);

// Returns current decoded RGBA (ABGR little-endian) frame pixels and dimension if ready,
// or NULL when falling back to static artwork (with optional Ken Burns ambient motion).
const uint32_t *motion_cover_frame(const struct motion_cover *mc, int *out_dim);
// Returns current ambient animation phase in seconds (advances only when allowed).
double motion_cover_phase(const struct motion_cover *mc);
#endif
