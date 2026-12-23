// SPDX-License-Identifier: GPL-3.0-only
#include "ring.h"
#include "sys.h"
#include "topology.h"

#include <fcntl.h>
#include <limits.h>
#include <linux/io_uring.h>
#include <linux/openat2.h>
#include <linux/futex.h>
#include <linux/stat.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/wait.h>

// The SQ has room for every request, its cancellation, and the extra
// OPENAT for each linked read. Never publish an incomplete link chain.
enum { REQUESTS = 64, FILES = 8, DEPTH = 256, CHUNK = 4096,
       SOCKET_BUFS = 16, GROUP = 1, IGNORE = 0 };
enum kind { FREE, POLL_FD, TICK, FILE_IO, RECV, ACCEPT, TRANSFER, DIRECTORY, AUDIO, CHECK_FD, CHECK_NAME, REAP, DROP };
enum phase { EVENT = 1, OPENED, READ, CLOSED };

struct request {
    uint64_t tag, serial;
    unsigned sequence;
    enum kind kind;
    bool cancelled, fixed;
    union {
        struct __kernel_timespec timeout;
        siginfo_t info;
        struct open_how how;
        struct statx st;
    };
    int pid, file_fd;
};

struct file {
    char path[PATH_MAX];
    unsigned char *dst;
    const unsigned char *src;
    unsigned limit, done;
    int error, got;
    bool opened, read;
};

struct ring {
    // Kernel-owned indices live in the mapped queue. This tail is private.
    _Alignas(64) unsigned queued;
    unsigned sq_mask, cq_mask;
    uint64_t serial;
    _Atomic unsigned *sq_head, *sq_tail, *sq_flags, *cq_head, *cq_tail;
    struct io_uring_sqe *entries;
    struct io_uring_cqe *completed;
    void *queues;
    size_t queues_size, entries_size, guard, bytes;
    int fd;
    bool sqpoll, fixed_buffers, stopping, pinned;
    struct topology topo;
    struct request requests[REQUESTS];
    struct file files[FILES];
    struct io_uring_buf_ring *provided;
    int last;
    _Alignas(64) unsigned char small[FILES][CHUNK];
    _Alignas(64) unsigned char net[SOCKET_BUFS][CHUNK];
    _Alignas(64) unsigned char tx[REQUESTS][CHUNK];
};

static int registration(struct ring *r, unsigned op, const void *arg, unsigned n)
{
    return (int)pear_syscall6(SYS_io_uring_register, r->fd, op, (long)arg, n, 0, 0);
}

static void release(struct ring *r)
{
    if (r->queues) munmap(r->queues, r->queues_size);
    if (r->entries) munmap(r->entries, r->entries_size);
    if (r->fd >= 0) pear_syscall6(SYS_close, r->fd, 0, 0, 0, 0, 0);
    if (r->provided) munmap(r->provided, r->guard);
    munmap((char *)r - r->guard, r->bytes);
}

