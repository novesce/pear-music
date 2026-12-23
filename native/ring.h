// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_RING_H
#define PEAR_RING_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct ring;

// A ring has one owner. Set sqpoll only when trading power for latency.
// A missing peer core or unavailable SQPOLL falls back to deferred submission.
struct ring *ring_open(bool sqpoll);
void ring_close(struct ring *);
int ring_pin_ui(struct ring *);
int ring_pin_worker(struct ring *);
unsigned ring_worker_cores(const struct ring *);
int ring_ui_cpu(const struct ring *);
int ring_sq_cpu(const struct ring *);

// Tags identify outstanding operations and must be unique. The kernel-facing
// cookies are separate, so cancellation never targets a later use of a tag.
// Operations queue without waiting. Poll flags are the POLL* constants.
bool ring_watch(struct ring *, int fd, unsigned mask, uint64_t tag, bool multi);
bool ring_unwatch(struct ring *, uint64_t tag);
// Deliver once on the next submission without arming a kernel timer.
bool ring_defer(struct ring *, uint64_t tag);
bool ring_timeout(struct ring *, unsigned millis, uint64_t tag, bool multi);
// Paths are copied during submission. Keep dst valid until completion or
// ring_close. Files exceeding limit return -EFBIG, short reads retry until EOF.
bool ring_read_file(struct ring *, const char *path, void *dst, size_t limit, uint64_t tag);

// Exclusive creation, mode 0600. Keep src valid until completion or ring_close.
bool ring_create_file(struct ring *, const char *path, const void *src, unsigned n, uint64_t tag);

// Open a directory or regular audio file without following any symlinks.
// Positive completion transfers ownership of a new fd. Cancellation closes it.
bool ring_open_local(struct ring *, const char *path, bool directory, uint64_t tag);
bool ring_regular(struct ring *, int dirfd, const char *name, uint64_t tag);

// Short writes and ordinary sends up to 4096 bytes are copied into a
// per-request buffer. Keep other buffers alive through terminal completion,
// including the notification after a zero-copy send (more = false).
bool ring_send(struct ring *, int fd, const void *data, unsigned n, uint64_t tag, bool zero_copy);
bool ring_write_fd(struct ring *, int fd, const void *src, unsigned n, uint64_t tag);
bool ring_read_fd(struct ring *, int fd, void *dst, unsigned n, uint64_t tag);
bool ring_reap(struct ring *, int pid);
bool ring_close_fd(struct ring *, int fd);

// Keep descriptors, mappings, and atomic words alive until completion.
// Splice uses current file offsets and needs at least one pipe.
bool ring_splice(struct ring *, int src, int dst, unsigned bytes, uint64_t tag);
bool ring_madvise(struct ring *, void *base, unsigned bytes, int advice, uint64_t tag);
bool ring_futex_wait(struct ring *, _Atomic uint32_t *word, uint32_t value, uint64_t tag);
bool ring_futex_wake(struct ring *, _Atomic uint32_t *word, unsigned count, uint64_t tag);

// Multishot socket reads. Consume ring_data() before calling ring_next again.
// Multishot accepts deliver an owned, nonblocking, close-on-exec descriptor.
bool ring_recv(struct ring *, int fd, uint64_t tag);
const void *ring_data(const struct ring *);
bool ring_accept(struct ring *, int fd, uint64_t tag);

// Flush submissions. Returns 1 (event), 0 (nothing ready), -1 (errno).
// res = result or -errno, including -ETIME for timer ticks.
// more is true if the kernel has kept the multishot operation armed.
// Submit queued work before expensive CPU work, without taking a completion.
bool ring_flush(struct ring *);
int ring_next(struct ring *, uint64_t *tag, int *res, bool *more, bool wait);
#endif
