// SPDX-License-Identifier: GPL-3.0-only
// A caller may reuse the job's storage as soon as raster_rows returns.
#include "raster.h"
#include <assert.h>
#include <sched.h>
#include <stdio.h>
#include <unistd.h>

enum { ROWS = 257 };
struct batch {
    int iteration;
    unsigned visits[ROWS];
};

static void paint(void *ctx, int first, int end) {
    struct batch *b = ctx;
    // Vary who holds the last outstanding band. Let the waiter park too.
    if (first == 0 && !(b->iteration % 100)) usleep(200);
    if (first && !((first + b->iteration) % 7)) sched_yield();
    for (int i = first; i < end; i++) b->visits[i]++;
}

int main(void) {
    alarm(15);
    for (unsigned n = 1; n <= 3; n += 2) {
        assert(raster_start(n));
        struct batch b = {0};
        for (int pass = 1; pass <= 2000; pass++) {
            b.iteration = pass;
            raster_rows(paint, &b, ROWS, 4096);
            for (int i = 0; i < ROWS; i++) assert(b.visits[i] == (unsigned)pass);
        }
        raster_stop();
    }
    alarm(0);
    puts("Raster workers completed every band before reuse, including delayed jobs and pool restarts.");
}