static struct ring *create(int peer)
{
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) { errno = EINVAL; return NULL; }
    size_t span = (sizeof(struct ring) + (size_t)page - 1) / (size_t)page * (size_t)page;
    size_t size = span + (size_t)page * 2;
    char *base = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) return NULL;
    if (mprotect(base + page, span, PROT_READ | PROT_WRITE)) {
        int err = errno;
        munmap(base, size);
        errno = err;
        return NULL;
    }
    struct ring *r = (void *)(base + page);
    r->guard = (size_t)page;
    r->bytes = size;
    r->fd = r->last = -1;
    r->sqpoll = peer >= 0;
    struct io_uring_params p = { .flags = IORING_SETUP_SUBMIT_ALL };
    if (r->sqpoll) {
        p.flags |= IORING_SETUP_SQPOLL | IORING_SETUP_SQ_AFF;
        p.sq_thread_cpu = (unsigned)peer;
        p.sq_thread_idle = 1; // one millisecond, then sleep until kicked
    } else {
        p.flags |= IORING_SETUP_SINGLE_ISSUER | IORING_SETUP_DEFER_TASKRUN |
                   IORING_SETUP_COOP_TASKRUN | IORING_SETUP_TASKRUN_FLAG;
    }
    int rc = (int)pear_syscall6(SYS_io_uring_setup, DEPTH, (long)&p, 0, 0, 0, 0);
    if (rc < 0) { errno = -rc; goto fail; }
    r->fd = rc;
    if (!(p.features & IORING_FEAT_SINGLE_MMAP) || !(p.features & IORING_FEAT_LINKED_FILE)) {
        errno = ENOTSUP;
        goto fail;
    }
    size_t sq_size = p.sq_off.array + p.sq_entries * sizeof(unsigned);
    size_t cq_size = p.cq_off.cqes + p.cq_entries * sizeof(struct io_uring_cqe);
    r->queues_size = sq_size > cq_size ? sq_size : cq_size;
    char *q = mmap(NULL, r->queues_size, PROT_READ | PROT_WRITE,
                   MAP_SHARED, r->fd, IORING_OFF_SQ_RING);
    if (q == MAP_FAILED) goto fail;
    r->queues = q;
    r->entries_size = p.sq_entries * sizeof(struct io_uring_sqe);
    void *sqes = mmap(NULL, r->entries_size, PROT_READ | PROT_WRITE,
                      MAP_SHARED, r->fd, IORING_OFF_SQES);
    if (sqes == MAP_FAILED) goto fail;
    r->entries = sqes;
    r->sq_head = (void *)(q + p.sq_off.head);
    r->sq_tail = (void *)(q + p.sq_off.tail);
    r->sq_flags = (void *)(q + p.sq_off.flags);
    r->sq_mask = *(unsigned *)(q + p.sq_off.ring_mask);
    r->cq_head = (void *)(q + p.cq_off.head);
    r->cq_tail = (void *)(q + p.cq_off.tail);
    r->cq_mask = *(unsigned *)(q + p.cq_off.ring_mask);
    r->completed = (void *)(q + p.cq_off.cqes);
    unsigned *array = (void *)(q + p.sq_off.array);
    for (unsigned i = 0; i < p.sq_entries; ++i) array[i] = i;

    // Direct descriptor slots prevent an interrupted asset open from leaking
    // an fd into the process. Remaining slots hold long-lived multishot watches.
    int descriptors[REQUESTS];
    for (int i = 0; i < REQUESTS; ++i) descriptors[i] = -1;
    rc = registration(r, IORING_REGISTER_FILES, descriptors, REQUESTS);
    if (rc < 0) { errno = -rc; goto fail; }
    struct iovec buffers[FILES*2];
    for (int i = 0; i < FILES; ++i) buffers[i] = (struct iovec){r->small[i], CHUNK};
    for (int i = FILES; i < FILES*2; ++i) buffers[i] = (struct iovec){r->tx[i], CHUNK};
    // A small RLIMIT_MEMLOCK should not disable playback.
    r->fixed_buffers = !registration(r, IORING_REGISTER_BUFFERS, buffers, FILES*2);
    return r;
fail: {
    int err = errno;
    release(r);
    errno = err;
    return NULL;
}
}

struct ring *ring_open(bool sqpoll)
{
    struct ring *r = create(-1);
    if (!r) return NULL;
    if (!topology_probe(r, &r->topo)) {
        int err = errno;
        ring_close(r);
        errno = err;
        return NULL;
    }
    if (sqpoll && r->topo.peer_cpu >= 0) {
        struct ring *dedicated = create(r->topo.peer_cpu);
        if (dedicated) {
            dedicated->topo = r->topo;
            release(r);
            r = dedicated;
        }
    }
    if (r->topo.render_cpu >= 0) {
        registration(r, IORING_REGISTER_IOWQ_AFF, &r->topo.workers, sizeof(r->topo.workers));
        r->pinned = !topology_set(&r->topo.ui);
    }
    return r;
}

int ring_pin_ui(struct ring *r)
{
    if (r->topo.render_cpu < 0) return 0;
    return topology_set(&r->topo.ui);
}

int ring_pin_worker(struct ring *r)
{
    if (r->topo.render_cpu < 0) return 0;
    return topology_set(&r->topo.workers);
}

unsigned ring_worker_cores(const struct ring *r) { return r->topo.worker_cores; }
int ring_ui_cpu(const struct ring *r) { return r->pinned ? r->topo.render_cpu : -1; }
int ring_sq_cpu(const struct ring *r) { return r->sqpoll ? r->topo.peer_cpu : -1; }

