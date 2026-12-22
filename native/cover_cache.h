// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stddef.h>
#include <stdint.h>

// Only the artwork thread accesses this index and the JPEG scratch buffer.
enum { COVER_SLOTS = 512, COVER_BYTES = 128 * 1024 };
struct cover_entry {
    unsigned char key[32];
    int64_t saved;
    uint32_t size, crc;
};
struct cover_store {
    int fd;
    unsigned epoch;
    struct cover_entry index[COVER_SLOTS];
    unsigned char jpeg[COVER_BYTES];
};
void cover_store_open(struct cover_store *, const char *dir, unsigned epoch);
void cover_store_clear(const char *dir);
void cover_store_hint(struct cover_store *, const char *url);
size_t cover_store_read(struct cover_store *, const char *url);
void cover_store_save(struct cover_store *, const char *url, const unsigned char *data, size_t len);
// Nonzero means defer until a later user redraw, without automatic retries.
unsigned cover_cooldown(long status, int64_t retry_after);
