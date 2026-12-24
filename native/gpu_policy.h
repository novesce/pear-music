// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdbool.h>
#include <string.h>
#include <vulkan/vulkan_core.h>

// Follow NAP's power-aware policy. Ignore peripheral batteries and
// prefer mains if the laptop briefly discharges while plugged in.
struct gpu_power {
    bool mains, discharging;
};

static inline void gpu_supply(struct gpu_power *p, const char *supply) {
    if (strstr(supply, "POWER_SUPPLY_SCOPE=Device\n")) return;
    if (strstr(supply, "POWER_SUPPLY_TYPE=Mains\n") && strstr(supply, "POWER_SUPPLY_ONLINE=1\n"))
        p->mains = true;
    if (strstr(supply, "POWER_SUPPLY_TYPE=Battery\n") &&
        strstr(supply, "POWER_SUPPLY_STATUS=Discharging\n"))
        p->discharging = true;
}

// Avernella's discrete-first order on AC. Preserve loader order for ties.
// CPU Vulkan implementations remain available by explicit request only.
static inline unsigned gpu_rank(VkPhysicalDeviceType type, uint32_t vendor, struct gpu_power power) {
    switch (type) {
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
        return power.discharging && !power.mains ? 5 : 2;
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
        return vendor == 0x10de ? 4 : 3;
    case VK_PHYSICAL_DEVICE_TYPE_CPU:
        return 0;
    default:
        return 1;
    }
}