static bool space(const struct ring *r, unsigned count)
{
    unsigned head = atomic_load_explicit(r->sq_head, memory_order_acquire);
    return r->queued - head <= r->sq_mask + 1 - count;
}

// Retain a generation in the cancellation target. An asynchronous cancel
// that loses a race with success cannot match a recycled slot.
static uint64_t cookie(struct ring *r, unsigned slot, enum phase phase)
{
    return (r->requests[slot].serial << 9) | (slot << 3) | phase;
}

static unsigned slot_of(uint64_t key) { return (unsigned)(key >> 3) & 63; }
_Static_assert(REQUESTS == 64, "six-bit slot index");

static struct io_uring_sqe *next_sqe(struct ring *r, unsigned opcode, int fd, uint64_t id)
{
    struct io_uring_sqe *e = &r->entries[r->queued++ & r->sq_mask];
    *e = (struct io_uring_sqe){ .opcode = (uint8_t)opcode, .fd = fd, .user_data = id };
    return e;
}

static int reserve(struct ring *r, uint64_t tag, enum kind kind)
{
    if (!space(r, REQUESTS + 2)) { errno = EAGAIN; return -1; }
    int free_slot = -1;
    for (int i = 0; i < REQUESTS; ++i) {
        struct request *q = &r->requests[i];
        if (kind < REAP && q->kind && q->kind < REAP && !q->cancelled && q->tag == tag) { errno = EEXIST; return -1; }
        if (!q->kind && free_slot < 0 && (kind == FILE_IO ? i < FILES : i >= FILES))
            free_slot = i;
    }
    if (free_slot < 0) { errno = EAGAIN; return -1; }
    r->requests[free_slot] = (struct request){
        .kind = kind, .tag = tag, .serial = ++r->serial, .sequence = r->queued
    };
    return free_slot;
}

static bool update(struct ring *r, unsigned slot, int fd)
{
    struct io_uring_files_update arg = { .offset = slot, .fds = (uintptr_t)&fd };
    return registration(r, IORING_REGISTER_FILES_UPDATE, &arg, 1) == 1;
}

static struct io_uring_sqe *watch(struct ring *r, int fd, enum kind kind,
                                  unsigned opcode, uint64_t tag, bool multi)
{
    if (fd < 0) { errno = EBADF; return NULL; }
    int slot = reserve(r, tag, kind);
    if (slot < 0) return NULL;
    struct io_uring_sqe *e = next_sqe(r, opcode, fd, cookie(r, (unsigned)slot, EVENT));
    if (multi && update(r, (unsigned)slot, fd)) {
        r->requests[slot].fixed = true;
        e->fd = slot;
        e->flags = IOSQE_FIXED_FILE;
    }
    return e;
}

bool ring_watch(struct ring *r, int fd, unsigned mask, uint64_t tag, bool multi)
{
    struct io_uring_sqe *e = watch(r, fd, POLL_FD, IORING_OP_POLL_ADD, tag, multi);
    if (!e) return false;
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    mask = (mask << 16) | (mask >> 16);
#endif
    e->poll32_events = mask;
    e->len = multi ? IORING_POLL_ADD_MULTI : 0;
    return true;
}

bool ring_defer(struct ring *r, uint64_t tag)
{
    int slot = reserve(r, tag, TICK);
    if (slot < 0) return false;
    next_sqe(r, IORING_OP_NOP, -1, cookie(r, (unsigned)slot, EVENT));
    return true;
}

bool ring_timeout(struct ring *r, unsigned millis, uint64_t tag, bool multi)
{
    if (!millis && multi) { errno = EINVAL; return false; }
    int slot = reserve(r, tag, TICK);
    if (slot < 0) return false;
    struct request *q = &r->requests[slot];
    q->timeout.tv_sec = millis / 1000;
    q->timeout.tv_nsec = millis % 1000 * 1000000;
    struct io_uring_sqe *e = next_sqe(r, IORING_OP_TIMEOUT, -1, cookie(r, (unsigned)slot, EVENT));
    e->addr = (uintptr_t)&q->timeout;
    e->len = 1;
    e->timeout_flags = multi ? IORING_TIMEOUT_MULTISHOT : 0;
    return true;
}

