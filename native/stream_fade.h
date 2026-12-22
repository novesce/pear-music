// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "studio_dsp.h"
#include <math.h>
#include <string.h>

// One sequential player. Make room for its next load by stretching the outgoing
// song a little, then spend that lead exactly once. No replay of the last beat.
// Count stereo frames. Leave space for the load reserve, the search
// window and a full write block. No allocations in the render callback.
enum { FADE_RING = 1 << 20, FADE_MASK = FADE_RING - 1, FADE_MAX_MS = MIX_STREAM_SECONDS * 1000,
       FADE_RESERVE = 2 * STUDIO_RATE };
_Static_assert(FADE_RING > MIX_STREAM_SECONDS * STUDIO_RATE + FADE_RESERVE + 1280,
               "fade buffer too short");
struct stream_fade {
    struct mix_frame ring[FADE_RING];
    float gain, levels[FADE_RING / STUDIO_BLOCK];
    struct {
        unsigned write, history, delay, goal, quiet, silent;
        double credit, stretch, restart;
        unsigned read, left, limit, length, mixed;
        bool incoming;
    } s;
};

static inline void fade_clear(struct stream_fade *f) { memset(&f->s, 0, sizeof f->s); }
static inline unsigned fade_frames(int ms) {
    return ms <= 0 ? 0 : (ms > FADE_MAX_MS ? FADE_MAX_MS : ms) * (STUDIO_RATE / 1000);
}
static void fade_arm(struct stream_fade *f, int ms, int remaining_ms) {
    unsigned goal = ms > 0 ? fade_frames(ms) + FADE_RESERVE : 0;
    f->s.goal = goal;
    // Prefer a small, steady tempo adjustment. A late seek or short song
    // earns only a partial fade. Don't chase the deadline with a speed jump.
    double room = fmax(1., remaining_ms * .001 - 6);
    f->s.restart = fmin(.06, goal / (room * STUDIO_RATE));
    f->s.stretch = fmin(.06, fabs((double)goal - f->s.delay) / (room * STUDIO_RATE));
    if (!goal) f->s.stretch = .06;
}
static void fade_begin(struct stream_fade *f, int ms) {
    unsigned delay = f->s.delay, quiet = f->s.quiet, write = f->s.write;
    fade_clear(f);
    if (ms <= 0 || delay <= quiet) return;
    f->s.write = write;
    f->s.read = write - delay;
    f->s.left = delay - quiet;
    f->s.limit = fade_frames(ms);
    f->s.stretch = .06; // drain any unused reserve if B has no successor
    // On a skip, old audio can still be on the monitor for a few blocks.
    // Wait for a gap or the player's confirmation before opening deck B.
    f->s.incoming = quiet >= STUDIO_BLOCK;
}

// Waveform-similarity overlap-add. Match both stereo channels at the same
// offset. Search every fourth sample, then refine to single-sample precision.
static float fade_score(const struct stream_fade *f, unsigned a, unsigned b) {
    float dot = 0, energy = 1e-12f;
    for (unsigned j = 0; j < STUDIO_BLOCK; j += 4) {
        struct mix_frame x = f->ring[(a + j) & FADE_MASK], y = f->ring[(b + j) & FADE_MASK];
        dot += x.l * y.l + x.r * y.r;
        energy += x.l * x.l + x.r * x.r + y.l * y.l + y.r * y.r;
    }
    return dot / energy;
}
static unsigned fade_step(const struct stream_fade *f, unsigned pos, int dir, unsigned room) {
    unsigned high = room < 960 ? room : 960;
    if (high <= 384) return high;
    unsigned best = 384;
    float score = -1;
    for (unsigned d = 384; d <= high; d += 4) {
        float v = fade_score(f, pos, pos - dir * d);
        if (v > score) best = d, score = v;
    }
    unsigned start = best - 3, end = best + 3;
    for (unsigned d = start; d <= high && d <= end; d++) {
        float v = fade_score(f, pos, pos - dir * d);
        if (v > score) best = d, score = v;
    }
    return best;
}
static bool fade_signal(const struct mix_frame *b, float threshold) {
    for (int i = 0; i < STUDIO_BLOCK; ++i)
        if (fabsf(b[i].l) + fabsf(b[i].r) > threshold) return true;
    return false;
}

// Firefox already applies the slider. Attenuate older queued blocks right
// away on volume down, without amplifying a quiet block on volume up.
static struct mix_frame fade_read(const struct stream_fade *f, unsigned at) {
    unsigned index = at & FADE_MASK;
    struct mix_frame x = f->ring[index];
    float then = f->levels[index / STUDIO_BLOCK];
    if (then > f->gain) {
        x.l *= f->gain / then;
        x.r *= f->gain / then;
    }
    return x;
}

