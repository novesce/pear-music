// SPDX-License-Identifier: GPL-3.0-only
// Bounded directory snapshots. A short-lived process owns getdents64 and all
// reads. It runs no plugin code. The UI parses only once the worker exits.
// SYS_getdents64 uses the Linux layout even where libc has no dirent64 alias.
struct cider_dirent {
    uint64_t ino;
    int64_t offset;
    uint16_t d_reclen;
    uint8_t type;
    char d_name[];
};
#include <errno.h>
#include <fcntl.h>
#include <linux/openat2.h>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
struct cider_snapshot {
    struct entry files[512];
    unsigned count, paths, used;
    unsigned char bytes[36 * MIB];
};
static bool metadata(const char *s) {
    return !strcmp(s, "plugin.json") || !strcmp(s, "plugin.yml") || !strcmp(s, "plugin.yaml");
}
static bool has_metadata(int fd) {
    struct stat st;
    return fstatat(fd, "plugin.json", &st, AT_SYMLINK_NOFOLLOW) == 0 ||
           fstatat(fd, "plugin.yml", &st, AT_SYMLINK_NOFOLLOW) == 0 ||
           fstatat(fd, "plugin.yaml", &st, AT_SYMLINK_NOFOLLOW) == 0;
}
static int child_open(int dir, const char *name, bool folder) {
    struct open_how how = {
        .flags = O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC | (folder ? O_DIRECTORY : 0),
        .resolve = RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS | RESOLVE_NO_SYMLINKS | RESOLVE_NO_XDEV};
    return (int)syscall(SYS_openat2, dir, name, &how, sizeof how);
}
static bool snapshot(struct cider_snapshot *s, int dir, const char *prefix, unsigned depth) {
    if (depth > 16) return false;
    _Alignas(16) unsigned char buf[4096];
    for (;;) {
        long count = syscall(SYS_getdents64, dir, buf, sizeof buf);
        if (count <= 0) return count == 0;
        for (long i = 0; i < count;) {
            struct cider_dirent *item = (void *)(buf + i);
            i += item->d_reclen;
            const char *name = item->d_name;
            if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
            if (++s->paths > 512) return false;
            if (*name == '.' || !strcmp(name, "node_modules")) continue;
            struct stat before;
            if (fstatat(dir, name, &before, AT_SYMLINK_NOFOLLOW)) return false;
            bool folder = S_ISDIR(before.st_mode);
            if (!folder && (!S_ISREG(before.st_mode) || before.st_nlink != 1)) return false;
            if (!folder && !metadata(name) && !asset_type(name)) continue;
            // Do not expose package-manager metadata or source trees.
            if (!strcmp(name, "package.json") || !strcmp(name, "package-lock.json")) continue;
            char key[513];
            size_t a = strlen(prefix), b = strlen(name);
            if (a + b + folder > 512) return false;
            memcpy(key, prefix, a);
            memcpy(key + a, name, b + 1);
            if (!safe_path(key)) return false;
            if (folder) {
                key[a + b] = '/';
                key[a + b + 1] = 0;
            }
            int fd = child_open(dir, name, folder);
            struct stat st;
            if (fd < 0 || fstat(fd, &st) || st.st_dev != before.st_dev || st.st_ino != before.st_ino)
                return false;
            if (folder) {
                if (!snapshot(s, fd, key, depth + 1)) return false;
                close(fd);
                continue;
            }
            if (st.st_size < 0 || st.st_size > (off_t)(sizeof s->bytes - s->used) ||
                (script(name) && st.st_size > MAX_JS) || (metadata(name) && st.st_size > MAX_MANIFEST))
                return false;
            struct entry *f = s->files + s->count++;
            strcpy(f->name, key);
            f->size = f->bytes = (unsigned)st.st_size;
            unsigned char *data = s->bytes + s->used;
            f->data = data;
            s->used += f->size;
            for (unsigned offset = 0; offset < f->size;) {
                ssize_t n = read(fd, data + offset, f->size - offset);
                if (n < 1) return false;
                offset += (unsigned)n;
            }
            close(fd);
        }
    }
}
static bool scan(struct app *a, int fd) {
    struct cider *p = a->cider;
    struct cider_snapshot *s =
        mmap(NULL, sizeof *s, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (s == MAP_FAILED) return false;
    p->snapshot = s;
    madvise(s, sizeof *s, MADV_DONTDUMP);
    pid_t owner = getpid(), pid = fork();
    if (pid == 0) {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != owner || dup2(fd, 3) < 0 ||
            syscall(SYS_close_range, 4, UINT_MAX, 0) < 0)
            _exit(1);
        alarm(6);
        int base = 3;
        // A project root may point to its compiled distribution. Never
        // enumerate a checkout when it does not itself have a manifest.
        if (!has_metadata(base)) base = child_open(base, "dist", true);
        if (base < 0 || !has_metadata(base)) _exit(1);
        _exit(snapshot(s, base, "", 0) ? 0 : 1);
    }
    if (pid < 0) return false;
    p->scan_pid = pid;
    p->scan_handle = (int)syscall(SYS_pidfd_open, pid, 0);
    return p->scan_handle >= 0 && ring_watch(a->ring, p->scan_handle, POLLIN, SCAN, false);
}
static bool finish_scan(struct cider *p, bool cancel) {
    struct cider_snapshot *s = p->snapshot;
    if (!s) return false;
    int result = 0;
    bool ok = false;
    if (p->scan_pid > 0) {
        if (cancel) kill(p->scan_pid, SIGKILL);
        pid_t done;
        do {
            done = waitpid(p->scan_pid, &result, 0);
        } while (done < 0 && errno == EINTR);
        ok = !cancel && done == p->scan_pid && WIFEXITED(result) && !WEXITSTATUS(result);
        if (p->scan_handle >= 0) close(p->scan_handle);
    }
    p->scan_pid = 0;
    if (ok) {
        struct entry *meta = NULL;
        for (unsigned i = 0; ok && i < s->count; i++) {
            struct entry *f = s->files + i;
            for (unsigned j = 0; j < i; j++)
                if (!strcasecmp(s->files[j].name, f->name)) ok = false;
            if (metadata(f->name)) {
                if (meta) ok = false;
                meta = f;
            }
            f->crc = crc32(0, f->data, f->size);
        }
        if (ok) ok = package(&p->slots[p->loading_slot], &p->input, s->files, s->count, meta, 0, sizeof s->bytes - s->used);
    }
    munmap(s, sizeof *s);
    p->snapshot = NULL;
    return ok;
}