static void cancel(struct ring *r, unsigned i)
{
    struct request *q = &r->requests[i];
    unsigned visible = atomic_load_explicit(r->sq_tail, memory_order_relaxed);
    if (q->kind != CHECK_FD && q->sequence - visible < r->queued - visible) {
        // libcurl may replace a deadline repeatedly before its first submit.
        // Reclaim the unpublished request without waiting for a kernel CQE.
        if (q->sequence + 1 == r->queued) --r->queued;
        else r->entries[q->sequence & r->sq_mask] =
            (struct io_uring_sqe){.opcode = IORING_OP_NOP, .fd = -1, .user_data = IGNORE};
        if (q->fixed) update(r, i, -1);
        q->kind = FREE;
        return;
    }
    struct io_uring_sqe *e = next_sqe(r, IORING_OP_ASYNC_CANCEL, -1, IGNORE);
    e->addr = cookie(r, i, EVENT);
    r->requests[i].cancelled = true;
}

bool ring_unwatch(struct ring *r, uint64_t tag)
{
    if (!space(r, 1)) { errno = EAGAIN; return false; }
    for (unsigned i = FILES; i < REQUESTS; ++i) {
        const struct request *q = &r->requests[i];
        if (q->kind && q->kind < REAP && !q->cancelled && q->tag == tag) {
            cancel(r, i);
            return true;
        }
    }
    errno = ENOENT;
    return false;
}

bool ring_open_local(struct ring *r, const char *path, bool directory, uint64_t tag)
{
    if (!path || *path != '/') { errno = EINVAL; return false; }
    size_t n = strnlen(path, PATH_MAX);
    if (n == PATH_MAX) { errno = ENAMETOOLONG; return false; }
    int i = reserve(r, tag, directory ? DIRECTORY : AUDIO);
    if (i < 0) return false;
    _Static_assert(CHUNK >= PATH_MAX, "path scratch");
    memcpy(r->tx[i], path, n + 1);
    struct open_how *how = &r->requests[i].how;
    how->flags = O_RDONLY | O_NOCTTY | O_NONBLOCK | O_CLOEXEC | (directory ? O_DIRECTORY : 0);
    how->resolve = RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS;
    struct io_uring_sqe *e = next_sqe(r, IORING_OP_OPENAT2, AT_FDCWD,
                                     cookie(r, (unsigned)i, EVENT));
    e->addr = (uintptr_t)r->tx[i];
    e->off = (uintptr_t)how;
    e->len = sizeof(*how);
    return true;
}

static void inspect(struct ring *r, unsigned i, int fd, const char *name)
{
    struct request *q = &r->requests[i];
    q->file_fd = fd;
    struct io_uring_sqe *e = next_sqe(r, IORING_OP_STATX, fd, cookie(r, i, EVENT));
    e->addr = (uintptr_t)name;
    e->off = (uintptr_t)&q->st;
    e->len = STATX_TYPE;
    e->statx_flags = AT_SYMLINK_NOFOLLOW | (*name ? 0 : AT_EMPTY_PATH);
}

bool ring_regular(struct ring *r, int dirfd, const char *name, uint64_t tag)
{
    if (!name || !*name || strchr(name, '/') || strlen(name) >= CHUNK) {
        errno = EINVAL;
        return false;
    }
    int i = reserve(r, tag, CHECK_NAME);
    if (i < 0) return false;
    memcpy(r->tx[i], name, strlen(name) + 1);
    inspect(r, (unsigned)i, dirfd, (char *)r->tx[i]);
    return true;
}

