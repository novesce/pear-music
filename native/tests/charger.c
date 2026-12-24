// SPDX-License-Identifier: GPL-3.0-only
// Replaces power.c only in the Wayland hybrid smoke test. The real ring,
// drivers, window, swapchains and event dispatch stay in the path.
#include "gpu_policy.h"
#include <sys/timerfd.h>
#include <unistd.h>

static enum gpu_source source = GPU_MAINS;

enum gpu_source gpu_power_read(void) { return source; }

int gpu_power_listen(void) {
    int fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    struct itimerspec cycle = {.it_value.tv_sec = 1, .it_interval.tv_sec = 2};
    if (fd < 0) return -1;
    if (timerfd_settime(fd, 0, &cycle, NULL)) {
        close(fd);
        return -1;
    }
    return fd;
}

int gpu_power_drain(int fd) {
    uint64_t ticks;
    if (read(fd, &ticks, sizeof ticks) != sizeof ticks) return -1;
    if (source == GPU_MAINS) source = GPU_BATTERY;
    else {
        source = GPU_MAINS;
        struct itimerspec stop = {0};
        if (timerfd_settime(fd, 0, &stop, NULL)) return -1;
    }
    return 1;
}