static void fade_write(struct stream_fade *f, const struct mix_frame *b) {
    // write starts aligned and advances only by whole blocks.
    unsigned index = f->s.write & FADE_MASK;
    memcpy(f->ring + index, b, STUDIO_BLOCK * sizeof *b);
    f->levels[index / STUDIO_BLOCK] = f->gain;
    f->s.write += STUDIO_BLOCK;
}

static void fade_run(struct stream_fade *f, struct mix_frame *b) {
    if (f->s.left) {
        // Once B starts, preserve even very quiet music. Only complete
        // blocks of digital silence can spend the remaining reserve.
        bool signal = fade_signal(b, f->s.length ? 0 : .0001f);
        if (!signal) f->s.incoming = true;
        if (!f->s.incoming) {
            // Firefox can continue A during the lookup for B. Keep the
            // window rolling until the actual audio boundary.
            fade_write(f, b);
            for (int i = 0; i < STUDIO_BLOCK; ++i) b[i] = fade_read(f, f->s.read++);
            return;
        }
        if (!f->s.length && signal)
            f->s.length = f->s.left < f->s.limit ? f->s.left : f->s.limit;
        if (!f->s.length) {
            for (int i = 0; i < STUDIO_BLOCK && f->s.left; ++i) {
                struct mix_frame a = fade_read(f, f->s.read++);
                float g = fminf(1, --f->s.left / (float)STUDIO_BLOCK);
                b[i] = (struct mix_frame){a.l * g, a.r * g};
            }
            return;
        }
        // Count B's actual queued frames, never the future reserve. A
        // second skip uses this delay to locate B and must not reach A.
        unsigned hold = f->s.left > f->s.length ? f->s.left - f->s.length : 0;
        f->s.delay += hold < STUDIO_BLOCK ? hold : STUDIO_BLOCK;
        unsigned pos = f->s.write - f->s.delay;
        if (!signal && f->s.delay >= STUDIO_BLOCK) {
            // A stalled intro can spend the reserve instead of queuing
            // silence. The overlap still ends on the last frame of A.
            f->s.delay -= STUDIO_BLOCK;
        } else {
            fade_write(f, b);
            f->s.history += STUDIO_BLOCK;
        }
        for (int i = 0; i < STUDIO_BLOCK; ++i) {
            if (f->s.left > f->s.length) {
                b[i] = fade_read(f, f->s.read++);
                --f->s.left;
                continue;
            }
            b[i] = fade_read(f, pos + i);
            if (!f->s.left) continue;
            struct mix_frame a = fade_read(f, f->s.read++);
            if (!--f->s.left) continue; // exact unity on B
            float phase = (float)M_PI_2 * ++f->s.mixed / f->s.length;
            float x = cosf(phase), y = sinf(phase);
            b[i] = (struct mix_frame){a.l * x + b[i].l * y, a.r * x + b[i].r * y};
        }
        return;
    }
    if (!f->s.goal && !f->s.delay) return;
    bool signal = fade_signal(b, .0001f);
    if (signal)
        f->s.quiet = 0;
    else if (f->s.quiet < FADE_RING)
        f->s.quiet += STUDIO_BLOCK;
    if (signal || fade_signal(b, 0))
        f->s.silent = 0;
    else if (f->s.silent < FADE_RING)
        f->s.silent += STUDIO_BLOCK;
    unsigned pos = f->s.write - f->s.delay;
    fade_write(f, b);
    if (f->s.history < FADE_RING) f->s.history += STUDIO_BLOCK;
    unsigned old = f->s.delay;
    if (f->s.goal != old && f->s.history >= old + 1280 && (signal || !f->s.goal)) {
        f->s.credit += f->s.stretch * STUDIO_BLOCK;
        if (f->s.credit >= 672) {
            int dir = f->s.goal > old ? 1 : -1;
            unsigned room = dir > 0 ? f->s.goal - old : old - f->s.goal;
            unsigned step = fade_step(f, pos, dir, room);
            f->s.credit -= step;
            f->s.delay += dir * step;
        }
    }
    for (int i = 0; i < STUDIO_BLOCK; ++i) {
        b[i] = fade_read(f, pos + i);
        if (old != f->s.delay) {
            struct mix_frame y = fade_read(f, pos + i + old - f->s.delay);
            float t = (i + 1.f) / STUDIO_BLOCK;
            t *= t * (3 - 2 * t);
            b[i].l += t * (y.l - b[i].l);
            b[i].r += t * (y.r - b[i].r);
        }
    }
    // After a sustained dropout has played through the entire lead,
    // restart from live input. Keep the plan, but don't stretch queued
    // silence back into the attack of the resumed song.
    if (f->s.silent >= STUDIO_RATE / 4 && f->s.silent >= f->s.delay) {
        f->s.delay = f->s.history = 0;
        f->s.credit = 0;
        f->s.stretch = f->s.restart;
    }
}
