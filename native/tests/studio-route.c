// SPDX-License-Identifier: GPL-3.0-only
// Only run from studio-pipewire.py with a synthetic output inside bubblewrap.
#include "controls.h"
#include "output.h"
#include "studio.h"
#include "cast.h"
#include "cider.h"
#include "firefox.h"
#include <assert.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
bool cider_meter(const struct app *app) {
    (void)app;
    return false;
}
void cider_feed(struct app *app, const uint8_t bins[28]) {
    (void)app;
    (void)bins;
}
bool cast_busy(const struct app *a) {
    (void)a;
    return false;
}
pid_t firefox_pid(struct firefox *ff) {
    (void)ff;
    return 0;
}
const struct ff_state *firefox_state(struct firefox *ff) {
    (void)ff;
    return NULL;
}
static struct app a;
static struct controls c;
int main(void) {
    if (access("/test.py", R_OK) || !getenv("PULSE_SERVER") ||
        strcmp(getenv("PULSE_SERVER"), "unix:/run/isolated/pulse/native"))
        return 77;
    assert(restrict_self());
    a.storage = area_new(2 * MIB, false);
    a.ring = ring_open(false);
    a.controls = &c;
    assert(a.ring && studio_sync(&a) && !a.studio);
    a.local.automix = MIX_DEFAULTS;
    a.local.automix.enabled = true;
    assert(studio_sync(&a) && a.studio);
    for (int i = 0; i < 5 && !output_overridden(&a); i++) {
        uint64_t tag;
        int res;
        bool more;
        assert(ring_next(a.ring, &tag, &res, &more, true) == 1);
        studio_event(&a, tag, res, more);
        if (!a.studio) fprintf(stderr, "%s\n", a.status);
        assert(a.studio);
    }
    assert(output_overridden(&a) && !strncmp(output_selected(), "pear-studio-", 12));
    a.playing = a.have_song = true;
    c.sheet = STUDIO_SPECTRUM;
    studio_update(&a);
    pear_transition(&a, 1000, true, 70, 60, false);
    a.playing = false;
    studio_update(&a);
    studio_close(&a);
    assert(!output_overridden(&a) && !*output_selected() && !a.studio);
    output_close(&a);
    ring_close(a.ring);
    area_free(&a.storage);
    puts("Native parent spawn, route, play, pause and restore passed.");
}
