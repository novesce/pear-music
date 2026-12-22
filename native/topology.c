// SPDX-License-Identifier: GPL-3.0-only
#include "ring.h"
#include "sys.h"
#include "topology.h"
#include <stdio.h>
#include <string.h>

enum { CPU_LIMIT = sizeof(struct cpus) * 8, FIELD_BYTES = 4096, ATTRS = 5 };

static void add(struct cpus *set, unsigned id)
{
    set->bits[id / 64] |= UINT64_C(1) << (id % 64);
}

static bool has(const struct cpus *set, unsigned id)
{
    return (set->bits[id / 64] >> (id % 64)) & 1;
}

int topology_set(const struct cpus *set)
{
    long rc = pear_syscall6(SYS_sched_setaffinity, 0, sizeof(*set), (long)set, 0, 0, 0);
    if (rc < 0) errno = (int)-rc;
    return rc < 0 ? -1 : 0;
}

static unsigned number(const char **cursor)
{
    unsigned n = 0;
    while (**cursor >= '0' && **cursor <= '9' && n < 100000000)
        n = n * 10 + (unsigned)(*(*cursor)++ - '0');
    return n;
}

static struct cpus cpulist(const char *s)
{
    struct cpus set = {{0}};
    while (*s >= '0' && *s <= '9') {
        unsigned lo = number(&s), hi = lo;
        if (*s == '-') { ++s; hi = number(&s); }
        for (unsigned i = lo; i <= hi && i < CPU_LIMIT; ++i) add(&set, i);
        if (*s != ',') break;
        ++s;
    }
    return set;
}

// Discovery runs on the same ring as the player, before any public requests.
// One batch per allowed logical CPU avoids hundreds of open syscalls.
static bool attributes(struct ring *ring, unsigned cpu, char out[ATTRS][FIELD_BYTES])
{
    static const char *const names[] = {
        "topology/thread_siblings_list", "cache/index3/shared_cpu_list",
        "cache/index3/size", "cpu_capacity", "cpufreq/amd_pstate_prefcore_ranking"
    };
    for (unsigned i = 0; i < ATTRS; ++i) {
        char path[128];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%u/%s", cpu, names[i]);
        if (!ring_read_file(ring, path, out[i], FIELD_BYTES - 1, i)) return false;
    }
    for (unsigned i = 0; i < ATTRS; ++i) {
        uint64_t slot;
        int length;
        bool more;
        if (ring_next(ring, &slot, &length, &more, true) != 1 || slot >= ATTRS) return false;
        out[slot][length > 0 ? length : 0] = 0;
    }
    return true;
}

bool topology_probe(struct ring *ring, struct topology *topo)
{
    topo->render_cpu = topo->peer_cpu = -1;
    long rc = pear_syscall6(SYS_sched_getaffinity, 0, sizeof(topo->original),
                            (long)&topo->original, 0, 0, 0);
    // No affinity change if the kernel mask is inaccessible or too large.
    if (rc <= 0) return true;
    topo->ui = topo->workers = topo->original;
    unsigned best_cache = 0, best_capacity = 0, best_rank = 0;
    struct cpus cluster = {{0}}, siblings = {{0}};
    char values[ATTRS][FIELD_BYTES];
    for (unsigned cpu = 0; cpu < CPU_LIMIT; ++cpu) {
        if (!has(&topo->original, cpu)) continue;
        if (!attributes(ring, cpu, values)) return false;
        const char *size = values[2], *rating = values[3];
        unsigned kib = number(&size), cap = number(&rating);
        if (*size == 'M') kib *= 1024;
        // Equal cores in the same cache tier need not boost equally.
        // Linux exposes CPPC preferred-core rankings on supported AMD CPUs.
        // A missing attribute reads as zero, preserving the original order.
        const char *preference = values[4];
        unsigned rank = number(&preference);
        if (topo->render_cpu >= 0 &&
            (kib < best_cache || (kib == best_cache &&
                (cap < best_capacity || (cap == best_capacity && rank <= best_rank))))) continue;
        best_rank = rank;
        best_cache = kib;
        best_capacity = cap;
        topo->render_cpu = (int)cpu;
        cluster = cpulist(values[1]);
        siblings = cpulist(values[0]);
        if (!has(&siblings, cpu)) add(&siblings, cpu);
    }
    if (topo->render_cpu < 0) return true;
    struct cpus background = {{0}};
    unsigned count = 0;
    for (unsigned cpu = 0; cpu < CPU_LIMIT; ++cpu) {
        if (!has(&topo->original, cpu) || has(&siblings, cpu)) continue;
        if (topo->peer_cpu < 0 && has(&cluster, cpu)) topo->peer_cpu = (int)cpu;
        add(&background, cpu);
        ++count;
    }
    if (count == 0) return true;
    memset(&topo->ui, 0, sizeof(topo->ui));
    add(&topo->ui, (unsigned)topo->render_cpu);
    topo->workers = background;
    if (topo->peer_cpu >= 0) {
        if (!attributes(ring, (unsigned)topo->peer_cpu, values)) return false;
        struct cpus peers = cpulist(values[0]);
        struct cpus spare = {{0}};
        unsigned others = 0;
        for (unsigned cpu = 0; cpu < CPU_LIMIT; ++cpu) {
            if (!has(&background, cpu) || has(&peers, cpu)) continue;
            add(&spare, cpu);
            ++others;
        }
        if (others) topo->workers = spare;
    }
    return true;
}
