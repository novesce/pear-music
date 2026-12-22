// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "folder.h"
#include "sys.h"
#include <dirent.h>
#include <fcntl.h>
#include <linux/sched.h>
#include <poll.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>

enum { OPEN_DIR = 300, SCAN_PID, CHECK_START, BATCH = 4 };

// getdents64 has no io_uring opcode. A short-lived, low-priority worker
// publishes a bounded result via shared memory. No filenames cross a shell,
// no directory traversal, no socket protocol or blocking work on the UI.
struct listing {
    _Atomic unsigned ready;
    unsigned n;
    char names[LIST_MAX][NAME_MAX + 1];
};

struct folder {
    struct listing listing;
    char path[PATH_MAX];
    size_t size, guard;
    int dir, pidfd;
    pid_t pid;
    unsigned checked, busy;
    bool valid[LIST_MAX];
};

static void drop(struct ring *r, int fd) {
    if (fd >= 0 && !ring_close_fd(r, fd)) close(fd);
}

static void reap(struct app *a, bool stop) {
    struct folder *f = a->folder;
    if (f->pid <= 0) return;
    if (stop) pear_syscall6(SYS_pidfd_send_signal, f->pidfd, SIGKILL, 0, 0, 0, 0);
    if (!ring_reap(a->ring, f->pid))
        while (waitpid(f->pid, NULL, 0) < 0 && errno == EINTR) {
        }
    drop(a->ring, f->pidfd);
    f->pidfd = -1;
    f->pid = 0;
}

void folder_free(struct app *a) {
    struct folder *f = a->folder;
    if (!f) return;
    for (unsigned i = OPEN_DIR; i < CHECK_START + BATCH; ++i)
        ring_unwatch(a->ring, i);
    reap(a, true);
    drop(a->ring, f->dir);
    munmap((char *)f - f->guard, f->size);
    a->folder = NULL;
}

bool folder_open(struct app *a, const char *absolute) {
    if (!a->ring || !absolute || *absolute != '/') return false;
    size_t n = strnlen(absolute, PATH_MAX);
    if (n >= PATH_MAX - 2) return false;
    folder_free(a);
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) return false;
    size_t p = (size_t)page, size = (sizeof(struct folder) + p - 1) / p * p + 2 * p;
    char *base = mmap(NULL, size, PROT_NONE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) return false;
    if (mprotect(base + p, size - 2 * p, PROT_READ | PROT_WRITE) < 0) {
        munmap(base, size);
        return false;
    }
    struct folder *f = a->folder = (void *)(base + p);
    f->dir = f->pidfd = -1;
    f->size = size;
    f->guard = p;
    memcpy(f->path, absolute, n);
    if (absolute[n - 1] != '/') f->path[n++] = '/';
    f->path[n] = 0;
    if (ring_open_local(a->ring, f->path, true, OPEN_DIR)) return true;
    folder_free(a);
    return false;
}

// Linux getdents64 layout. A libc dirent need not be the kernel ABI.
struct kernel_entry {
    uint64_t ino;
    int64_t off;
    uint16_t d_reclen;
    uint8_t d_type;
    char d_name[];
};
_Static_assert(offsetof(struct kernel_entry, d_name) == 19, "getdents64 entry");

static bool collect(int fd, struct listing *out) {
    _Alignas(8) char buf[16384];
    while (out->n < LIST_MAX) {
        long n = pear_syscall6(SYS_getdents64, fd, (long)buf, sizeof buf, 0, 0, 0);
        if (n == -EINTR) continue;
        if (n < 0) return false;
        if (!n) break;
        for (size_t offset = 0; offset < (size_t)n && out->n < LIST_MAX;) {
            const size_t fixed = offsetof(struct kernel_entry, d_name);
            if ((size_t)n - offset <= fixed) return false;
            struct kernel_entry *de = (void *)(buf + offset);
            if (de->d_reclen <= fixed || de->d_reclen > (size_t)n - offset) return false;
            offset += de->d_reclen;
            if ((de->d_type != DT_REG && de->d_type != DT_UNKNOWN) || de->d_name[0] == '.') continue;
            size_t size = strnlen(de->d_name, de->d_reclen - fixed);
            if (size == de->d_reclen - fixed || size > NAME_MAX || !local_supported(de->d_name)) continue;
            memcpy(out->names[out->n++], de->d_name, size + 1);
        }
    }
    atomic_store_explicit(&out->ready, 1, memory_order_release);
    return true;
}

