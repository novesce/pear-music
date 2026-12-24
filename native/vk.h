// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_VK_H
#define PEAR_VK_H
#include "glass.h"
struct wl_display;
struct wl_surface;
struct pear_gpu;

// NULL display and surface enable readback instead of presentation.
// device can be a device name substring or an exact /dev/dri/{card,renderD}N.
// Include the initial buffer allocation in adapter selection so another
// GPU can take over if presentation or image creation fails.
struct pear_gpu *gpu_open(struct wl_display *, struct wl_surface *, const char *device,
                          unsigned width, unsigned height);
bool gpu_hybrid(const struct pear_gpu *);
bool gpu_integrated(const struct pear_gpu *);
// Prepare while drawing, then switch with exclusive ownership between frames.
// On failure close the candidate and resize the original before drawing.
struct pear_gpu *gpu_prepare_switch(struct wl_display *, struct wl_surface *, bool battery);
bool gpu_switch(struct pear_gpu **current, struct pear_gpu *next, unsigned width, unsigned height);
bool gpu_resize(struct pear_gpu *, unsigned width, unsigned height);
// Use native look indices (0 off, 1 soft, then Regular through Crystal).
// Amounts are percentages, scale is the Wayland buffer scale. The backdrop
// stays on the device when only the material changes.
void gpu_glass(struct pear_gpu *, unsigned look, unsigned diffusion, unsigned intensity, unsigned scale);
void gpu_glass_optics(struct pear_gpu *, const struct glass_optics *);
// Call after resize. A compositor without premultiplied alpha keeps an
// opaque backdrop and returns false. Glyphs and artwork stay opaque.
bool gpu_translucency(struct pear_gpu *, unsigned opacity);
// Input is little-endian RGBA8. Overlay pixels use premultiplied alpha.
// After a successful frame, a NULL background reuses the last uploaded
// backdrop and its blurred result. A newly resized surface needs pixels.
// >=0 is a sync_file for the caller to wait on and close. -1 is complete,
// -2 is fatal, -3 needs resize/recreation and -4 means retry later.
int gpu_draw(struct pear_gpu *, const uint32_t *background, const uint32_t *overlay,
             const struct lens *lenses, unsigned count);
// The overlay remains a full-size row-major image. Only pixels in the
// exclusive rectangle [x0,y0,x1,y1) are read and uploaded. Clip to image
// bounds and retain the previous overlay for empty regions. A NULL region
// or a new background always uploads the entire overlay. With a fade,
// upload its field alongside the background, then vary only its weight.
int gpu_draw_region(struct pear_gpu *, const uint32_t *background, const uint32_t *overlay,
                    const struct lens *lenses, unsigned count, const int32_t region[4],
                    const struct backdrop_fade *fade);
bool gpu_readback(struct pear_gpu *, uint32_t *dst);
void gpu_info_summary(const struct pear_gpu *, char *out, size_t cap);
// Cached host memory sized for the overlay after the last resize, or NULL.
// A renderer may keep its overlay here between draws instead of in its own
// memory: the GPU then reads it in place, all of it, whatever the region.
// Write it only while no draw is in flight; look it up again after resizes.
uint32_t *gpu_ui_memory(struct pear_gpu *);
void gpu_close(struct pear_gpu *);
// Optional direct compositor path. Bind during registry enumeration, then
// finish two display syncs before opening a GPU. One display per client.
struct wl_registry;
void gpu_global(struct wl_registry *, uint32_t name, const char *interface, uint32_t version);
void gpu_direct(bool enable);
void gpu_globals_close(void);
#endif
