// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "folder.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void drain(struct app *a)
{
    while (a->folder) {
        uint64_t tag; int res; bool more;
        assert(ring_next(a->ring, &tag, &res, &more, true) == 1);
        assert(tag >= 300 && tag < 400);
        folder_event(a, tag, res, more);
    }
}

int main(void)
{
    char dir[] = "/tmp/pear-folder-XXXXXX";
    assert(mkdtemp(dir));
    int fd = open(dir, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    assert(fd >= 0);
    const char *const paths[] = {
        "One.wav", "Two.MP3", "Three.opus", "Four.flac", "Five.m4a", "Six.ogg",
        "skip.m3u", "skip", ".hidden.wav"
    };
    for (size_t i = 0; i < LEN(paths); ++i) {
        int file = openat(fd, paths[i], O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL, 0600);
        assert(file >= 0);
        close(file);
    }
    assert(!symlinkat("One.wav", fd, "alias.wav"));
    assert(!symlinkat(dir, fd, "symlink"));
    assert(!mkfifoat(fd, "pipe.wav", 0600));
    assert(!mkdirat(fd, "nested.wav", 0700));

    static struct app a;
    assert(lists_init(&a));
    a.storage = area_new(MIB, false);
    assert(restrict_self());
    a.ring = ring_open(false);
    assert(a.ring && a.storage.base);
    assert(ring_timeout(a.ring, 5000, 999, false));
    assert(!folder_open(&a, "relative"));
    assert(folder_open(&a, dir));
    folder_free(&a);
    char link[PATH_MAX];
    snprintf(link, sizeof link, "%s/symlink", dir);
    assert(folder_open(&a, link));
    drain(&a);
    assert(!a.tabs[FILES].n);
    for (unsigned i = 0; i < 3; ++i) {
        assert(folder_open(&a, dir));
        drain(&a);
        assert(a.tabs[FILES].n == 6 && a.dirty);
        for (int k = 1; k < a.tabs[FILES].n; ++k)
            assert(strcmp(a.tabs[FILES].songs[k-1].path, a.tabs[FILES].songs[k].path) < 0);
    }
    char name[48];
    for (int i = 0; i < 250; ++i) {
        snprintf(name, sizeof name, "Track-%03d.wav", i);
        int file = openat(fd, name, O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL, 0600);
        assert(file >= 0);
        close(file);
    }
    for (int i = 0; i < 2; ++i) {
        assert(folder_open(&a, dir));
        drain(&a);
        assert(a.tabs[FILES].n == 256);
    }
    for (int i = 0; i < 250; ++i) {
        snprintf(name, sizeof name, "Track-%03d.wav", i);
        assert(!unlinkat(fd, name, 0));
    }
    folder_free(&a);
    lists_close(&a);
    ring_close(a.ring);
    area_free(&a.storage);
    assert(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
    for (size_t i = 0; i < LEN(paths); ++i) assert(!unlinkat(fd, paths[i], 0));
    assert(!unlinkat(fd, "alias.wav", 0));
    assert(!unlinkat(fd, "symlink", 0));
    assert(!unlinkat(fd, "pipe.wav", 0));
    assert(!unlinkat(fd, "nested.wav", AT_REMOVEDIR));
    close(fd);
    assert(!rmdir(dir));
    puts("Flat folder discovery, duplicate suppression, no symlinks and cancellation passed.");
}
