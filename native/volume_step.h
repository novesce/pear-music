// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "controls.h"
#include <math.h>

// One keyboard step per scroll event, positive for louder. Calling command()
// from the tray or popover would also dismiss the main window's open menu.
static inline bool step_volume(struct app *a, double delta) {
    if (!a || delta == 0) return false;
    int percent = a->controls ? a->controls->view.volume_step : 0;
    if (percent < 1 || percent > 20) percent = 5; // Same range and default as volumeStep.
    double next = a->volume + (delta > 0 ? percent : -percent) / 100.0;
    player_action(a, VOLUME, fmax(0, fmin(next, 1)));
    return true;
}
