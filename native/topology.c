// SPDX-License-Identifier: GPL-3.0-only
#include "ring.h"
#include "sys.h"
#include "topology.h"
#include <stdio.h>
#include <string.h>

enum { CPU_LIMIT = sizeof(struct cpus) * 8, FIELD_BYTES = 4096 };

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
static bool attributes(struct ring *ring, unsigned cpu, const char *const names[],
                       unsigned count, char out[][FIELD_BYTES])
{
    for (unsigned i = 0; i < count; ++i) {
        char path[128];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%u/%s", cpu, names[i]);
        if (!ring_read_file(ring, path, out[i], FIELD_BYTES - 1, i)) return false;
    }
    for (unsigned i = 0; i < count; ++i) {
        uint64_t slot;
        int length;
        bool more;
        if (ring_next(ring, &slot, &length, &more, true) != 1 || slot >= count) return false;
        out[slot][length > 0 ? length : 0] = 0;
    }
    return true;
}

bool topology_probe(struct ring *ring, struct topology *topo)
{
    topo->render_cpu = topo->peer_cpu = -1;
    topo->worker_cores = 0;
    long rc = pear_syscall6(SYS_sched_getaffinity, 0, sizeof(topo->original),
                            (long)&topo->original, 0, 0, 0);
    // No affinity change if the kernel mask is inaccessible or too large.
    if (rc <= 0) return true;
    topo->ui = topo->workers = topo->original;
    unsigned allowed[CPU_LIMIT], total = 0;
    for (unsigned cpu = 0; cpu < CPU_LIMIT; ++cpu)
        if (has(&topo->original, cpu)) allowed[total++] = cpu;
    // A nested ring on an already pinned UI thread has no choice of core.
    if (total <= 1) {
        if (total) topo->render_cpu = (int)allowed[0];
        return true;
    }

    // Select one representative per physical core within the allowed
    // mask. A restricted cpuset need not include the first SMT sibling.
    struct cpus representatives = {{0}}, counted = {{0}};
    static const char *const scores[] = {
        "cache/index3/size", "cpu_capacity", "cpufreq/amd_pstate_prefcore_ranking",
        "topology/thread_siblings_list"
    };
    static const char *const lists[] = {
        "topology/thread_siblings_list", "cache/index3/shared_cpu_list"
    };
    unsigned best_cache = 0, best_capacity = 0, best_rank = 0;
    char values[4][FIELD_BYTES];
    for (unsigned i = 0; i < total; ++i) {
        if (!attributes(ring, allowed[i], scores, 4, values)) return false;
        if (!has(&counted, allowed[i])) {
            add(&representatives, allowed[i]);
            struct cpus siblings = cpulist(values[3]);
            for (unsigned j = 0; j < CPU_LIMIT / 64; ++j) counted.bits[j] |= siblings.bits[j];
        }
        const char *size = values[0], *rating = values[1];
        unsigned kib = number(&size), cap = number(&rating);
        if (*size == 'M') kib *= 1024;
        // Equal cores in the same cache tier need not boost equally.
        // Linux exposes CPPC preferred-core rankings on supported AMD CPUs.
        // A missing attribute reads as zero, preserving the original order.
        const char *preference = values[2];
        unsigned rank = number(&preference);
        if (topo->render_cpu >= 0 &&
            (kib < best_cache || (kib == best_cache &&
                (cap < best_capacity || (cap == best_capacity && rank <= best_rank))))) continue;
        best_rank = rank;
        best_cache = kib;
        best_capacity = cap;
        topo->render_cpu = (int)allowed[i];
    }
    unsigned render = (unsigned)topo->render_cpu;
    if (!attributes(ring, render, lists, 2, values)) return false;
    struct cpus siblings = cpulist(values[0]), cluster = cpulist(values[1]);
    add(&siblings, render);
    struct cpus background = {{0}};
    unsigned count = 0;
    for (unsigned i = 0; i < total; ++i) {
        unsigned cpu = allowed[i];
        if (has(&siblings, cpu)) continue;
        if (topo->peer_cpu < 0 && has(&cluster, cpu)) topo->peer_cpu = (int)cpu;
        add(&background, cpu);
        ++count;
    }
    if (count == 0) return true;
    memset(&topo->ui, 0, sizeof(topo->ui));
    add(&topo->ui, render);
    topo->workers = background;
    if (topo->peer_cpu >= 0) {
        if (!attributes(ring, (unsigned)topo->peer_cpu, lists, 1, values)) return false;
        struct cpus peers = cpulist(values[0]);
        struct cpus spare = {{0}};
        unsigned others = 0;
        for (unsigned i = 0; i < total; ++i) {
            unsigned cpu = allowed[i];
            if (!has(&background, cpu) || has(&peers, cpu)) continue;
            add(&spare, cpu);
            ++others;
        }
        if (others) topo->workers = spare;
    }
    for (unsigned i = 0; i < CPU_LIMIT / 64; ++i)
        topo->worker_cores += __builtin_popcountll(representatives.bits[i] & topo->workers.bits[i]);
    return true;
}
