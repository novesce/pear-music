// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "local.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

// Three seconds of silent mono 8-bit PCM. The test selects mpv's null sink.
static void sample(int fd)
{
    unsigned char wav[44 + 24000] = {
        'R','I','F','F',0xe4,0x5d,0,0,'W','A','V','E','f','m','t',' ',
        16,0,0,0,1,0,1,0,0x40,0x1f,0,0,0x40,0x1f,0,0,1,0,8,0,
        'd','a','t','a',0xc0,0x5d,0,0
    };
    memset(wav + 44, 128, 24000);
    assert(write(fd, wav, sizeof wav) == (ssize_t)sizeof wav);
}

static void next(struct app *a)
{
    uint64_t tag;
    int result;
    bool more;
    assert(ring_next(a->ring, &tag, &result, &more, true) == 1);
    if (tag == TEST_END) {
        fprintf(stderr, "Timed out waiting for mpv. %s\n", a->status);
        abort();
    }
    assert(tag >= MPV_READ && tag <= MPV_EXIT);
    local_event(a, tag, result, more);
    if (!a->local.pid && !a->local.opening && !a->auto_advance) {
        fprintf(stderr, "mpv IPC failed. %s (tag=%llu, result=%d)\n", a->status,
                (unsigned long long)tag, result);
        abort();
    }
}

int main(void)
{
    char path[] = "/tmp/pear-quote-\"-XXXXXX.wav";
    int fd = mkstemps(path, 4);
    assert(fd >= 0);
    sample(fd);
    close(fd);
    static struct app a;
    assert(restrict_self());
    a.ring = ring_open(false);
    assert(a.ring);
    local_init(&a);
    a.local.muted_test = true;
    a.volume = .25;
    assert(ring_timeout(a.ring, 6000, TEST_END, false));
    assert(!local_play(&a, "https://example.invalid/test.wav"));
    assert(!local_play(&a, "/tmp/no.m3u"));
    char alias[128];
    snprintf(alias, sizeof alias, "%s.link.wav", path);
    assert(!symlink(path, alias));
    assert(local_play(&a, alias));
    uint64_t tag;
    int result;
    bool more;
    assert(ring_next(a.ring, &tag, &result, &more, true) == 1);
    assert(tag == MPV_EXIT && result == -ELOOP);
    local_event(&a, tag, result, more);
    assert(!a.pending && !a.playing && !a.local.pid);
    assert(!unlink(alias));
    assert(local_play(&a, path));
    while (a.pending || !a.playing || a.duration < 2.9) next(&a);
    local_control(&a, "pause", 0);
    while (a.playing) next(&a);
    local_control(&a, "volume", .1);
    local_control(&a, "seek", 1.25);
    while (a.position < 1.2) next(&a);
    assert(!a.playing && a.position < 1.35);
    local_control(&a, "toggle", 0);
    while (!a.playing || a.position < 1.4) next(&a);
    local_stop(&a);
    assert(!a.auto_advance && !a.playing);
    assert(local_play(&a, path));
    assert(local_play(&a, path));
    while (!a.playing || !a.duration) next(&a);
    local_control(&a, "seek", 2.65);
    while (!a.auto_advance) next(&a);
    assert(!a.playing && !a.local.pid);
    local_free(&a);
    ring_close(a.ring);
    assert(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
    assert(!unlink(path));
    puts("Local null-output playback, pause, seek, restart, EOF and reaping passed.");
}
