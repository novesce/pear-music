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
enum { MAX_HELPERS = 8, SPINS = 256, MIN_BYTES = 384 << 10, BLOCK = 64 << 10 };

// Memory-bound scrolling uses a small team. Extra cores sleep on a
// separate futex until a blur, refraction or lighting pass needs them.
struct team {
    _Atomic uint32_t generation, sleepers;
};
static struct {
    pthread_t thread[MAX_HELPERS];
    unsigned helpers, steady;
    struct team regular, extra;
    int nice;
    bool compute;
    _Atomic bool open, quit, moving, waiting;
    _Atomic int next, inside;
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
       FRAME_UTIL_MIN = 512, SOLO_UTIL_MIN = 768 };

bool raster_priority(int nice) {
#ifdef SYS_sched_setattr
    // SCHED_OTHER (0) with SCHED_FLAG_RESET_ON_FORK: spawned players,
    // converters and threads do not inherit the raised priority.
    struct sched_attr_v1 attr = {.size = 48, .policy = 0, .flags = RESET_ON_FORK, .nice = nice};
    return syscall(SYS_sched_setattr, 0, &attr, 0) == 0;
#else
    (void)nice;
    return false;
#endif
}

// Hint to schedutil on transitions only. Do not lower a user-supplied
// floor, override a utilization ceiling, or depend on permission to renice.
static void motion_floor(bool moving, uint32_t target) {
#if defined(SYS_sched_setattr) && defined(SYS_sched_getattr)
    static _Thread_local bool active, unavailable;
    static _Thread_local uint32_t idle, busy;
    if (unavailable || moving == active) return;
    struct sched_attr_v1 attr = {0};
    if (moving) {
        if (syscall(SYS_sched_getattr, 0, &attr, sizeof attr, 0) || attr.size < sizeof attr ||
            attr.util_min >= target || attr.util_max <= attr.util_min) {
            unavailable = true;
            return;
        }
        idle = attr.util_min;
        busy = attr.util_max < target ? attr.util_max : target;
    }
    attr = (struct sched_attr_v1){.size = sizeof attr,
        .flags = RESET_ON_FORK | KEEP_POLICY | KEEP_PARAMS | UTIL_CLAMP_MIN,
        .util_min = moving ? busy : idle};
    if (syscall(SYS_sched_setattr, 0, &attr, 0)) unavailable = true;
    else active = moving;
#else
    (void)moving;
    (void)target;
#endif
}

