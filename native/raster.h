// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdbool.h>
#include <stddef.h>

// Split row-independent, memory-bound drawing across a few cores: large
// rounded fills, the Discover banner and the staging copy into write-combined
// memory. The calling thread takes part and returns once every row is done,
// so drawing order and pixels are exactly as before.
typedef void raster_fn(void *ctx, int first, int end);

// Start helpers on the CPUs the calling thread may use now. Returns how many
// started; zero leaves every call below running on the caller alone.
unsigned raster_start(unsigned helpers);
void raster_stop(void);
// Wake parked helpers ahead of a frame so the first large job finds them.
void raster_warm(void);
void raster_rows(raster_fn *fn, void *ctx, int rows, size_t row_bytes);
void raster_copy(void *dst, const void *src, size_t bytes);
// Raise the calling thread's CFS priority within RLIMIT_NICE. Child
// processes and threads it creates start again at nice 0.
bool raster_priority(int nice);
