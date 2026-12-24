// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdbool.h>
#include <string.h>
#include <vulkan/vulkan_core.h>

enum gpu_source { GPU_UNKNOWN, GPU_MAINS, GPU_BATTERY };
enum gpu_source gpu_power_read(void);
int gpu_power_listen(void);
int gpu_power_drain(int fd);

// Follow NAP's power-aware policy. Ignore peripheral batteries and
// prefer mains if the laptop briefly discharges while plugged in.
struct gpu_power {
    bool online, offline, discharging, charging, battery;
};

static inline void gpu_supply(struct gpu_power *p, const char *supply) {
    if (strstr(supply, "POWER_SUPPLY_SCOPE=Device\n")) return;
    if (strstr(supply, "POWER_SUPPLY_TYPE=Mains\n") || strstr(supply, "POWER_SUPPLY_TYPE=USB")) {
        if (strstr(supply, "POWER_SUPPLY_ONLINE=1\n")) p->online = true;
        if (strstr(supply, "POWER_SUPPLY_ONLINE=0\n")) p->offline = true;
    }
    if (strstr(supply, "POWER_SUPPLY_TYPE=Battery\n")) {
        p->battery = true;
        if (strstr(supply, "POWER_SUPPLY_STATUS=Discharging\n")) p->discharging = true;
        if (strstr(supply, "POWER_SUPPLY_STATUS=Charging\n")) p->charging = true;
    }
}

static inline enum gpu_source gpu_source_of(struct gpu_power p) {
    if (p.online || p.charging) return GPU_MAINS;
    if (p.discharging || (p.offline && p.battery)) return GPU_BATTERY;
    return GPU_UNKNOWN;
}

// Adapted from novesce/avernella, src/render/vk_adapter.h (GPL-3.0-or-later).
// All compatible Pear adapters have descriptor heaps. Keep loader order on
// ties, skip failed opens, and allow CPU Vulkan only by explicit request.
struct gpu_adapter {
    VkPhysicalDevice gpu;
    VkPhysicalDeviceType type;
    uint32_t vendor;
};

static inline struct gpu_adapter *gpu_preferred_adapter(struct gpu_adapter *list, uint32_t count,
                                                        enum gpu_source source, bool pinned) {
    struct gpu_adapter *best = NULL;
    int best_score = -1;
    for (uint32_t i = 0; i < count; i++) {
        struct gpu_adapter *adapter = &list[i];
        if (!adapter->gpu) continue;
        int score;
        switch (adapter->type) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
            score = adapter->vendor == 0x10de ? 8 : 6;
            break;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
            score = source == GPU_BATTERY ? 10 : 4;
            break;
        case VK_PHYSICAL_DEVICE_TYPE_CPU:
            if (!pinned) continue;
            score = 0;
            break;
        default:
            score = 2;
            break;
        }
        if (pinned) return adapter;
        if (score > best_score) {
            best = adapter;
            best_score = score;
        }
    }
    return best;
}