static void *helper(void *ctx) {
    struct team *team = ctx;
    raster_priority(pool.nice);
    uint32_t seen = atomic_load(&team->generation);
    for (;;) {
        unsigned spins = 0;
        uint32_t now;
        while ((now = atomic_load_explicit(&team->generation, memory_order_acquire)) == seen) {
            if (atomic_load_explicit(&pool.quit, memory_order_relaxed)) return NULL;
            if (++spins < SPINS) {
                relax();
                continue;
            }
            atomic_fetch_add(&team->sleepers, 1);
            syscall(SYS_futex, &team->generation, FUTEX_WAIT_PRIVATE, seen, NULL, NULL, 0);
            atomic_fetch_sub(&team->sleepers, 1);
            spins = 0;
        }
        seen = now;
        if (atomic_load_explicit(&pool.quit, memory_order_relaxed)) return NULL;
        motion_floor(atomic_load(&pool.moving), FRAME_UTIL_MIN);
        atomic_fetch_add(&pool.inside, 1);
        if (atomic_load(&pool.open) && (team == &pool.regular || pool.compute)) take_part();
        if (atomic_fetch_sub(&pool.inside, 1) == 1 && atomic_load(&pool.waiting))
            syscall(SYS_futex, &pool.inside, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
    }
}

static void signal_team(struct team *team) {
    atomic_fetch_add(&team->generation, 1);
    if (atomic_load(&team->sleepers))
        syscall(SYS_futex, &team->generation, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0);
}

static void wake(bool compute) {
    signal_team(&pool.regular);
    if (compute && pool.helpers > pool.steady) signal_team(&pool.extra);
}

void raster_motion(bool moving) {
    if (atomic_load(&pool.moving) == moving) return;
    atomic_store(&pool.moving, moving);
    // The sole raster thread also handles input and submission. Ask
    // schedutil for 75% capacity during motion, never above util_max.
    motion_floor(moving, pool.helpers ? FRAME_UTIL_MIN : SOLO_UTIL_MIN);
    // The start of the next batch wakes helpers on entry. On exit the last
    // batch may already have finished, so explicitly release a parked helper.
    if (!moving && pool.helpers) wake(true);
}

static unsigned start(unsigned helpers, unsigned steady) {
    if (pool.helpers) return pool.helpers;
    if (helpers > MAX_HELPERS) helpers = MAX_HELPERS;
    atomic_store(&pool.quit, false);
    int nice = 0;
    struct sched_attr_v1 self = {0};
#ifdef SYS_sched_getattr
    if (!syscall(SYS_sched_getattr, 0, &self, sizeof self, 0)) nice = self.nice;
#endif
    pool.nice = nice;
    for (unsigned i = 0; i < helpers; i++) {
        struct team *team = i < steady ? &pool.regular : &pool.extra;
        if (pthread_create(&pool.thread[i], NULL, helper, team)) break;
        pool.helpers++;
    }
    pool.steady = steady < pool.helpers ? steady : pool.helpers;
    return pool.helpers;
}

unsigned raster_start(unsigned helpers) {
    return start(helpers, helpers);
}

unsigned raster_start_auto(unsigned cores) {
    // Reserve package power for the compositor and audio during a fling.
    return start(cores > 6 ? 6 : cores, cores >= 4 ? 2 : 1);
}

void raster_stop(void) {
    raster_motion(false);
    if (!pool.helpers) return;
    atomic_store(&pool.quit, true);
    wake(true);
    for (unsigned i = 0; i < pool.helpers; i++)
        pthread_join(pool.thread[i], NULL);
    pool.helpers = pool.steady = 0;
}

static void run(raster_fn *fn, void *ctx, int rows, size_t row_bytes, bool compute) {
    if (rows <= 0) return;
    if (!pool.helpers || rows < 2 || (size_t)rows * row_bytes < MIN_BYTES) {
        fn(ctx, 0, rows);
        return;
    }
    // Overlay replay already groups 32 scanlines per row. A shelf of new
    // covers can make just a few of those bands expensive. Claim large
    // rows individually, keeping ordinary rows and copy blocks grouped.
    unsigned helpers = compute ? pool.helpers : pool.steady;
    int chunk = rows / (int)((helpers + 1) * 3);
    if (chunk < 1 || row_bytes > BLOCK) chunk = 1;
    pool.compute = compute;
    pool.fn = fn;
    pool.ctx = ctx;
    pool.rows = rows;
    pool.chunk = chunk;
    atomic_store_explicit(&pool.next, 0, memory_order_relaxed);
    atomic_store(&pool.open, true);
    wake(compute);
    take_part();
    // take_part returned after the last chunk was claimed. Close admission
    // before checking inside. A helper that saw open was already counted,
    // and stays counted until all its writes are complete. The sequentially
    // consistent open/inside pair also covers a late wake from an older job.
    atomic_store(&pool.open, false);
    for (unsigned i = 0; i < SPINS; ++i) {
        if (!atomic_load(&pool.inside)) return;
        relax();
    }
    // A slow final band used to burn the UI core at full speed. Publish
    // the waiter first, then recheck so a finishing helper cannot be lost.
    atomic_store(&pool.waiting, true);
    int active;
    while ((active = atomic_load(&pool.inside)) != 0)
        syscall(SYS_futex, &pool.inside, FUTEX_WAIT_PRIVATE, active, NULL, NULL, 0);
    atomic_store(&pool.waiting, false);
}

void raster_rows(raster_fn *fn, void *ctx, int rows, size_t row_bytes) {
    run(fn, ctx, rows, row_bytes, false);
}

void raster_compute(raster_fn *fn, void *ctx, int rows, size_t row_bytes) {
    run(fn, ctx, rows, row_bytes, true);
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
