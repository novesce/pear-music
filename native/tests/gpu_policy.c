// SPDX-License-Identifier: GPL-3.0-only
#include "gpu_policy.h"
#include <assert.h>
#include <stdio.h>

static void check(struct gpu_power power, enum gpu_source source) {
    assert(gpu_source_of(power) == source);
    struct gpu_adapter list[] = {
        {NULL, VK_PHYSICAL_DEVICE_TYPE_CPU, 0},
        {NULL, VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU, 0},
        {NULL, VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, 0x1002},
        {NULL, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, 0x1002},
        {NULL, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, 0x10de},
        {NULL, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, 0x10de},
    };
    unsigned n = sizeof list / sizeof *list;
    for (unsigned i = 0; i < n; i++) list[i].gpu = (VkPhysicalDevice)(void *)&list[i];
    assert(gpu_preferred_adapter(list, n, source, true) == list);
    const unsigned ac[] = {4, 5, 3, 2, 1};
    const unsigned battery[] = {2, 4, 5, 3, 1};
    const unsigned *order = source == GPU_BATTERY ? battery : ac;
    for (unsigned i = 0; i < n - 1; i++) {
        struct gpu_adapter *best = gpu_preferred_adapter(list, n, source, false);
        assert(best == list + order[i]);
        best->gpu = VK_NULL_HANDLE;
    }
    assert(!gpu_preferred_adapter(list, n, source, false));
}

int main(void) {
    struct gpu_power power = {0};
    check(power, GPU_UNKNOWN);
    gpu_supply(&power, "POWER_SUPPLY_TYPE=Battery\nPOWER_SUPPLY_STATUS=Discharging\nPOWER_SUPPLY_SCOPE=Device\n");
    check(power, GPU_UNKNOWN);
    gpu_supply(&power, "POWER_SUPPLY_TYPE=Mains\nPOWER_SUPPLY_ONLINE=0\n");
    gpu_supply(&power, "POWER_SUPPLY_TYPE=Battery\nPOWER_SUPPLY_STATUS=Full\n");
    check(power, GPU_BATTERY);
    gpu_supply(&power, "POWER_SUPPLY_TYPE=Battery\nPOWER_SUPPLY_STATUS=Discharging\n");
    check(power, GPU_BATTERY);
    gpu_supply(&power, "POWER_SUPPLY_TYPE=USB\nPOWER_SUPPLY_ONLINE=1\nPOWER_SUPPLY_SCOPE=Device\n");
    check(power, GPU_BATTERY);
    gpu_supply(&power, "POWER_SUPPLY_TYPE=Mains\nPOWER_SUPPLY_ONLINE=1\n");
    check(power, GPU_MAINS);
    power = (struct gpu_power){0};
    gpu_supply(&power, "POWER_SUPPLY_TYPE=USB_PD\nPOWER_SUPPLY_ONLINE=1\n");
    check(power, GPU_MAINS);
    puts("Adapter order, retry, pinning, peripheral batteries and charger transitions passed.");
}
