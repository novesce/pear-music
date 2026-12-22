// SPDX-License-Identifier: GPL-3.0-only
// Only run from studio-pipewire.py with a synthetic output inside bubblewrap.
#include "controls.h"
#include "output.h"
#include "studio.h"
#include "cast.h"
#include "cider.h"
#include "firefox.h"
#include <assert.h>
#include <signal.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <sys/prctl.h>
#include <sys/wait.h>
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
static uint64_t pump(void) {
    uint64_t tag;
    int res;
    bool more;
    for (;;) {
        assert(ring_next(a.ring, &tag, &res, &more, true) == 1);
        if (tag >= STUDIO_NOTICE && tag < STUDIO_END) {
            studio_event(&a, tag, res, more);
            if (!a.studio) fprintf(stderr, "%s\n", a.status);
            assert(a.studio);
            return tag;
        }
        assert(tag >= OUTPUT_DATA && tag < OUTPUT_END);
        if (output_event(&a, tag, res, more)) return tag;
    }
}
// This disposable sink exists only for the lifetime of our pw-cli child.
// Leave the namespace's synthetic default alive throughout the test.
static pid_t plug(void) {
    pid_t owner = getpid(), child = fork();
    assert(child >= 0);
    if (!child) {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != owner) _exit(1);
        execl("/usr/bin/pw-cli", "pw-cli", "-m", "create-node", "adapter",
              "{ factory.name=support.null-audio-sink node.name=studio-test "
              "node.description=studio-test media.class=Audio/Sink audio.position=[ FL FR ] "
              "node.virtual=true object.linger=false priority.session=-100 }", (char *)NULL);
        _exit(1);
    }
    return child;
}
static void unplug(pid_t child) {
    assert(child > 1 && !kill(child, SIGKILL) && waitpid(child, NULL, 0) == child);
    while (output_overridden(&a)) pump();
    assert(a.studio && strstr(studio_status(&a), "Reconnecting"));
    assert(!strcmp(output_selected(), "studio-test"));
}
static void reconnect(void) {
    pid_t device = plug();
    for (int i = 0; i < 30 && output_count(&a) == 1; ++i) {
        usleep(30000);
        assert(output_refresh(&a));
        pump();
    }
    assert(output_count(&a) == 2 && output_select(&a, 1, 0));
    assert(!strcmp(output_selected(), "studio-test"));
    assert(studio_sync(&a));
    while (!output_overridden(&a)) pump();
    char name[48];
    COPY(name, output_selected());
    a.studio_delay_ms = 500;
    c.spectrum[2] = 42;
    unplug(device);
    assert(!a.studio_delay_ms && !c.spectrum[2]);
    pear_transition(&a, 0);
    studio_update(&a);
    // The first retry still has no device. It must not use the default.
    assert(pump() == STUDIO_RETRY);
    assert(pump() == STUDIO_NOTICE && !output_overridden(&a));
    device = plug();
    while (!output_overridden(&a)) pump();
    assert(!strcmp(name, output_selected()) && !a.playing && !a.volume);
    unplug(device);
    // An explicit output change during backoff wins over reconnection.
    assert(output_select(&a, 0, 0));
    studio_update(&a);
    assert(!a.studio && !output_overridden(&a) && !*output_selected());
}
int main(void) {
    if (access("/test.py", R_OK) || !getenv("PULSE_SERVER") ||
        !access("/dev/snd", F_OK) || !getenv("PIPEWIRE_RUNTIME_DIR") ||
        strcmp(getenv("PIPEWIRE_RUNTIME_DIR"), "/run/isolated") ||
        strcmp(getenv("PULSE_SERVER"), "unix:/run/isolated/pulse/native"))
        return 77;
    assert(restrict_self());
    a.storage = area_new(2 * MIB, false);
    a.ring = ring_open(false);
    a.controls = &c;
    assert(a.ring && ring_timeout(a.ring, 8000, TEST_END, false));
    assert(studio_sync(&a) && !a.studio);
    a.local.automix = MIX_DEFAULTS;
    a.local.automix.enabled = true;
    assert(studio_sync(&a) && a.studio);
    while (!output_overridden(&a)) pump();
    assert(output_overridden(&a) && !strncmp(output_selected(), "pear-studio-", 12));
    a.playing = a.have_song = true;
    c.sheet = STUDIO_SPECTRUM;
    studio_update(&a);
    pear_transition(&a, 1000);
    a.playing = false;
    studio_update(&a);
    studio_close(&a);
    assert(!output_overridden(&a) && !*output_selected() && !a.studio);
    reconnect();
    output_close(&a);
    ring_close(a.ring);
    area_free(&a.storage);
    puts("Native parent spawn, routing, pause, unplug, reconnect and manual selection passed.");
}
