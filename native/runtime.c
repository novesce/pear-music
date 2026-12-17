// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "sys.h"
#include <sys/mman.h>
#include <sys/prctl.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <linux/landlock.h>
#include <linux/audit.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>

struct area area_new(size_t n, bool private_data) {
    size_t p = (size_t)sysconf(_SC_PAGESIZE);
    if (!n || !p || p > 1u << 20 || n > SIZE_MAX - 3 * p) return (struct area){0};
    n = (n + p - 1) & ~(p - 1);
    char *base = mmap(NULL, n + 2 * p, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) return (struct area){0};
    if (mprotect(base + p, n, PROT_READ | PROT_WRITE) < 0) {
        munmap(base, n + 2 * p);
        return (struct area){0};
    }
    if (private_data) {
        madvise(base + p, n, MADV_DONTDUMP);
        madvise(base + p, n, MADV_WIPEONFORK);
    } else if (n >= 4 * MIB)
        madvise(base + p, n, MADV_HUGEPAGE);
    return (struct area){base + p, n, 0};
}
void area_free(struct area *a) {
    if (a->base) {
        size_t p = (size_t)sysconf(_SC_PAGESIZE);
        munmap((char *)a->base - p, a->size + 2 * p);
    }
    *a = (struct area){0};
}
void *take(struct area *a, size_t bytes) {
    if (!a->base || !bytes || bytes > a->size - a->used) return NULL;
    char *out = (char *)a->base + a->used;
    a->used += (bytes + 63) & ~(size_t)63;
    return out;
}
void copy_text(char *d, size_t n, const char *s) {
    if (!n) return;
    if (!s) s = "";
    size_t z = strnlen(s, n);
    if (z == n) {
        z--;
        while (z && ((unsigned char)s[z] & 192) == 128)
            z--;
    }
    memmove(d, s, z);
    d[z] = 0;
}
bool data_dirs(struct app *a) {
    const char *h = getenv("HOME"), *data = getenv("XDG_DATA_HOME"), *cache = getenv("XDG_CACHE_HOME");
    if (!h || *h != '/') return false;
    int m = data && *data == '/' ? snprintf(a->root, PATH_MAX, "%s/pear-music", data)
                                 : snprintf(a->root, PATH_MAX, "%s/.local/share/pear-music", h);
    int n = cache && *cache == '/' ? snprintf(a->cache, PATH_MAX, "%s/pear-music", cache)
                                   : snprintf(a->cache, PATH_MAX, "%s/.cache/pear-music", h);
    return m > 0 && n > 0 && m < PATH_MAX - 48 && n < PATH_MAX - 48;
}

// Restrict the app before opening driver or player processes. Do not prevent
// Gecko from installing its own per-process sandbox and content restrictions.
bool restrict_self(void) {
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0) return false;
#if defined(__x86_64__) || defined(__aarch64__)
#if defined(__x86_64__)
#define PEAR_ARCH AUDIT_ARCH_X86_64
#else
#define PEAR_ARCH AUDIT_ARCH_AARCH64
#endif
#define DENY(nr)                                                                                        \
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_##nr, 0, 1),                                                \
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM)
    struct sock_filter f[] = {BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
                              BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, PEAR_ARCH, 1, 0),
                              BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
                              BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
                              DENY(reboot),
                              DENY(init_module),
                              DENY(finit_module),
                              DENY(delete_module),
                              DENY(kexec_load),
                              DENY(swapon),
                              DENY(swapoff),
                              DENY(open_by_handle_at),
                              BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)};
    struct sock_fprog p = {.len = LEN(f), .filter = f};
    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &p) < 0) return false;
#endif
    return true;
}
// The offline player needs Unix sockets for audio but no outgoing TCP.
bool child_allow_only_music(void) {
#if defined(SYS_landlock_create_ruleset) && defined(LANDLOCK_ACCESS_NET_CONNECT_TCP)
    struct landlock_ruleset_attr a = {.handled_access_net = LANDLOCK_ACCESS_NET_BIND_TCP |
                                                            LANDLOCK_ACCESS_NET_CONNECT_TCP};
    long fd = pear_syscall6(SYS_landlock_create_ruleset, (long)&a, sizeof(a), 0, 0, 0, 0);
    if (fd < 0) return fd == -ENOSYS || fd == -EOPNOTSUPP || fd == -EINVAL;
    long rc = pear_syscall6(SYS_landlock_restrict_self, fd, 0, 0, 0, 0, 0);
    close((int)fd);
    return rc == 0;
#else
    return true;
#endif
}

// The linker gives these data their own complete pages (including on 64K
// ARM). Restrict only our immutable text/font assets, never a shared ELF
// segment containing someone else's writable data or a loader relocation.
void protect_assets(void) {
    extern const unsigned char pear_asset_begin[], pear_asset_end[];
    uintptr_t base = (uintptr_t)pear_asset_begin;
    size_t length = (uintptr_t)pear_asset_end - base;
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0 || base % (size_t)page || length % (size_t)page) return;
#if defined(SYS_pkey_alloc) && defined(SYS_pkey_mprotect) && defined(SYS_pkey_free)
    // Read-only even if a thread clears PKRU. Never share the key with the
    // driver's allocations. It lives for the lifetime of the sealed VMA.
    long key = pear_syscall6(SYS_pkey_alloc, 0, 2, 0, 0, 0, 0);
    if (key > 0 && pear_syscall6(SYS_pkey_mprotect, base, length, PROT_READ, key, 0, 0) < 0)
        pear_syscall6(SYS_pkey_free, key, 0, 0, 0, 0, 0);
#endif
#ifdef SYS_mseal
    pear_syscall6(SYS_mseal, base, length, 0, 0, 0, 0);
#endif
}
