// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Legacy output: frames drawn by the CPU and handed to the compositor as
// shared memory, for machines where Vulkan is missing or too slow.
struct wl_shm;
struct wl_surface;
struct shm_out;
struct shm_out *soft_open(struct wl_shm *);
bool soft_resize(struct shm_out *, unsigned width, unsigned height);
uint32_t *soft_next(struct shm_out *); // NULL while the compositor holds both buffers
void soft_present(struct shm_out *, struct wl_surface *);
void soft_close(struct shm_out *);
