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
struct fade_pulse {
    int first, period, accent;
};
struct stream_fade {
    struct mix_frame ring[FADE_RING];
    float gain, levels[FADE_RING / STUDIO_BLOCK], rms[FADE_RING / STUDIO_BLOCK];
    struct {
        unsigned write, history, delay, goal, silent;
        double credit, stretch, restart;
        unsigned read, left, limit, length, mixed, cover;
        bool incoming, planned, stalled;
        int tempo, loudness;
        struct fade_pulse pulse;
        float balance, boost, power, cross, tail_gain;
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
static void fade_begin(struct stream_fade *f, int ms, struct mix_options mix) {
    unsigned delay = f->s.delay, quiet = f->s.silent, write = f->s.write;
    fade_clear(f);
    if (ms <= 0 || delay <= quiet) return;
    f->s.write = write;
    f->s.read = write - delay;
    f->s.left = delay - quiet;
    f->s.limit = fade_frames(ms);
    f->s.tempo = mix.adaptive && mix.tempo > 0 && mix.tempo <= 100 ? mix.tempo : 0;
    f->s.loudness = mix.loudness > 0 && mix.loudness <= 100 ? mix.loudness : 0;
    f->s.boost = mix.energy ? .12f : 0;
    f->s.tail_gain = 1;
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
static bool fade_signal(const struct mix_frame *b) {
    for (int i = 0; i < STUDIO_BLOCK; ++i)
        if (b[i].l || b[i].r) return true;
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
    float energy = 0;
    for (int i = 0; i < STUDIO_BLOCK; ++i) energy += b[i].l * b[i].l + b[i].r * b[i].r;
    f->rms[index / STUDIO_BLOCK] = sqrtf(energy / STUDIO_BLOCK);
    f->s.write += STUDIO_BLOCK;
}

// Both spans end at write-block boundaries. Look for a run of strong attacks
// against the recent envelope, including attacks on just one stereo channel.
// Keep the strongest of closely spaced rises (e.g. a kick with a noisy tail).
static struct fade_pulse fade_detect(const struct stream_fade *f, unsigned start, int frames,
                                     int required) {
    struct {
        int at;
        float rise;
    } hit[96];
    int n = 0;
    float envelope = 0;
    for (int i = 0; i < frames && n < 96; i += STUDIO_BLOCK) {
        float rms = f->rms[((start + i) & FADE_MASK) / STUDIO_BLOCK];
        float rise = rms - envelope;
        envelope = fmaxf(rms, .91f * envelope);
        if (rise < .001f || rise < .3f * rms) continue;
        if (n && i - hit[n - 1].at < STUDIO_RATE / 11) {
            if (rise <= hit[n - 1].rise) continue;
            --n;
        }
        hit[n].at = i;
        hit[n++].rise = rise;
    }

    // Fit intervals in frames, not whole BPM or a fixed block grid. A short
    // intro must independently support the pulse found on the outgoing deck.
    struct fade_pulse pulse = {0};
    float total = 0;
    for (int i = 0; i < n; ++i) total += hit[i].rise;
    float best = total * (.8f - .004f * f->s.tempo);
    int tolerance = STUDIO_BLOCK + f->s.tempo * 10;
    for (int i = 0; i <= n - required; ++i) {
        for (int j = i + 1; j < n; ++j) {
            int period = hit[j].at - hit[i].at;
            if (period < STUDIO_RATE / 3 - STUDIO_BLOCK) continue;
            if (period > STUDIO_RATE * 6 / 7 + STUDIO_BLOCK) break;
            float accents[4] = {hit[i].rise, hit[j].rise};
            float strongest[4] = {hit[i].rise, hit[j].rise};
            float sum = hit[i].rise + hit[j].rise;
            int count = 2;
            for (int k = j + 1; k < n; ++k) {
                int span = hit[k].at - hit[i].at, error = span - count * period;
                if (error < -tolerance) continue;
                if (error > tolerance) break;
                accents[count % 4] += hit[k].rise;
                strongest[count % 4] = fmaxf(strongest[count % 4], hit[k].rise);
                sum += hit[k].rise;
                period = span / count++;
            }
            if (count < required || count * period < frames * 2 / 3 || sum <= best) continue;
            best = sum;
            pulse = (struct fade_pulse){hit[i].at, period, -1};
            // Require a repeated accent on A, even excluding the strongest
            // hit. B often has only one bar. Reject ambiguous downbeats.
            for (int b = 0; b < 4; ++b) {
                int beats = (count + 3 - b) / 4;
                if (!beats || accents[b] / beats <= 1.35f * sum / count) continue;
                if (required > 3 && (beats < 2 ||
                    (accents[b] - strongest[b]) / (beats - 1) <= 1.15f * sum / count)) continue;
                if (pulse.accent >= 0) {
                    pulse.accent = -1;
                    break;
                }
                pulse.accent = b;
            }
        }
    }
    return pulse;
}

static float fade_power(const struct stream_fade *f, unsigned start, int frames) {
    float sum = 0;
    for (int i = 0; i < frames; i += STUDIO_BLOCK) {
        unsigned block = ((start + i) & FADE_MASK) / STUDIO_BLOCK;
        float rms = f->rms[block];
        if (f->levels[block] > f->gain) rms *= f->gain / f->levels[block];
        sum += rms * rms;
    }
    return sum / ((frames + STUDIO_BLOCK - 1) / STUDIO_BLOCK);
}

// Decide once, just before the first mixed frame. Delaying B shortens
// the overlap by the same amount. Neither cursor skips or repeats PCM.
static void fade_plan(struct stream_fade *f) {
    f->s.planned = true;
    int length = f->s.length, intro = f->s.delay;
    if (intro > FADE_RESERVE) intro = FADE_RESERVE;
    if (length < STUDIO_RATE || intro < STUDIO_RATE / 4) return;
    unsigned from = f->s.read + f->s.left - length, to = f->s.write - f->s.delay;
    int limit = length / 4 < STUDIO_RATE ? length / 4 : STUDIO_RATE;
    // One measurement, not a compressor following every kick. Ease a quiet
    // intro up in the middle. For a sustained, much louder entrance also
    // shorten the overlap, keeping the entire intro and both unity endpoints.
    if (f->s.loudness) {
        int span = intro < length ? intro : length;
        float a = fade_power(f, from, span), b = fade_power(f, to, span);
        if (a > 1e-7f && b > 1e-7f) {
            f->s.balance = .006f * f->s.loudness * fminf(.5f, fmaxf(-.5f, (a - b) / (a + b)));
            if (b > .04f && b > 4 * a) f->s.length -= limit * f->s.loudness / 100;
        }
    }
    struct fade_pulse a = f->s.pulse;
    if (!a.period || intro < STUDIO_RATE * 2 / 3) return;
    struct fade_pulse b = fade_detect(f, to, intro, 3);
    // Reject tempos that would pull apart over the course of this fade.
    if (!b.period || fabs((double)(a.period - b.period)) * length > .05 * STUDIO_RATE * a.period)
        return;
    int phase = a.first - b.first;
    int shift = (phase % a.period + a.period) % a.period;
    // Quantization noise around zero must not add a whole beat.
    if (a.period - shift <= STUDIO_BLOCK) shift = 0;
    if (a.accent >= 0 && b.accent >= 0) {
        int bar = 4 * a.period;
        int downbeat = ((phase + (a.accent - b.accent) * a.period) % bar + bar) % bar;
        if (bar - downbeat <= STUDIO_BLOCK) downbeat = 0;
        if (downbeat <= limit) shift = downbeat;
    }
    if (shift < length - (int)f->s.length) shift += a.period;
    if (shift <= limit && shift >= length - (int)f->s.length) f->s.length = length - shift;
}

static struct mix_frame fade_blend(struct stream_fade *f, struct mix_frame a, struct mix_frame b) {
    float t = (float)++f->s.mixed / f->s.length;
    // If a late intro stalls after exhausting the reserve, ease A back
    // up while it still exists. Never freeze its cursor or replay its end.
    enum { RAMP = STUDIO_RATE / 20 };
    if (f->s.stalled && f->s.delay < STUDIO_BLOCK && !b.l && !b.r) {
        if (f->s.cover < RAMP) ++f->s.cover;
    } else if (f->s.cover)
        --f->s.cover;
    unsigned cover = f->s.cover < f->s.left ? f->s.cover : f->s.left;
    t *= 1 - cover / (float)RAMP;
    float x = cosf((float)M_PI_2 * t), y = sinf((float)M_PI_2 * t);
    // Follow stereo power over ~100 ms. Compensate positive correlation
    // (coincident kicks) without amplifying cancellation or the noise floor.
    const float rate = 10.f / STUDIO_RATE;
    float power = a.l * a.l + a.r * a.r + b.l * b.l + b.r * b.r;
    f->s.power += rate * (power - f->s.power);
    f->s.cross += rate * (a.l * b.l + a.r * b.r - f->s.cross);
    float center = 4 * t * (1 - t);
    float gain = 1 + center * f->s.boost;
    if (f->s.power > 1e-7f && f->s.cross > 0)
        gain /= sqrtf(1 + 4 * x * y * f->s.cross / f->s.power);
    x *= f->s.tail_gain; // B can arrive during the last block's emergency taper.
    y *= 1 + center * f->s.balance;
    return (struct mix_frame){gain * (a.l * x + b.l * y), gain * (a.r * x + b.r * y)};
}

static void fade_run(struct stream_fade *f, struct mix_frame *b) {
    if (f->s.left) {
        // Spend leading digital silence on A. Even the first quiet block of
        // a confirmed intro belongs to B.
        bool signal = fade_signal(b);
        if (!signal) f->s.incoming = true;
        if (!f->s.incoming) {
            // Firefox can continue A during the lookup for B. Keep the
            // window rolling until the actual audio boundary.
            fade_write(f, b);
            for (int i = 0; i < STUDIO_BLOCK; ++i) b[i] = fade_read(f, f->s.read++);
            return;
        }
        if (!f->s.length && signal) {
            f->s.length = f->s.left < f->s.limit ? f->s.left : f->s.limit;
            // The actual end of A is known now, including any extra blocks
            // produced during a skip. Measure relative to the nominal overlap.
            if (f->s.tempo && f->s.length >= 2 * STUDIO_RATE) {
                int tail = f->s.left / STUDIO_BLOCK * STUDIO_BLOCK;
                if (tail > 8 * STUDIO_RATE) tail = 8 * STUDIO_RATE;
                f->s.pulse = fade_detect(f, f->s.read + f->s.left - tail, tail, 5);
                f->s.pulse.first += (int)f->s.length - tail;
            }
        }
        if (!f->s.length) {
            for (int i = 0; i < STUDIO_BLOCK && f->s.left; ++i) {
                struct mix_frame a = fade_read(f, f->s.read++);
                float g = fminf(1, --f->s.left / (float)STUDIO_BLOCK);
                f->s.tail_gain = g;
                b[i] = (struct mix_frame){a.l * g, a.r * g};
            }
            return;
        }
        // Preserve short rests and at least one detected beat. Reclaim
        // only whole, unread blocks of a sustained digital dropout.
        if (signal) {
            f->s.silent = 0;
            f->s.stalled = false;
        } else if (!f->s.stalled && f->s.silent >= STUDIO_RATE * 3 / 5 &&
                   f->s.silent > (unsigned)f->s.pulse.period + STUDIO_BLOCK) {
            unsigned drop = f->s.silent < f->s.delay ? f->s.silent : f->s.delay;
            drop -= drop % STUDIO_BLOCK;
            f->s.write -= drop;
            f->s.history -= drop;
            f->s.delay -= drop;
            f->s.silent -= drop;
            f->s.stalled = true;
        }
        if (!f->s.planned && f->s.left - f->s.length < STUDIO_BLOCK) fade_plan(f);
        // Count B's actual queued frames, never the future reserve. A
        // second skip uses this delay to locate B and must not reach A.
        unsigned hold = f->s.left > f->s.length ? f->s.left - f->s.length : 0;
        f->s.delay += hold < STUDIO_BLOCK ? hold : STUDIO_BLOCK;
        unsigned pos = f->s.write - f->s.delay;
        if (f->s.stalled && f->s.delay >= STUDIO_BLOCK) {
            f->s.delay -= STUDIO_BLOCK;
        } else {
            fade_write(f, b);
            f->s.history += STUDIO_BLOCK;
            if (!signal) f->s.silent += STUDIO_BLOCK;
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
            b[i] = fade_blend(f, a, b[i]);
        }
        return;
    }
    if (!f->s.goal && !f->s.delay) return;
    bool signal = fade_signal(b);
    if (signal)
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
