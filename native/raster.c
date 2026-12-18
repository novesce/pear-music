// SPDX-License-Identifier: GPL-3.0-only
#include "raster.h"
#include <limits.h>
#include <linux/futex.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

// Helpers spin briefly between the jobs of one frame, then park on a futex.
// Work below MIN_BYTES is cheaper on one core than waking another.
enum { MAX_HELPERS = 8, SPINS = 1 << 12, MIN_BYTES = 384 << 10, BLOCK = 64 << 10 };

static struct {
    pthread_t thread[MAX_HELPERS];
    unsigned helpers;
    _Atomic uint32_t generation, sleepers;
    _Atomic bool open, quit;
    _Atomic int next, done, inside;
    raster_fn *fn;
    void *ctx;
    int rows, chunk;
} pool;

static inline void relax(void) {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    __asm__ volatile("yield");
#endif
}

// Claim chunks until none are left. The job's fields are stable here: the
// caller only rewrites them after closing the job and seeing inside == 0.
static void take_part(void) {
    for (;;) {
        int i = atomic_fetch_add_explicit(&pool.next, 1, memory_order_relaxed);
        if (i >= (pool.rows + pool.chunk - 1) / pool.chunk) return;
        int first = i * pool.chunk, end = first + pool.chunk;
        if (end > pool.rows) end = pool.rows;
        pool.fn(pool.ctx, first, end);
        atomic_fetch_add_explicit(&pool.done, end - first, memory_order_release);
    }
}

// struct sched_attr through SCHED_ATTR_SIZE_VER1, which adds utilization
// clamps (Linux 5.3).
struct sched_attr_v1 {
    uint32_t size, policy;
    uint64_t flags;
    int32_t nice;
    uint32_t priority;
    uint64_t runtime, deadline, period;
    uint32_t util_min, util_max;
};
enum { RESET_ON_FORK = 1, KEEP_POLICY = 8, KEEP_PARAMS = 16, UTIL_CLAMP_MIN = 32,
       FRAME_UTIL_MIN = 512 };

bool raster_priority(int nice) {
#ifdef SYS_sched_setattr
    // SCHED_OTHER (0) with SCHED_FLAG_RESET_ON_FORK: spawned players,
    // converters and threads do not inherit the raised priority.
    struct sched_attr_v1 attr = {.size = 48, .policy = 0, .flags = RESET_ON_FORK, .nice = nice};
    if (syscall(SYS_sched_setattr, 0, &attr, 0)) return false;
    // A utilization floor of half a core keeps schedutil from clocking down
    // between frames and steers frame threads to big cores on hybrid parts.
    // Optional: kernels without CONFIG_UCLAMP_TASK refuse it.
    attr = (struct sched_attr_v1){.size = sizeof attr,
                                  .flags = RESET_ON_FORK | KEEP_POLICY | KEEP_PARAMS | UTIL_CLAMP_MIN,
                                  .util_min = FRAME_UTIL_MIN};
    syscall(SYS_sched_setattr, 0, &attr, 0);
    return true;
#else
    (void)nice;
    return false;
#endif
}

static void *helper(void *nice) {
    raster_priority((int)(intptr_t)nice);
    uint32_t seen = atomic_load(&pool.generation);
    for (;;) {
        unsigned spins = 0;
        uint32_t now;
        while ((now = atomic_load_explicit(&pool.generation, memory_order_acquire)) == seen) {
            if (atomic_load_explicit(&pool.quit, memory_order_relaxed)) return NULL;
            if (++spins < SPINS) {
                relax();
                continue;
            }
            atomic_fetch_add(&pool.sleepers, 1);
            syscall(SYS_futex, &pool.generation, FUTEX_WAIT_PRIVATE, seen, NULL, NULL, 0);
            atomic_fetch_sub(&pool.sleepers, 1);
            spins = 0;
        }
        seen = now;
        if (atomic_load_explicit(&pool.quit, memory_order_relaxed)) return NULL;
        atomic_fetch_add(&pool.inside, 1);
        if (atomic_load(&pool.open)) take_part();
        atomic_fetch_sub(&pool.inside, 1);
    }
}

static void wake(void) {
    atomic_fetch_add(&pool.generation, 1);
    if (atomic_load(&pool.sleepers))
        syscall(SYS_futex, &pool.generation, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0);
}

unsigned raster_start(unsigned helpers) {
    if (pool.helpers) return pool.helpers;
    if (helpers > MAX_HELPERS) helpers = MAX_HELPERS;
    atomic_store(&pool.quit, false);
    int nice = 0;
    struct sched_attr_v1 self = {0};
#ifdef SYS_sched_getattr
    if (!syscall(SYS_sched_getattr, 0, &self, sizeof self, 0)) nice = self.nice;
#endif
    for (unsigned i = 0; i < helpers; i++) {
        if (pthread_create(&pool.thread[i], NULL, helper, (void *)(intptr_t)nice)) break;
        pool.helpers++;
    }
    return pool.helpers;
}

void raster_stop(void) {
    if (!pool.helpers) return;
    atomic_store(&pool.quit, true);
    wake();
    for (unsigned i = 0; i < pool.helpers; i++)
        pthread_join(pool.thread[i], NULL);
    pool.helpers = 0;
}

void raster_warm(void) {
    if (pool.helpers) wake();
}

void raster_rows(raster_fn *fn, void *ctx, int rows, size_t row_bytes) {
    if (rows <= 0) return;
    if (!pool.helpers || rows < 2 || (size_t)rows * row_bytes < MIN_BYTES) {
        fn(ctx, 0, rows);
        return;
    }
    // A few chunks per thread even out rows of different cost.
    int chunk = rows / (int)((pool.helpers + 1) * 3);
    if (chunk < 1) chunk = 1;
    pool.fn = fn;
    pool.ctx = ctx;
    pool.rows = rows;
    pool.chunk = chunk;
    atomic_store_explicit(&pool.next, 0, memory_order_relaxed);
    atomic_store_explicit(&pool.done, 0, memory_order_relaxed);
    atomic_store(&pool.open, true);
    wake();
    take_part();
    while (atomic_load_explicit(&pool.done, memory_order_acquire) < rows)
        relax();
    atomic_store(&pool.open, false);
    while (atomic_load(&pool.inside))
        relax();
}

struct span {
    unsigned char *dst;
    const unsigned char *src;
    size_t bytes;
};

static void span_part(void *ctx, int first, int end) {
    const struct span *s = ctx;
    size_t lo = (size_t)first * BLOCK, hi = (size_t)end * BLOCK;
    if (hi > s->bytes) hi = s->bytes;
    memcpy(s->dst + lo, s->src + lo, hi - lo);
#if defined(__x86_64__)
    __asm__ volatile("sfence" ::: "memory"); // drain write-combining buffers
#endif
}

void raster_copy(void *dst, const void *src, size_t bytes) {
    struct span s = {dst, src, bytes};
    raster_rows(span_part, &s, (int)((bytes + BLOCK - 1) / BLOCK), BLOCK);
}
