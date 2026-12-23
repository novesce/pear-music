// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "glass.h"

struct software_glass;
// The caller advances generation whenever it repaints the backdrop, even
// when the buffer address stays the same. No overlay pixels enter the cache.
struct software_glass *glass_prepare(struct software_glass **cache, const uint32_t *background,
                                     unsigned width, unsigned height, uint64_t generation,
                                     const struct glass_material *material, const struct glass_optics *optics,
                                     const struct lens *lenses, unsigned count);
// Changes on any update to the lighting or footprint of a cached pane.
uint64_t glass_revision(const struct software_glass *);
// Enumerate changed lighting spans, including the old shadow footprint.
typedef void glass_damage_fn(void *ctx, int left, int top, int right, int bottom);
void glass_damage(const struct software_glass *, uint64_t since, glass_damage_fn *, void *ctx);
void glass_free(struct software_glass *cache);
// Complete a span of the premultiplied overlay, including any glass beneath it.
void glass_span(const struct software_glass *, uint32_t *dst, const uint32_t *overlay, const uint32_t *bg,
                size_t offset, size_t length, bool bgr);
