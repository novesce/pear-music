// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_TOPOLOGY_H
#define PEAR_TOPOLOGY_H

#include <stdbool.h>
#include <stdint.h>

struct ring;
struct cpus { uint64_t bits[16]; };
struct topology {
    struct cpus original, workers, ui;
    int render_cpu, peer_cpu;
    unsigned worker_cores;
};

bool topology_probe(struct ring *, struct topology *);
int topology_set(const struct cpus *);

#endif