// Publishing the socket as a fixed file ties an in-flight send to that
// socket even if a new player obtains its descriptor number before submission.
static bool transfer(struct ring *r, int fd, const void *data, unsigned n,
                     uint64_t tag, unsigned op)
{
    if (!data || !n || n > INT_MAX) { errno = EINVAL; return false; }
    struct io_uring_sqe *e = watch(r, fd, TRANSFER, op, tag, true);
    if (!e) return false;
    if (!e->flags) {
        r->requests[slot_of(e->user_data)].kind = FREE;
        --r->queued;
        errno = EBADF;
        return false;
    }
    if (op == IORING_OP_SEND || op == IORING_OP_SEND_ZC) e->msg_flags = MSG_NOSIGNAL;
    else e->off = UINT64_MAX;
    if (n <= CHUNK && (op == IORING_OP_SEND || op == IORING_OP_WRITE)) {
        memcpy(r->tx[e->fd], data, n);
        data = r->tx[e->fd];
        if (op == IORING_OP_WRITE && e->fd < FILES * 2 && r->fixed_buffers) {
            e->opcode = IORING_OP_WRITE_FIXED;
            e->buf_index = (uint16_t)e->fd;
        }
    }
    e->addr = (uintptr_t)data;
    e->len = n;
    return true;
}

bool ring_send(struct ring *r, int fd, const void *data, unsigned n, uint64_t tag, bool zc)
{
    return transfer(r, fd, data, n, tag, zc ? IORING_OP_SEND_ZC : IORING_OP_SEND);
}
bool ring_write_fd(struct ring *r, int fd, const void *data, unsigned n, uint64_t tag)
{
    return transfer(r, fd, data, n, tag, IORING_OP_WRITE);
}
bool ring_read_fd(struct ring *r, int fd, void *data, unsigned n, uint64_t tag)
{
    return transfer(r, fd, data, n, tag, IORING_OP_READ);
}

bool ring_splice(struct ring *r, int src, int dst, unsigned n, uint64_t tag)
{
    if (src < 0 || dst < 0 || !n) { errno = EINVAL; return false; }
    int i = reserve(r, tag, TRANSFER);
    if (i < 0) return false;
    struct io_uring_sqe *e = next_sqe(r, IORING_OP_SPLICE, dst, cookie(r, (unsigned)i, EVENT));
    e->splice_fd_in = src;
    e->splice_off_in = UINT64_MAX;
    e->off = UINT64_MAX;
    e->len = n;
    e->splice_flags = SPLICE_F_NONBLOCK;
    return true;
}

bool ring_madvise(struct ring *r, void *base, unsigned bytes, int advice, uint64_t tag)
{
    if (!base || !bytes) { errno = EINVAL; return false; }
    int i = reserve(r, tag, TRANSFER);
    if (i < 0) return false;
    struct io_uring_sqe *e = next_sqe(r, IORING_OP_MADVISE, -1, cookie(r, (unsigned)i, EVENT));
    e->addr = (uintptr_t)base;
    e->len = bytes;
    e->fadvise_advice = (unsigned)advice;
    return true;
}

static bool futex_op(struct ring *r, _Atomic uint32_t *word, uint32_t val,
                     unsigned op, uint64_t tag)
{
    if (!word || (uintptr_t)word % 4) { errno = EINVAL; return false; }
    int i = reserve(r, tag, TRANSFER);
    if (i < 0) return false;
    struct io_uring_sqe *e = next_sqe(r, op, FUTEX_32, cookie(r, (unsigned)i, EVENT));
    e->addr = (uintptr_t)word;
    e->addr3 = FUTEX_BITSET_MATCH_ANY;
    e->off = val;
    return true;
}

bool ring_futex_wait(struct ring *r, _Atomic uint32_t *word, uint32_t val, uint64_t tag)
{
    return futex_op(r, word, val, IORING_OP_FUTEX_WAIT, tag);
}

bool ring_futex_wake(struct ring *r, _Atomic uint32_t *word, unsigned count, uint64_t tag)
{
    return futex_op(r, word, count, IORING_OP_FUTEX_WAKE, tag);
}

bool ring_reap(struct ring *r, int pid)
{
    if (pid <= 0) { errno = EINVAL; return false; }
    int i = reserve(r, 0, REAP);
    if (i < 0) return false;
    struct io_uring_sqe *e = next_sqe(r, IORING_OP_WAITID, pid, cookie(r, (unsigned)i, EVENT));
    r->requests[i].pid = pid;
    e->len = P_PID;
    e->file_index = WEXITED;
    e->addr2 = (uintptr_t)&r->requests[i].info;
    return true;
}