static bool start(struct app *a) {
    struct folder *f = a->folder;
    struct ring *ring = a->ring;
    int dir = f->dir;
    int pidfd = -1;
    struct clone_args c = {.flags = CLONE_PIDFD, .pidfd = (uintptr_t)&pidfd, .exit_signal = SIGCHLD};
    pid_t parent = getpid();
    long rc = pear_syscall6(SYS_clone3, (long)&c, sizeof c, 0, 0, 0, 0);
    if (rc < 0) return false;
    if (!rc) {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || parent != getppid() ||
            (dir != 3 && pear_syscall6(SYS_dup3, dir, 3, 0, 0, 0, 0) < 0) ||
            pear_syscall6(SYS_close_range, 4, UINT_MAX, 0, 0, 0, 0) < 0)
            _exit(1);
        ring_pin_worker(ring);
        pear_syscall6(SYS_setpriority, 0, 0, 5, 0, 0, 0);
        _exit(collect(3, &f->listing) ? 0 : 1);
    }
    f->pid = (pid_t)rc;
    f->pidfd = pidfd;
    return ring_watch(a->ring, pidfd, POLLIN, SCAN_PID, false);
}

static int compare(const void *a, const void *b) { return strcmp(a, b); }

static int compare_path(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void append(struct app *a) {
    struct folder *f = a->folder;
    struct list *l = &a->tabs[FILES];
    size_t prefix = strlen(f->path);
    // Directory entries are sorted and unique. Only look up paths already
    // in Files, which may have come from other directories or the CLI.
    size_t n = 0;
    const char **existing = l->n ? malloc((size_t)l->n * sizeof *existing) : NULL;
    if (l->n && !existing) return;
    for (int i = 0; i < l->n; ++i)
        if (l->songs[i].path) existing[n++] = l->songs[i].path;
    if (n) qsort(existing, n, sizeof *existing, compare_path);
    for (unsigned i = 0; i < f->listing.n && l->n < LIST_MAX; ++i) {
        const char *name = f->listing.names[i];
        if (!f->valid[i] || strlen(name) + prefix >= PATH_MAX) continue;
        strcpy(f->path + prefix, name);
        const char *path = f->path;
        if (!n || !bsearch(&path, existing, n, sizeof *existing, compare_path)) add_local(a, path);
    }
    free(existing);
    a->dirty = true;
}

void folder_event(struct app *a, uint64_t tag, int res, bool more) {
    (void)more;
    struct folder *f = a->folder;
    if (!f) return;
    if (tag == OPEN_DIR) {
        f->dir = res;
        if (res < 0 || !start(a)) folder_free(a);
        return;
    }
    if (tag == SCAN_PID) {
        reap(a, res < 0);
        if (res < 0 || !atomic_load_explicit(&f->listing.ready, memory_order_acquire) ||
            f->listing.n > LIST_MAX) {
            folder_free(a);
            return;
        }
        qsort(f->listing.names, f->listing.n, sizeof f->listing.names[0], compare);
    } else if (tag >= CHECK_START && tag < CHECK_START + BATCH && f->busy) {
        f->valid[f->checked + tag - CHECK_START] = res == 1;
        if (--f->busy) return;
        f->checked += BATCH;
    } else
        return;
    if (f->checked >= f->listing.n) {
        append(a);
        folder_free(a);
        return;
    }
    for (unsigned i = 0; i < BATCH && f->checked + i < f->listing.n; ++i) {
        if (!ring_regular(a->ring, f->dir, f->listing.names[f->checked + i], CHECK_START + i)) {
            folder_free(a);
            return;
        }
        ++f->busy;
    }
}
