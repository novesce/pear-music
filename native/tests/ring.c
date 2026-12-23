// SPDX-License-Identifier: GPL-3.0-only
#include "ring.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>
#include <sched.h>

static int event(struct ring *r, uint64_t expect, bool remains)
{
    uint64_t tag;
    int result;
    bool more;
    assert(ring_next(r, &tag, &result, &more, true) == 1);
    assert(tag == expect && remains == more);
    return result;
}

static void files(struct ring *r)
{
    char little[32] = {0};
    static char bytes[1 << 16];
    assert(ring_read_file(r, "/sys/devices/system/cpu/online", little, sizeof(little), 0));
    assert(ring_read_file(r, "/proc/self/exe", bytes, sizeof(bytes), 1));
    assert(ring_read_file(r, "/proc/self/no-such-file", little, sizeof(little), 2));
    assert(ring_read_file(r, "/proc/self/exe", little, 4, 3));
    assert(ring_read_file(r, "/dev/null", little, 1, 4));
    unsigned seen = 0;
    for (unsigned i = 0; i < 5; ++i) {
        uint64_t tag;
        int result;
        bool more;
        assert(ring_next(r, &tag, &result, &more, true) == 1);
        assert(tag < 5 && !more && !(seen & (1u << tag)));
        seen |= 1u << tag;
        if (tag == 0) assert(result > 0 && little[0] >= '0' && little[0] <= '9');
        if (tag == 1) assert(result > 0 || result == -EFBIG);
        if (tag == 2) assert(result == -ENOENT);
        if (tag == 3) assert(result == -EFBIG);
        if (tag == 4) assert(result == 0);
    }
    assert(!memcmp(bytes, "\177ELF", 4));
    int n = (int)strlen(little);
    assert(ring_read_file(r, "/sys/devices/system/cpu/online", little, (size_t)n, 77));
    assert(event(r, 77, false) == n);
}

static void creation(struct ring *r)
{
    char dir[] = "/tmp/pear-ring-XXXXXX", path[128], link[128];
    assert(mkdtemp(dir));
    snprintf(path, sizeof(path), "%s/config", dir);
    snprintf(link, sizeof(link), "%s/alias", dir);
    assert(ring_create_file(r, path, "play", 4, 10));
    assert(event(r, 10, false) == 4);
    assert(ring_create_file(r, path, "halt", 4, 10));
    assert(event(r, 10, false) == -EEXIST);
    struct stat st;
    assert(!stat(path, &st) && !(st.st_mode & 077));
    assert(!symlink(path, link));
    assert(ring_create_file(r, link, "bad", 3, 10));
    assert(event(r, 10, false) == -EEXIST);
    assert(ring_open_local(r, link, false, 10));
    assert(event(r, 10, false) == -ELOOP);
    char readback[4];
    assert(ring_read_file(r, path, readback, sizeof readback, 10));
    assert(event(r, 10, false) == 4 && !memcmp(readback, "play", 4));
    assert(!unlink(link) && !unlink(path) && !rmdir(dir));
}

static void transfer(struct ring *r)
{
    int a[2], b[2];
    assert(!pipe2(a, O_CLOEXEC));
    assert(!pipe2(b, O_CLOEXEC));
    assert(ring_write_fd(r, a[1], "test", 4, 9));
    assert(ring_flush(r));
    struct pollfd pipe_ready = {.fd=a[0], .events=POLLIN};
    assert(poll(&pipe_ready,1,2000)==1 && (pipe_ready.revents & POLLIN));
    assert(event(r, 9, false) == 4);
    assert(ring_splice(r, a[0], b[1], 4, 9));
    assert(event(r, 9, false) == 4);
    char buf[4];
    assert(ring_read_fd(r, b[0], buf, 4, 9));
    assert(event(r, 9, false) == 4 && !memcmp(buf, "test", 4));
    for (unsigned i = 0; i < 2; ++i) {
        assert(ring_close_fd(r, a[i]));
        assert(ring_close_fd(r, b[i]));
    }
}

static void memory(struct ring *r)
{
    unsigned size = (unsigned)sysconf(_SC_PAGESIZE);
    _Atomic uint32_t *word = mmap(NULL, size, PROT_READ | PROT_WRITE,
                                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(word != MAP_FAILED);
    *word = 7;
    assert(ring_futex_wait(r, word, 8, 7));
    assert(event(r, 7, false) == -EAGAIN);
    assert(ring_futex_wait(r, word, 7, 7));
    assert(ring_futex_wake(r, word, 1, 8));
    unsigned seen = 0;
    for (int i = 0; i < 2; ++i) {
        uint64_t tag;
        int result;
        bool more;
        assert(ring_next(r, &tag, &result, &more, true) == 1);
        assert(!more && ((tag == 7 && result == 0) || (tag == 8 && result == 1)));
        seen |= 1u << tag;
    }
    assert(seen == 384);
    assert(ring_madvise(r, word, size, MADV_DONTNEED, 9));
    assert(!event(r, 9, false));
    assert(*word == 0);
    munmap(word, size);
}

static void sockets(struct ring *r)
{
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair));
    assert(ring_recv(r, pair[0], 42));
    for (int i = 0; i < 300; ++i) {
        assert(write(pair[1], &i, sizeof(i)) == (ssize_t)sizeof(i));
        assert(event(r, 42, true) == (int)sizeof(i));
        assert(!memcmp(ring_data(r), &i, sizeof(i)));
    }
    close(pair[1]);
    assert(!event(r, 42, false));
    close(pair[0]);
}