bool ring_close_fd(struct ring *r, int fd)
{
    if (fd < 0) { errno = EBADF; return false; }
    int i = reserve(r, 0, DROP);
    if (i < 0) return false;
    next_sqe(r, IORING_OP_CLOSE, fd, cookie(r, (unsigned)i, EVENT));
    return true;
}

static void recycle(struct ring *r, unsigned id)
{
    struct io_uring_buf_ring *ring = r->provided;
    uint16_t cursor = __atomic_load_n(&ring->tail, __ATOMIC_RELAXED);
    struct io_uring_buf *b = &ring->bufs[cursor & (SOCKET_BUFS - 1)];
    b->addr = (uintptr_t)r->net[id];
    b->len = CHUNK;
    b->bid = (uint16_t)id;
    // Entry zero's reserved field aliases the producer index.
    __atomic_store_n(&ring->tail, (uint16_t)(cursor + 1), __ATOMIC_RELEASE);
}

bool ring_recv(struct ring *r, int fd, uint64_t tag)
{
    if (!r->provided) {
        void *mem = mmap(NULL, r->guard, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mem == MAP_FAILED) return false;
        struct io_uring_buf_reg reg = {
            .ring_addr = (uintptr_t)mem, .ring_entries = SOCKET_BUFS, .bgid = GROUP
        };
        int rc = registration(r, IORING_REGISTER_PBUF_RING, &reg, 1);
        if (rc < 0) {
            munmap(mem, r->guard);
            errno = -rc;
            return false;
        }
        r->provided = mem;
        for (unsigned i = 0; i < SOCKET_BUFS; ++i) recycle(r, i);
    }
    struct io_uring_sqe *e = watch(r, fd, RECV, IORING_OP_RECV, tag, true);
    if (!e) return false;
    e->ioprio = IORING_RECV_MULTISHOT;
    e->flags |= IOSQE_BUFFER_SELECT;
    e->buf_group = GROUP;
    return true;
}

const void *ring_data(const struct ring *r)
{
    return r->last >= 0 ? r->net[r->last] : NULL;
}

bool ring_accept(struct ring *r, int fd, uint64_t tag)
{
    struct io_uring_sqe *e = watch(r, fd, ACCEPT, IORING_OP_ACCEPT, tag, true);
    if (!e) return false;
    e->ioprio = IORING_ACCEPT_MULTISHOT;
    e->accept_flags = SOCK_NONBLOCK | SOCK_CLOEXEC;
    return true;
}

static void enqueue_data(struct ring *r, unsigned slot)
{
    struct file *f = &r->files[slot];
    unsigned left = f->limit - f->done;
    if (f->src) {
        bool fixed = left <= CHUNK && r->fixed_buffers;
        if (fixed) memcpy(r->small[slot], f->src + f->done, left);
        struct io_uring_sqe *write = next_sqe(r, fixed ? IORING_OP_WRITE_FIXED : IORING_OP_WRITE,
                                             (int)slot, cookie(r, slot, READ));
        write->flags = IOSQE_FIXED_FILE;
        write->addr = (uintptr_t)(fixed ? r->small[slot] : f->src + f->done);
        write->len = left;
        write->off = f->done;
        if (fixed) write->buf_index = (uint16_t)slot;
        f->read = false;
        return;
    }
    bool small = left < CHUNK;
    bool fixed = small && r->fixed_buffers;
    struct io_uring_sqe *e = next_sqe(r, fixed ? IORING_OP_READ_FIXED : IORING_OP_READ,
                                     (int)slot, cookie(r, slot, READ));
    e->flags = IOSQE_FIXED_FILE;
    e->addr = (uintptr_t)(small ? r->small[slot] : f->dst + f->done);
    e->len = small ? left + 1u : left;
    e->off = f->done;
    if (fixed) e->buf_index = (uint16_t)slot;
    f->read = false;
}

