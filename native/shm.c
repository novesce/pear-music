// SPDX-License-Identifier: GPL-3.0-only
#include "shm.h"
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

struct shm_buffer {
    struct wl_buffer *buffer;
    uint32_t *pixels;
    bool busy, valid;
    int32_t pending[4];
};
struct shm_out {
    struct wl_shm *shm;
    struct shm_buffer b[2];
    void *map;
    size_t bytes;
    int current, next;
};
static void released(void *data, struct wl_buffer *buffer) {
    (void)buffer;
    ((struct shm_buffer *)data)->busy = false;
}
static const struct wl_buffer_listener listener = {.release = released};

struct shm_out *soft_open(struct wl_shm *shm) {
    if (!shm) return NULL;
    struct shm_out *s = calloc(1, sizeof *s);
    if (s) s->shm = shm;
    return s;
}
static void drop(struct shm_out *s) {
    for (int i = 0; i < 2; i++) {
        if (s->b[i].buffer) wl_buffer_destroy(s->b[i].buffer);
        s->b[i] = (struct shm_buffer){0};
    }
    if (s->map) munmap(s->map, s->bytes);
    s->map = NULL;
    s->bytes = 0;
}
bool soft_resize(struct shm_out *s, unsigned w, unsigned h) {
    if (!s || !w || !h || w > 8192 || h > 8192) return false;
    drop(s);
    size_t one = (size_t)w * h * 4;
    int fd = memfd_create("pear-frame", MFD_CLOEXEC);
    if (fd < 0) return false;
    if (ftruncate(fd, (off_t)(2 * one))) {
        close(fd);
        return false;
    }
    void *map = mmap(NULL, 2 * one, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    struct wl_shm_pool *pool = map == MAP_FAILED ? NULL : wl_shm_create_pool(s->shm, fd, (int32_t)(2 * one));
    close(fd);
    if (!pool) {
        if (map != MAP_FAILED) munmap(map, 2 * one);
        return false;
    }
    // A hint only. Ordinary shared pages work on kernels without shmem THP.
#ifdef MADV_HUGEPAGE
    if (one >= (2u << 20)) madvise(map, 2 * one, MADV_HUGEPAGE);
#endif
    s->map = map;
    s->bytes = 2 * one;
    for (int i = 0; i < 2; i++) {
        s->b[i].buffer = wl_shm_pool_create_buffer(pool, (int32_t)(i * one), (int32_t)w, (int32_t)h,
                                                   (int32_t)(w * 4), WL_SHM_FORMAT_XRGB8888);
        s->b[i].pixels = (uint32_t *)((char *)map + i * one);
        wl_buffer_add_listener(s->b[i].buffer, &listener, &s->b[i]);
    }
    wl_shm_pool_destroy(pool);
    s->current = s->next = 0;
    return true;
}
uint32_t *soft_next(struct shm_out *s) {
    if (!s || !s->map) return NULL;
    for (int k = 0; k < 2; k++) {
        int i = (s->next + k) % 2;
        if (!s->b[i].busy) {
            s->current = i;
            return s->b[i].pixels;
        }
    }
    return NULL;
}
const int32_t *soft_repaint(struct shm_out *s, const int32_t *damage) {
    // A compositor can release either buffer first. Never infer its age
    // from the frame number or read from a buffer it still owns.
    for (int i = 0; i < 2; ++i) {
        struct shm_buffer *b = &s->b[i];
        if (!damage) b->valid = false;
        if (!b->valid) continue;
        int32_t *r = b->pending;
        if (!r[2] || damage[0] < r[0]) r[0] = damage[0];
        if (!r[2] || damage[1] < r[1]) r[1] = damage[1];
        if (damage[2] > r[2]) r[2] = damage[2];
        if (damage[3] > r[3]) r[3] = damage[3];
    }
    struct shm_buffer *b = &s->b[s->current];
    return b->valid ? b->pending : NULL;
}
void soft_present(struct shm_out *s, struct wl_surface *surface) {
    struct shm_buffer *b = &s->b[s->current];
    b->busy = true;
    wl_surface_attach(surface, b->buffer, 0, 0);
    int32_t *r = b->pending;
    if (b->valid && r[2])
        wl_surface_damage_buffer(surface, r[0], r[1], r[2] - r[0], r[3] - r[1]);
    else
        wl_surface_damage_buffer(surface, 0, 0, INT32_MAX, INT32_MAX);
    b->valid = true;
    r[2] = r[3] = 0;
    wl_surface_commit(surface);
    s->next = 1 - s->current;
}
void soft_close(struct shm_out *s) {
    if (!s) return;
    drop(s);
    free(s);
}
