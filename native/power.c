// SPDX-License-Identifier: GPL-3.0-only
#include "gpu_policy.h"
#include <dirent.h>
#include <errno.h>
#include <linux/netlink.h>
#include <stdio.h>
#include <sys/socket.h>
#include <unistd.h>

// Uevents only signal that something changed. Read the aggregate state
// after the charger, battery and USB-C notifications have settled.
enum gpu_source gpu_power_read(void) {
    struct gpu_power power = {0};
    DIR *dir = opendir("/sys/class/power_supply");
    if (!dir) return GPU_UNKNOWN;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (entry->d_name[0] == '.') continue;
        char path[320], supply[4096];
        snprintf(path, sizeof path, "/sys/class/power_supply/%s/uevent", entry->d_name);
        FILE *f = fopen(path, "re");
        if (!f) continue;
        size_t len = fread(supply, 1, sizeof supply - 1, f);
        if (len && !ferror(f)) {
            supply[len] = 0;
            gpu_supply(&power, supply);
        }
        fclose(f);
    }
    closedir(dir);
    return gpu_source_of(power);
}

int gpu_power_listen(void) {
    int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT);
    if (fd < 0) return -1;
    struct sockaddr_nl addr = {.nl_family = AF_NETLINK, .nl_groups = 1};
    if (!bind(fd, (struct sockaddr *)&addr, sizeof addr)) return fd;
    close(fd);
    return -1;
}

// Return 1 for a fresh power reading, 0 for unrelated events, -1 if
// the socket needs replacing. Ignore messages from userspace.
int gpu_power_drain(int fd) {
    int changed = 0;
    for (;;) {
        char data[4096];
        struct sockaddr_nl from = {0};
        socklen_t size = sizeof from;
        ssize_t len = recvfrom(fd, data, sizeof data, MSG_DONTWAIT, (struct sockaddr *)&from, &size);
        if (len < 0) {
            if (errno == EINTR) continue;
            if (errno == ENOBUFS) {
                changed = 1;
                continue;
            }
            return errno == EAGAIN ? changed : -1;
        }
        if (size != sizeof from || from.nl_pid != 0) continue;
        static const char field[] = "\0SUBSYSTEM=power_supply";
        if (memmem(data, len, field, sizeof field)) changed = 1;
    }
}
