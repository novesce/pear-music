// SPDX-License-Identifier: GPL-3.0-only
// The clock has feedback, so replay it sequentially. Each CUDA thread then
// evaluates one frame of Pear's renderer against the real TS reference.
#include <cuda_runtime.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
extern "C" {
#include "spicy_lyrics.h"
}

static void check(cudaError_t rc) {
    if (rc == cudaSuccess) return;
    std::fprintf(stderr, "CUDA: %s\n", cudaGetErrorString(rc));
    std::exit(2);
}

struct Frame {
    double clock, reference, processed, fraction;
    int active, scroll, target;
};
struct Diff {
    double clock, animation, fraction;
    int active, scroll;
};

__global__ void compare(const Frame *frames, int n, const sl_scroll_line *lines, int count,
                        bool bloom, Diff *out) {
    int i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= n) return;
    Frame f = frames[i];
    double t = sl_animation_ms(f.clock, bloom);
    Diff d = {fabs(f.clock - f.reference), fabs(t - f.processed), 0, 0, f.scroll != f.target};
    // Check every line. Checking just the latest would miss overlapping tails.
    for (int j = 0; j < count; ++j) {
        const auto &l = lines[j];
        bool active = sl_state_at(t, l.start_ms, l.end_ms) == SL_ACTIVE;
        if (active != (j == f.active)) d.active = 1;
    }
    if (f.active >= 0 && f.active < count) {
        const auto &l = lines[f.active];
        d.fraction = fabs(sl_line_fraction(t, l.start_ms, l.end_ms) - f.fraction);
    }
    out[i] = d;
}

template<typename T> static T *device_copy(const std::vector<T> &src) {
    T *p;
    check(cudaMalloc(&p, src.size()*sizeof(T)));
    check(cudaMemcpy(p, src.data(), src.size()*sizeof(T), cudaMemcpyHostToDevice));
    return p;
}

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    FILE *file = std::fopen(argv[1], "r");
    if (!file) return 2;
    std::vector<sl_scroll_line> lines, lead;
    std::vector<int> index;
    double start, end, first;
    int words, bg, dot, extra = 0;
    while (std::fscanf(file, "%lf%lf%lf%d%d%d", &start, &end, &first, &words, &bg, &dot) == 6) {
        lines.push_back({start, end, first, bg != 0, dot != 0});
        if (!bg) lead.push_back(lines.back());
        index.push_back(int(lead.size()) - 1);
        extra += words;
    }
    if (!std::feof(file)) return 2;
    std::fclose(file);
    int duration, count;
    if (std::scanf("%d%d", &duration, &count) != 2 || count <= 0 || count != int(lead.size())) {
        std::fprintf(stderr, "Different line counts or invalid input\n");
        return 2;
    }
    double boundary = 0;
    for (const auto &l : lead) {
        double begin, finish;
        if (std::scanf("%lf%lf%d", &begin, &finish, &dot) != 3 || dot != l.is_dot) return 2;
        boundary = std::max({boundary, fabs(l.start_ms - begin), fabs(l.end_ms - finish)});
    }

    std::vector<Frame> frames;
    sl_clock clock = {};
    int previous = -1, id, playing, delay;
    double now, at, pos;
    Frame f = {};
    while (std::scanf("%d%lf%lf%lf%d%d%lf%lf%d%lf%d", &id, &now, &at, &pos, &playing, &delay,
                      &f.reference, &f.processed, &f.active, &f.fraction, &f.target) == 11) {
        if (id != previous) sl_clock_reset(&clock);
        previous = id;
        sl_clock_sample(&clock, id, pos, at, NAN, playing);
        f.clock = sl_clock_progress(&clock, id, pos, now, duration, delay, 1, playing, false);
        int chosen = sl_pick_scroll_line(lines.data(), int(lines.size()), f.clock);
        f.scroll = chosen < 0 ? -1 : index[chosen];
        frames.push_back(f);
    }
    if (!std::feof(stdin) || frames.empty()) return 2;
    auto df = device_copy(frames);
    auto dl = device_copy(lead);
    Diff *out;
    std::vector<Diff> diffs(frames.size());
    size_t bytes = diffs.size()*sizeof(Diff);
    check(cudaMalloc(&out, bytes));
    compare<<<(frames.size()+127)/128,128>>>(df, int(frames.size()), dl, count, !std::strcmp(argv[2],"bloom"), out);
    check(cudaGetLastError());
    check(cudaMemcpy(diffs.data(), out, bytes, cudaMemcpyDeviceToHost));
    check(cudaFree(out));
    check(cudaFree(dl));
    check(cudaFree(df));
    Diff worst = {};
    double sum = 0;
    for (const auto &d : diffs) {
        if (!std::isfinite(d.clock + d.animation + d.fraction)) return 2;
        sum += d.clock*d.clock;
        worst.clock = std::max(worst.clock, d.clock);
        worst.animation = std::max(worst.animation, d.animation);
        worst.fraction = std::max(worst.fraction, d.fraction);
        worst.active += d.active;
        worst.scroll += d.scroll;
    }
    std::printf("%s: %d cues, %zu frames, %d extra words, %zu extra rows\n"
                "max boundary %.9g ms, clock max %.9g ms RMS %.9g ms, animator max %.9g ms, "
                "progress max %.9g, active mismatches %d, scroll mismatches %d\n",
                argv[2], count, frames.size(), extra, lines.size()-lead.size(), boundary,
                worst.clock, std::sqrt(sum/frames.size()), worst.animation, worst.fraction, worst.active, worst.scroll);
    return extra || lines.size()!=lead.size() || boundary > 1e-7 || worst.clock > 1e-7 ||
           worst.animation > 1e-7 || worst.fraction > 1e-9 || worst.active || worst.scroll;
}
