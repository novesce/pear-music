// SPDX-License-Identifier: GPL-3.0-only
#include "gpu_policy.h"
#include <assert.h>
#include <stdio.h>

static void check(struct gpu_power power, bool mobile) {
    unsigned geforce = gpu_rank(VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, 0x10de, power);
    unsigned radeon = gpu_rank(VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, 0x1002, power);
    unsigned integrated = gpu_rank(VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, 0x1002, power);
    assert(geforce > radeon);
    assert(mobile ? integrated > geforce : integrated < radeon);
    assert(integrated > gpu_rank(VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU, 0, power));
    assert(!gpu_rank(VK_PHYSICAL_DEVICE_TYPE_CPU, 0, power));
}

int main(void) {
    struct gpu_power power = {0};
    check(power, false);
    gpu_supply(&power, "POWER_SUPPLY_TYPE=Battery\nPOWER_SUPPLY_STATUS=Discharging\nPOWER_SUPPLY_SCOPE=Device\n");
    check(power, false);
    gpu_supply(&power, "POWER_SUPPLY_TYPE=Mains\nPOWER_SUPPLY_ONLINE=0\n");
    gpu_supply(&power, "POWER_SUPPLY_TYPE=Battery\nPOWER_SUPPLY_STATUS=Discharging\n");
    check(power, true);
    gpu_supply(&power, "POWER_SUPPLY_TYPE=Mains\nPOWER_SUPPLY_ONLINE=1\n");
    check(power, false);
    puts("Graphics selection passed for desktop, peripherals, battery and mains.");
}