static bool file_job(struct ring *r, const char *path, void *dst, const void *src,
                     size_t limit, uint64_t tag)
{
    if (!path || (!dst && !src) || !limit || limit > INT_MAX) { errno = EINVAL; return false; }
    size_t n = strnlen(path, PATH_MAX);
    if (n == PATH_MAX) { errno = ENAMETOOLONG; return false; }
    int slot = reserve(r, tag, FILE_IO);
    if (slot < 0) return false;
    struct file *f = &r->files[slot];
    memcpy(f->path, path, n + 1);
    f->dst = dst;
    f->src = src;
    f->limit = (unsigned)limit;
    f->done = 0;
    f->error = 0;
    f->opened = false;
    struct io_uring_sqe *e = next_sqe(r, IORING_OP_OPENAT, AT_FDCWD,
                                     cookie(r, (unsigned)slot, OPENED));
    // A direct descriptor belongs to this ring only and cannot be inherited
    // as a process fd. O_CLOEXEC is invalid for direct io_uring opens.
    e->open_flags = src ? O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW : O_RDONLY | O_NONBLOCK;
    if (src) e->len = 0600;
    e->addr = (uintptr_t)f->path;
    e->flags = IOSQE_IO_LINK;
    e->file_index = (unsigned)slot + 1;
    enqueue_data(r, (unsigned)slot);
    return true;
}

bool ring_read_file(struct ring *r, const char *path, void *dst, size_t limit, uint64_t tag)
{
    return file_job(r, path, dst, NULL, limit, tag);
}

bool ring_create_file(struct ring *r, const char *path, const void *src, unsigned n, uint64_t tag)
{
    return file_job(r, path, NULL, src, n, tag);
}

// OPEN and its linked transfer may be observed in either order. Do not recycle
// the file slot until both have completed and the direct fd has been closed.
static bool advance_read(struct ring *r, unsigned slot, enum phase phase, int *res)
{
    struct file *f = &r->files[slot];
    if (phase == CLOSED) {
        if (f->error) *res = f->error;
        else if (*res >= 0) *res = (int)f->done;
        return true;
    }
    if (phase == OPENED) {
        f->opened = true;
        if (*res < 0) f->error = *res;
    } else {
        f->read = true;
        f->got = *res;
    }
    if (!f->opened || !f->read) return false;
    if (f->error) { *res = f->error; return true; }
    if (f->got < 0) {
        f->error = f->got;
    } else if ((unsigned)f->got > f->limit - f->done) {
        f->error = -EFBIG;
    } else if (f->src) {
        f->done += (unsigned)f->got;
        if (!f->got) f->error = -EIO;
        else if (f->done < f->limit) {
            enqueue_data(r, slot);
            return false;
        }
    } else if (f->got && !r->stopping) {
        if (f->limit - f->done < CHUNK)
            memcpy(f->dst + f->done, r->small[slot], (size_t)f->got);
        f->done += (unsigned)f->got;
        enqueue_data(r, slot);
        return false;
    }
    struct io_uring_sqe *e = next_sqe(r, IORING_OP_CLOSE, 0, cookie(r, slot, CLOSED));
    e->file_index = slot + 1;
    return false;
}

// SQPOLL needs a StoreLoad barrier between publishing the tail and testing
// NEED_WAKEUP. Deferred task work must also run for nonblocking drains.
static int submit(struct ring *r, bool wait)
{
    if (atomic_load_explicit(r->sq_tail, memory_order_relaxed) != r->queued) {
        atomic_store_explicit(r->sq_tail, r->queued, memory_order_release);
        if (r->sqpoll) atomic_thread_fence(memory_order_seq_cst);
    }
    for (;;) {
        unsigned pending = r->queued - atomic_load_explicit(r->sq_head, memory_order_acquire);
        unsigned flags = atomic_load_explicit(r->sq_flags, memory_order_acquire);
        unsigned enter_flags = 0;
        bool ready = atomic_load_explicit(r->cq_head, memory_order_relaxed) !=
                     atomic_load_explicit(r->cq_tail, memory_order_acquire);
        unsigned want = wait && !ready;
        if (want || (flags & (IORING_SQ_TASKRUN | IORING_SQ_CQ_OVERFLOW)))
            enter_flags |= IORING_ENTER_GETEVENTS;
        if (r->sqpoll && pending && (flags & IORING_SQ_NEED_WAKEUP))
            enter_flags |= IORING_ENTER_SQ_WAKEUP;
        if (r->sqpoll) pending = 0;
        if (!enter_flags && !pending) return 0;
        long rc = pear_syscall6(SYS_io_uring_enter, r->fd, pending, want, enter_flags, 0, 0);
        if (rc == -EINTR) continue;
        if (rc == -EBUSY && ready) return 0;
        if (rc < 0) { errno = (int)-rc; return -1; }
        if (rc >= (long)pending) return 0;
    }
}

