// SPDX-License-Identifier: GPL-3.0-only
// Isolate Pear's two glass compositors from networking and frame pacing.
// A GPU run includes submission, the offscreen transfer and a sync_file
// wait. Only copy out the final frame of each case, outside the timer.
#include "software_glass.h"
#include "vk.h"
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

enum { W = 1920, H = 1080, RUNS = 31 };
static uint32_t bg[W * H], ink[W * H], pixels[W * H];
static struct lens panes[] = {{946, 72, 520, 49, 26, 20, 1, .97f},
                              {1802, 72, 90, 49, 26, 20, 1, .95f},
                              {1540, 613, 350, 420, 32, 20, .8f, 1}};
static const struct glass_optics optics = {
    .refraction = 1, .dispersion = .25f, .specular = 1, .fresnel = 1, .key_y = -1,
    .saturation = 1, .outer_catch = .35f, .shadow = .55f, .rim_width = 1,
    .kf_lobe0 = {1, .17f, 0, .75f}, .kf_lobe1 = {8, .61f, 11, 0}
};

static uint64_t now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}
static int order(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

enum scene { PLAYER, DRAWER, CLEAR, SCROLL, RESIZE };
static void run(struct pear_gpu *gpu, enum scene scene) {
    const char *names[] = {"player", "drawer", "clear", "scroll", "resize"};
    struct software_glass *cache = NULL;
    unsigned look = scene == CLEAR ? 3 : 2, diffusion = scene == CLEAR ? 0 : 72;
    unsigned count = scene == PLAYER || scene == RESIZE ? 2 : 3;
    struct glass_material mat = glass_material(look, diffusion, 97, 2);
    uint64_t elapsed[RUNS], faults[RUNS];
    struct rusage before, after;
    unsigned width = W;
    if (gpu) {
        gpu_glass_optics(gpu, &optics);
        gpu_glass(gpu, look, diffusion, 97, 2);
    }
    for (int i = -4; i < RUNS; i++) {
        width = W - (scene == RESIZE && i % 2 ? 8 : 0);
        bool change = i == -4 || scene != SCROLL;
        ink[72 * W + 930] = i % 2 ? 0xff22aa77 : 0x60241003;
        getrusage(RUSAGE_SELF, &before);
        uint64_t start = now();
        if (gpu) {
            if (!gpu_resize(gpu, width, H)) abort();
            int fd = gpu_draw(gpu, change ? bg : NULL, ink, panes, count);
            if (fd < -1) abort();
            if (fd >= 0) {
                struct pollfd wait = {.fd = fd, .events = POLLIN};
                if (poll(&wait, 1, 5000) != 1 || !(wait.revents & POLLIN)) abort();
                close(fd);
            }
        } else {
            if (!glass_prepare(&cache, bg, width, H, change ? i + 5 : 1, &mat, &optics, panes, count))
                abort();
            glass_span(cache, pixels, ink, bg, 0, width * H, false);
        }
        uint64_t ns = now() - start;
        getrusage(RUSAGE_SELF, &after);
        if (i >= 0) {
            elapsed[i] = ns;
            faults[i] = after.ru_minflt - before.ru_minflt;
        }
    }
    if (gpu && !gpu_readback(gpu, pixels)) abort();
    glass_free(cache);
    uint32_t hash = 2166136261u;
    for (unsigned i = 0; i < width * H; ++i) hash = (hash ^ pixels[i]) * 16777619u;
    qsort(elapsed, RUNS, sizeof *elapsed, order);
    qsort(faults, RUNS, sizeof *faults, order);
    printf("%-6s %8.3f ms median %8.3f ms p95 %5llu minor faults %08x\n", names[scene],
           elapsed[RUNS / 2] * 1e-6, elapsed[RUNS * 95 / 100] * 1e-6,
           (unsigned long long)faults[RUNS / 2], hash);
}

int main(int argc, char **argv) {
    struct pear_gpu *gpu = argc > 1 ? gpu_open(NULL, NULL, argv[1], W, H) : NULL;
    if (argc > 1 && !gpu) return 1;
    for (unsigned i = 0; i < W * H; i++) {
        bg[i] = 0xff000000u | ((i * 0x12345u) & 0xffffffu);
        ink[i] = i % 23 == 0 ? 0xff503440 : i % 3 == 0 ? 0x40100804 : 0;
    }
    for (int s = PLAYER; s <= RESIZE; s++) run(gpu, s);
    if (gpu) gpu_close(gpu);
    return 0;
}