// Optional loopback-only test. Exercises both SEND_ZC CQEs, with the
// payload retained until the kernel returns the final notification.
static void loopback(struct ring *r)
{
    int server = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof addr;
    assert(server >= 0 && !bind(server, (void *)&addr, len));
    assert(!getsockname(server, (void *)&addr, &len) && !listen(server, 2));
    assert(ring_accept(r, server, 55));
    for (unsigned i = 0; i < 2; ++i) {
        int client = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        assert(client >= 0 && !connect(client, (void *)&addr, len));
        int accepted = event(r, 55, true);
        assert(accepted >= 0 && (fcntl(accepted, F_GETFD) & FD_CLOEXEC));
        assert(ring_send(r, accepted, "music", 5, 99, true));
        assert(event(r, 99, true) == 5);
        assert(event(r, 99, false) == 0);
        char data[5];
        assert(ring_read_fd(r, client, data, sizeof data, 98));
        assert(event(r, 98, false) == 5 && !memcmp(data, "music", 5));
        assert(ring_close_fd(r, accepted) && ring_close_fd(r, client));
    }
    assert(ring_unwatch(r, 55));
    close(server);
}

static void timers(struct ring *r)
{
    assert(ring_defer(r, 17) && ring_unwatch(r, 17));
    assert(ring_defer(r, 17) && event(r, 17, false) == 0);
    int fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    assert(fd >= 0 && ring_watch(r, fd, POLLIN, 4, true));
    assert(!ring_timeout(r, 1, 4, true) && errno == EEXIST);
    assert(ring_timeout(r, 2, 5, true));
    assert(event(r, 5, true) == -ETIME);
    assert(event(r, 5, true) == -ETIME);
    assert(ring_unwatch(r, 5));
    for (int i = 0; i < 4; ++i) {
        uint64_t n = 1;
        assert(write(fd, &n, sizeof n) == (ssize_t)sizeof n);
        assert(event(r, 4, true) & POLLIN);
        assert(read(fd, &n, sizeof n) == (ssize_t)sizeof n);
    }
    assert(ring_unwatch(r, 4));
    assert(ring_timeout(r, 1, 4, false));
    assert(event(r, 4, false) == -ETIME);
    for (int n = 0; n < 1000; ++n) {
        assert(ring_timeout(r, 50, 17, false));
        assert(ring_unwatch(r, 17));
    }
    assert(ring_watch(r, fd, POLLIN, 7, true));
    assert(ring_timeout(r, 10000, 8, true));
    close(fd);
}

// Settings and library saves can open another ring on the pinned UI thread.
static void nested_ring(int cpu)
{
    cpu_set_t before = {0}, after = {0};
    assert(!sched_getaffinity(0, sizeof before, &before));
    if (cpu < 0 || CPU_COUNT(&before) != 1) return;
    struct ring *nested = ring_open(false);
    assert(nested && ring_ui_cpu(nested) == cpu && ring_sq_cpu(nested) == -1);
    assert(ring_worker_cores(nested) == 0);
    assert(!ring_pin_worker(nested));
    assert(!sched_getaffinity(0, sizeof after, &after) && CPU_EQUAL(&before, &after));
    assert(ring_defer(nested, 0) && event(nested, 0, false) == 0);
    ring_close(nested);
    assert(!sched_getaffinity(0, sizeof after, &after) && CPU_EQUAL(&before, &after));
}

int main(void)
{
    cpu_set_t original = {0}, after = {0};
    assert(!sched_getaffinity(0, sizeof(original), &original));
    for (int i = 0; i < 2; ++i) {
        struct ring *r = ring_open(i != 0);
        if (!r) { perror("ring_open"); return 1; }
        printf("UI %d, SQ %d\n", ring_ui_cpu(r), ring_sq_cpu(r));
        if (ring_ui_cpu(r) >= 0) assert(CPU_ISSET((unsigned)ring_ui_cpu(r), &original));
        if (ring_sq_cpu(r) >= 0) assert(CPU_ISSET((unsigned)ring_sq_cpu(r), &original));
        nested_ring(ring_ui_cpu(r));
        assert(!ring_pin_worker(r));
        assert(!sched_getaffinity(0, sizeof after, &after));
        cpu_set_t allowed;
        CPU_AND(&allowed, &after, &original);
        assert(CPU_COUNT(&after) && CPU_EQUAL(&allowed, &after));
        assert(!ring_pin_ui(r));
        files(r);
        creation(r);
        transfer(r);
        memory(r);
        sockets(r);
        if (getenv("PEAR_TEST_LOOPBACK")) loopback(r);
        timers(r);
        char file[4096];
        assert(ring_read_file(r, "/proc/self/exe", file, sizeof file, 23));
        ring_close(r);
        assert(!sched_getaffinity(0, sizeof(after), &after));
        assert(CPU_EQUAL(&original, &after));
    }
    puts("Ring tests passed.");
}
