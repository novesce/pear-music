// SPDX-License-Identifier: GPL-3.0-only
#include "cover_cache.h"
#include <fcntl.h>
#include <openssl/sha.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

// One sparse file. The first 24 KiB are the index. Fixed offsets bound
// storage, let the kernel fetch unrelated extents together and make clearing
// the entire cache an unlink, including when the old file is still in use.
#define CACHE_NAME "covers-v1"
// Millisecond timestamps keep bursts of downloads in insertion order.
#define MAX_AGE_MS (7LL * 86400000)
unsigned cover_cooldown(long status, int64_t retry_after) {
    if ((status == 429 || status == 503) && retry_after > 0)
        return retry_after > 86400 ? 86400 : (unsigned)retry_after;
    if (status == 429) return 30;
    if (status >= 400 && status < 500 && status != 408 && status != 425) return 300;
    return 0;
}
static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static off_t offset(unsigned i) {
    return sizeof(struct cover_entry) * COVER_SLOTS + (off_t)i * COVER_BYTES;
}
static int directory(const char *dir) {
    if (!dir || *dir != '/') return -1;
    int fd = open(dir, O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW | O_RDONLY);
    struct stat st;
    if (fd >= 0 && (fstat(fd, &st) || st.st_uid != getuid() || (st.st_mode & 0022))) {
        close(fd);
        return -1;
    }
    return fd;
}
void cover_store_clear(const char *dir) {
    int fd = directory(dir);
    if (fd < 0) return;
    unlinkat(fd, CACHE_NAME, 0);
    close(fd);
}
void cover_store_open(struct cover_store *s, const char *dir, unsigned epoch) {
    if (s->fd >= 0) close(s->fd);
    s->fd = -1;
    s->epoch = epoch;
    memset(s->index, 0, sizeof s->index);
    int base = directory(dir);
    if (base < 0) return;
    int fd = openat(base, CACHE_NAME, O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_RDWR, 0600);
    close(base);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
        (st.st_mode & 0077) || st.st_nlink != 1 || st.st_size > offset(COVER_SLOTS) ||
        flock(fd, LOCK_EX | LOCK_NB)) {
        close(fd);
        return;
    }
    s->fd = fd;
    // Adjacent slots need not be related. Only prefetch confirmed hits.
    posix_fadvise(fd, 0, 0, POSIX_FADV_RANDOM);
    if (pread(fd, s->index, sizeof s->index, 0) != sizeof s->index)
        memset(s->index, 0, sizeof s->index);
}
static int lookup(struct cover_store *s, const unsigned char key[32], int64_t now) {
    for (int i = 0; i < COVER_SLOTS; i++) {
        const struct cover_entry *e = &s->index[i];
        if (e->size && e->size <= COVER_BYTES && e->saved <= now && e->saved > now - MAX_AGE_MS &&
            !memcmp(e->key, key, sizeof e->key)) return i;
    }
    return -1;
}
void cover_store_hint(struct cover_store *s, const char *url) {
    unsigned char key[32];
    if (s->fd < 0 || !SHA256((const unsigned char *)url, strlen(url), key)) return;
    int i = lookup(s, key, now_ms());
    if (i >= 0) readahead(s->fd, offset(i), s->index[i].size);
}
size_t cover_store_read(struct cover_store *s, const char *url) {
    unsigned char key[32];
    if (s->fd < 0 || !SHA256((const unsigned char *)url, strlen(url), key)) return 0;
    int i = lookup(s, key, now_ms());
    if (i < 0) return 0;
    struct cover_entry *e = &s->index[i];
    if (pread(s->fd, s->jpeg, e->size, offset(i)) == e->size &&
        crc32(0, s->jpeg, e->size) == e->crc) return e->size;
    e->size = 0;
    return 0;
}
void cover_store_save(struct cover_store *s, const char *url, const unsigned char *data, size_t len) {
    if (s->fd < 0 || !len || len > COVER_BYTES) return;
    struct cover_entry e = {.saved = now_ms(), .size = len, .crc = crc32(0, data, len)};
    if (!SHA256((const unsigned char *)url, strlen(url), e.key)) return;
    int slot = 0;
    for (int i = 0; i < COVER_SLOTS; i++) {
        const struct cover_entry *old = &s->index[i];
        if (!memcmp(old->key, e.key, sizeof e.key)) {
            slot = i;
            break;
        }
        if (s->index[slot].size && (old->saved > e.saved || old->saved < s->index[slot].saved))
            slot = i;
    }
    // Commit the index last. A short write or torn record is a cache miss.
    s->index[slot].size = 0;
    if (pwrite(s->fd, data, len, offset(slot)) == (ssize_t)len &&
        pwrite(s->fd, &e, sizeof e, (off_t)slot * sizeof e) == sizeof e)
        s->index[slot] = e;
}