bool ring_flush(struct ring *r)
{
    return submit(r, false) == 0;
}

static bool live(const struct ring *r)
{
    for (unsigned i = 0; i < REQUESTS; ++i)
        if (r->requests[i].kind != FREE) return true;
    return false;
}

int ring_next(struct ring *r, uint64_t *tag, int *res, bool *more, bool wait)
{
    if (r->last >= 0) {
        recycle(r, (unsigned)r->last);
        r->last = -1;
    }
    for (;;) {
        if (r->stopping && !live(r)) return 0;
        if (submit(r, wait)) return -1;
        unsigned head = atomic_load_explicit(r->cq_head, memory_order_relaxed);
        if (head == atomic_load_explicit(r->cq_tail, memory_order_acquire)) {
            if (!wait) return 0;
            continue;
        }
        struct io_uring_cqe *c = &r->completed[head & r->cq_mask];
        uint64_t key = c->user_data;
        *res = c->res;
        unsigned flags = c->flags;
        *more = (flags & IORING_CQE_F_MORE) != 0;
        atomic_store_explicit(r->cq_head, head + 1, memory_order_release);
        if (key == IGNORE) continue;

        unsigned i = slot_of(key);
        enum phase phase = (enum phase)(key % 8);
        if (r->requests[i].kind == FREE || key != cookie(r, i, phase)) { errno = EPROTO; return -1; }
        struct request *q = &r->requests[i];
        bool discard = q->cancelled || r->stopping || q->kind >= REAP;
        if (q->kind == REAP && *res < 0 && *res != -ECHILD)
            while (waitpid(q->pid, NULL, 0) < 0 && errno == EINTR) {}
        if (flags & IORING_CQE_F_BUFFER) {
            unsigned bid = flags >> IORING_CQE_BUFFER_SHIFT;
            if (bid >= SOCKET_BUFS || q->kind != RECV) { errno = EPROTO; return -1; }
            if (discard) recycle(r, bid);
            else r->last = (int)bid;
        }
        if (q->kind == FILE_IO && !advance_read(r, i, phase, res)) continue;
        if (q->kind == AUDIO && *res >= 0 && !discard) {
            q->kind = CHECK_FD;
            inspect(r, i, *res, "");
            continue;
        }
        if (q->kind == CHECK_NAME || q->kind == CHECK_FD) {
            bool valid = *res == 0 && (q->st.stx_mask & STATX_TYPE) &&
                         (q->st.stx_mode & S_IFMT) == S_IFREG;
            if (q->kind == CHECK_NAME) {
                if (*res == 0) *res = valid;
            } else if (discard || !valid) {
                if (!ring_close_fd(r, q->file_fd)) close(q->file_fd);
                if (*res == 0) *res = -EINVAL;
            } else *res = q->file_fd;
        }
        if ((q->kind == ACCEPT || q->kind == DIRECTORY || q->kind == AUDIO) &&
            discard && *res >= 0 && !ring_close_fd(r, *res)) close(*res);
        *tag = q->tag;
        if (!*more) {
            if (q->fixed) update(r, i, -1);
            q->kind = FREE;
        }
        if (!discard) return 1;
    }
}

void ring_close(struct ring *r)
{
    if (!r) return;
    r->stopping = true;
    for (unsigned i = FILES; i < REQUESTS; ++i)
        if (r->requests[i].kind && r->requests[i].kind < REAP && !r->requests[i].cancelled) cancel(r, i);
    uint64_t tag;
    int result;
    bool more;
    if (ring_next(r, &tag, &result, &more, true) < 0) {
        struct io_uring_sync_cancel_reg cancel_all = {
            .flags = IORING_ASYNC_CANCEL_ANY | IORING_ASYNC_CANCEL_ALL,
            .timeout = { .tv_sec = -1, .tv_nsec = -1 }
        };
        registration(r, IORING_REGISTER_SYNC_CANCEL, &cancel_all, 1);
    }
    if (r->pinned) topology_set(&r->topo.original);
    release(r);
}
