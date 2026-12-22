// SPDX-License-Identifier: GPL-3.0-only
// Ports Studio.cs, HeadphoneScene.cs and ImpulseResponse.cs. All transform
// storage lives in the worker and is allocated before rendering any blocks.
#include "app.h"
#include "studio_dsp.h"
#include "sing.h"
#include "stream_fade.h"
#include <complex.h>
#include <math.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>
#define TAU (2 * M_PI)
enum { BLOCK = STUDIO_BLOCK, N = 2 * BLOCK, EQ = 8192, RATE = STUDIO_RATE, WINDOW = 4096 };
typedef float complex bin;
typedef struct mix_frame frame;
struct partition {
    bin sum[N], diff[N], delay[N];
};
struct response {
    struct area memory;
    int count, index;
    bin overlap[BLOCK];
    struct partition parts[];
};
struct processor {
    struct area memory;
    struct stream_fade stream;
    unsigned generation, reported;
    struct response *ir;
    bool apple, track, scene, monitor;
    int fade, cursor, samples;
    float taps[256], history[512];
    bin scratch[N], analysis[WINDOW];
    struct sing sing;
};
extern const float pear_kemar[11][256][2];
static void scene_init(struct processor *p) {
    double a = 1 - exp(-TAU * 250 / RATE), low = 0, low2 = 0, sum = 0, norm = 0;
    for (int i = 0; i < 256; i++) {
        const float *l = pear_kemar[5][i], *r = pear_kemar[6][i];
        double side = .5 * (l[0] - l[1] + r[1] - r[0]);
        low += a * (side - low);
        low2 += a * (side - low - low2);
        double taper = i < 224 ? 1 : .5 + .5 * cos(M_PI * (i - 224) / 31);
        sum += (p->taps[i] = (side - low - low2) * taper);
    }
    for (int i = 0; i < 256; i++)
        norm += fabs(p->taps[i] -= (float)(sum / 256));
    for (int i = 0; i < 256; i++)
        p->taps[i] *= (float)(.31 / norm);
}
static void headphone(struct processor *p, frame *s) {
    if (p->scene && p->track) {
        if (p->fade < 960) p->fade++;
    } else if (!p->fade)
        return;
    else if (!--p->fade) {
        memset(p->history, 0, sizeof p->history);
        p->cursor = 0;
        return;
    }
    int pos = p->cursor = (p->cursor + 255) & 255;
    p->history[pos] = p->history[256 + pos] = .5f * (s->l - s->r);
    float t = p->fade / 960.f, change = 0;
#pragma omp simd reduction(+ : change)
    for (int i = 0; i < 256; i++)
        change += p->taps[i] * p->history[pos + i];
    change *= t * t * (3 - 2 * t);
    float room = 1 - (change > 0 ? fmaxf(s->l, -s->r) : fmaxf(-s->l, s->r));
    if (2 * fabsf(change) > room) change = copysignf(room * (1 - .25f * room / fabsf(change)), change);
    s->l += change;
    s->r -= change;
}
// A stereo pair occupies the real and imaginary lanes of one transform.
static void fft(bin *x, int n, bool inverse) {
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j) {
            bin z = x[i];
            x[i] = x[j];
            x[j] = z;
        }
    }
    for (int size = 2; size <= n; size *= 2) {
        double complex root = cexp(I * (inverse ? TAU : -TAU) / size), w = 1;
        for (int j = 0; j < size / 2; j++, w *= root) {
            bin factor = w;
            for (int k = j; k < n; k += size) {
                bin u = x[k], v = x[k + size / 2] * factor;
                x[k] = u + v;
                x[k + size / 2] = u - v;
            }
        }
    }
    if (inverse)
        for (int i = 0; i < n; i++)
            x[i] /= n;
}
void studio_fft(bin *x, int n, bool inverse) { fft(x, n, inverse); }
static void design(const int8_t gains[10], frame *ir) {
    bin x[EQ];
    double max = -9;
    for (int i = 0; i < 10; i++)
        max = fmax(max, gains[i]);
    for (int i = 0; i < EQ; i++) {
        double hz = fmin(i, EQ - i) * RATE / EQ;
        double octave = hz ? fmin(9, fmax(0, log2(hz / 31.25))) : 0;
        int j = octave >= 9 ? 8 : (int)octave;
        double blend = .5 - .5 * cos(M_PI * (octave - j));
        x[i] = (gains[j] + blend * (gains[j + 1] - gains[j])) * log(10) / 20;
    }
    fft(x, EQ, true);
    for (int i = 1; i < EQ / 2; i++)
        x[i] *= 2;
    for (int i = EQ / 2 + 1; i < EQ; i++)
        x[i] = 0;
    fft(x, EQ, false);
    for (int i = 0; i < EQ; i++)
        x[i] = cexpf(x[i]);
    fft(x, EQ, true);
    double scale = .2 / pow(10, max / 20);
    for (int i = 0; i < EQ; i++) {
        float y = scale * crealf(x[i]) * (i < EQ / 2 ? 1 : .5 - .5 * cos(TAU * i / EQ));
        ir[i] = (frame){y, y};
    }
}
static double calibrate(const frame *ir, int n, bool right) {
    double power = 0, energy = 0, absolute = 0;
    for (int i = 0; i < n; i++) {
        double s = right ? ir[i].r : ir[i].l;
        energy += s * s;
        absolute += fabs(s);
    }
    if (energy < 1e-10) return 0;
    for (int hz = 32; hz <= 16384; hz *= 2) {
        double pole = exp(-TAU * hz / RATE), y = 0, sum = 0;
        for (int i = 0; i < n; i++) {
            y = (right ? ir[i].r : ir[i].l) + pole * y;
            sum += y * y;
        }
        power += (1 - pole * pole) * sum + pole * pole * y * y;
    }
    return fmin(.8 / sqrt(power / 10), fmin(.95 / sqrt(energy), 24 / absolute));
}
static struct response *prepare(const frame *ir, int n) {
    if (n <= 0) return NULL;
    double gain = fmin(4, fmin(calibrate(ir, n, false), calibrate(ir, n, true)));
    if (!(gain > 0)) return NULL;
    int count = (n + BLOCK - 1) / BLOCK;
    struct area memory = area_new(sizeof(struct response) + count * sizeof(struct partition), true);
    struct response *r = memory.base;
    if (!r) return NULL;
    r->memory = memory;
    r->count = count;
    for (int b = 0; b < count; b++) {
        struct partition *q = &r->parts[b];
        for (int i = 0; i < BLOCK && b * BLOCK + i < n; i++) {
            frame v = ir[b * BLOCK + i];
            q->sum[i] = .5 * gain * (v.l + v.r);
            q->diff[i] = .5 * gain * (v.l - v.r);
        }
        fft(q->sum, N, false);
        fft(q->diff, N, false);
    }
    return r;
}
static void convolve(struct response *r, bin *acc, frame *data) {
    bin *x = r->parts[r->index].delay;
    for (int i = 0; i < BLOCK; i++)
        x[i] = data[i].l + I * data[i].r;
    memset(x + BLOCK, 0, BLOCK * sizeof *x);
    fft(x, N, false);
    memset(acc, 0, N * sizeof *acc);
    int pos = r->index;
    // X=L+iR, conj(X[-k])=L-iR. The sum and difference of the
    // channel filters recover each ear without cross-channel leakage.
    for (int j = 0; j < r->count; j++) {
        const struct partition *p = r->parts + j;
        const bin *old = r->parts[pos].delay;
        for (int i = 0; i < N; i++)
            acc[i] += p->sum[i] * old[i] + p->diff[i] * conjf(old[(N - i) & (N - 1)]);
        if (--pos < 0) pos = r->count - 1;
    }
    if (++r->index == r->count) r->index = 0;
    fft(acc, N, true);
    for (int i = 0; i < BLOCK; i++) {
        bin y = r->overlap[i] + acc[i];
        data[i] = (frame){crealf(y), cimagf(y)};
        r->overlap[i] = acc[i + BLOCK];
    }
}
static uint16_t u16(const uint8_t *p) { return p[0] | (uint16_t)p[1] << 8; }
static uint32_t u32(const uint8_t *p) { return u16(p) | (uint32_t)u16(p + 2) << 16; }
static float pcm(const uint8_t *p, int bytes, bool fp) {
    if (fp) {
        float f;
        memcpy(&f, p, 4);
        return f;
    }
    uint32_t v = bytes == 2   ? (uint32_t)u16(p) << 16
                 : bytes == 3 ? ((uint32_t)u16(p) << 8 | (uint32_t)p[2] << 24)
                              : u32(p);
    return (int32_t)v / 2147483648.f;
}
static double sinc(double t) { return fabs(t) < 1e-12 ? 1 : sin(M_PI * t) / (M_PI * t); }
static struct response *read_wave(const uint8_t *wav, size_t size) {
    if (size < 44 || memcmp(wav, "RIFF", 4) || u32(wav + 4) != size - 8 || memcmp(wav + 8, "WAVE", 4))
        return NULL;
    const uint8_t *fmt = NULL, *samples = NULL;
    uint32_t bytes = 0;
    for (size_t off = 12; off < size;) {
        if (size - off < 8) return NULL;
        uint32_t len = u32(wav + off + 4);
        if (len > size - off - 8 || (len & 1) > size - off - 8 - len) return NULL;
        if (!memcmp(wav + off, "fmt ", 4)) {
            if (fmt || len < 16) return NULL;
            fmt = wav + off + 8;
        }
        if (!memcmp(wav + off, "data", 4)) {
            if (!fmt || samples || !len) return NULL;
            samples = wav + off + 8;
            bytes = len;
        }
        off += 8 + len + (len & 1);
    }
    if (!samples) return NULL;
    unsigned rate = u32(fmt + 4), bits = u16(fmt + 14), format = u16(fmt), stride = bits / 4;
    if (rate < 44100 || rate > 192000 || u16(fmt + 2) != 2 ||
        !((format == 1 && (bits == 16 || bits == 24 || bits == 32)) || (format == 3 && bits == 32)) ||
        u16(fmt + 12) != stride || u32(fmt + 8) != stride * rate || bytes % stride ||
        bytes / stride > rate * 4)
        return NULL;
    int count = bytes / stride, n = ((int64_t)count * RATE + rate - 1) / rate;
    struct area tmp = area_new((size_t)(count + n) * sizeof(frame), true);
    frame *f = tmp.base;
    if (!f) return NULL;
    struct response *r = NULL;
    for (int i = 0; i < count; i++, samples += stride) {
        f[i] = (frame){pcm(samples, stride / 2, format == 3),
                       pcm(samples + stride / 2, stride / 2, format == 3)};
        if (!isfinite(f[i].l) || !isfinite(f[i].r) || fabsf(f[i].l) > 16 || fabsf(f[i].r) > 16) goto out;
    }
    if (rate != RATE) {
        double step = (double)rate / RATE, cut = fmin(1, 1 / step);
        for (int i = 0; i < n; i++) {
            double x = i * step, left = 0, right = 0;
            for (int j = (int)x - 15; j <= (int)x + 16; j++) {
                if (j < 0 || j >= count) continue;
                double w = step * cut * sinc((x - j) * cut) * sinc((x - j) / 16.);
                left += w * f[j].l;
                right += w * f[j].r;
            }
            f[count + i] = (frame){left, right};
        }
        f += count;
    }
    r = prepare(f, n);
out:
    area_free(&tmp);
    return r;
}
static struct response *wave(const char *path) {
    if (*path != '/') return NULL;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return NULL;
    struct stat st;
    struct response *r = NULL;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size >= 44 && st.st_size <= 8 * MIB) {
        struct area buf = area_new(st.st_size, true);
        size_t size = 0;
        while (buf.base && size < (size_t)st.st_size) {
            ssize_t n = read(fd, (char *)buf.base + size, st.st_size - size);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            size += n;
        }
        if (size == (size_t)st.st_size) r = read_wave(buf.base, size);
        area_free(&buf);
    }
    close(fd);
    return r;
}
static void spectrum(struct processor *p, struct studio_report *msg) {
    double bins[STUDIO_BINS] = {0};
    for (int i = 0; i < WINDOW; i++)
        p->analysis[i] *= .5 - .5 * cos(TAU * i / WINDOW);
    fft(p->analysis, WINDOW, false);
    for (int i = 1; i <= WINDOW / 2; i++) {
        int j = (int)lrint(log2(i * (double)RATE / WINDOW / 31.25) * (STUDIO_BINS - 1) / 9);
        double l = cabsf(p->analysis[i]), r = cabsf(p->analysis[WINDOW - i]);
        bins[j < 0 ? 0 : j >= STUDIO_BINS ? STUDIO_BINS - 1 : j] += l * l + r * r;
    }
    msg->kind = LEVELS;
    for (int i = 0; i < STUDIO_BINS; i++) {
        double level = 1 + 10 * log10(fmax(1e-12, bins[i] * 4 / (WINDOW * WINDOW))) / 72;
        msg->levels[i] = lrint(100 * fmin(1, fmax(level, 0)));
    }
}
struct processor *processor_new(void) {
    struct area a = area_new(sizeof(struct processor), true);
    struct processor *p = a.base;
    if (!p) return NULL;
    p->memory = a;
    p->stream.gain = 1;
    scene_init(p);
    sing_init(&p->sing);
    return p;
}
static void release_ir(struct response *r) {
    if (r) {
        struct area a = r->memory;
        area_free(&a);
    }
}
void processor_adopt(struct processor *current, struct processor *prepared) {
    struct response *old = current->ir;
    current->ir = prepared->ir;
    prepared->ir = old;
    current->scene = prepared->scene;
    if (current->apple != prepared->apple) fade_clear(&current->stream);
    current->apple = prepared->apple;
}
void processor_free(struct processor *p) {
    if (!p) return;
    struct area a = p->memory;
    release_ir(p->ir);
    area_free(&a);
}
bool processor_command(struct processor *p, const struct studio_command *c) {
    switch (c->op) {
    case CONFIGURE: {
        struct response *next = NULL;
        bool eq = false;
        for (size_t i = 0; i < LEN(c->bands); i++) {
            if (c->bands[i] < -9 || c->bands[i] > 9) return false;
            eq |= c->bands[i] != 0;
        }
        if (c->sing > 100) return false;
        if (*c->path) {
            if (c->path[PATH_MAX - 1] || !(next = wave(c->path))) return false;
        } else if (eq) {
            frame ir[EQ];
            design(c->bands, ir);
            if (!(next = prepare(ir, EQ))) return false;
        }
        release_ir(p->ir);
        p->ir = next;
        p->scene = c->scene;
        p->apple = c->apple;
        // A worker starts with it. Later changes arrive as SING, which
        // processor_adopt leaves to the live processor.
        sing_set(&p->sing, c->sing);
        fade_clear(&p->stream);
        return true;
    }
    case STREAM_GAIN:
        if (!(c->gain >= 0 && c->gain <= 1)) return false;
        p->stream.gain = c->gain;
        return true;
    case ARM_FADE:
        if (p->apple && p->track && p->generation == c->generation) {
            p->stream.s.incoming = true;
            fade_arm(&p->stream, c->ms, c->remaining_ms);
        }
        return true;
    case TRANSITION: {
        p->generation = c->generation;
        p->reported = 0;
        struct mix_options mix = c->mix;
        // Legacy commands have no settings. A configured zero sensitivity
        // is intentional and must survive this handoff.
        if (!mix.seconds && !mix.enabled && !mix.adaptive && !mix.tempo && !mix.loudness && !mix.energy)
            mix = MIX_DEFAULTS;
        fade_begin(&p->stream, p->apple && p->track ? c->ms : 0, mix);
        return true;
    }
    case RESET_TRACK:
        p->generation = c->generation;
        p->reported = 0;
        fade_clear(&p->stream);
        sing_reset(&p->sing);
        p->cursor = p->fade = 0;
        memset(p->history, 0, sizeof p->history);
        if (p->ir) {
            for (int i = 0; i < p->ir->count; i++)
                memset(p->ir->parts[i].delay, 0, sizeof p->ir->parts[i].delay);
            memset(p->ir->overlap, 0, sizeof p->ir->overlap);
        }
        return true;
    case APPLE_TRACK:
        p->track = c->apple;
        if (!p->track) fade_clear(&p->stream);
        return true;
    case MONITOR:
        p->monitor = c->meter;
        p->samples = 0;
        return true;
    case SING:
        if (c->sing > 100) return false;
        sing_set(&p->sing, c->sing);
        return true;
    default:
        return false;
    }
}
static inline void bounded(frame *x) {
    if (!isfinite(x->l)) x->l = 0;
    if (!isfinite(x->r)) x->r = 0;
    float peak = fmaxf(fabsf(x->l), fabsf(x->r));
    if (peak > 1) {
        x->l /= peak;
        x->r /= peak;
    }
}
bool processor_run(struct processor *p, frame data[BLOCK], struct studio_report *report) {
    bool ready = false;
    for (int i = 0; i < BLOCK; i++)
        bounded(&data[i]);
    if (p->apple && p->track) {
        bool mixing = p->stream.s.left > 0;
        // The upstream volume change can arrive several blocks later.
        // Don't store those samples for playback after unmute.
        if (!p->stream.gain) memset(data, 0, BLOCK * sizeof *data);
        fade_run(&p->stream, data);
        if (mixing)
            for (int i = 0; i < BLOCK; i++) bounded(data + i);
    }
    if (p->monitor) {
        for (int i = 0; i < BLOCK; i++)
            p->analysis[p->samples++] = data[i].l + I * data[i].r;
        if (p->samples == WINDOW) {
            p->samples = 0;
            spectrum(p, report);
            ready = true;
        }
    }
    // Sing reads the stereo image before anything widens or reverberates it.
    sing_run(&p->sing, data);
    if ((p->track && p->scene) || p->fade)
        for (int i = 0; i < BLOCK; i++)
            headphone(p, data + i);
    if (p->ir) {
        convolve(p->ir, p->scratch, data);
        for (int i = 0; i < BLOCK; i++)
            bounded(&data[i]);
    }
    if (p->apple && p->track && !p->stream.gain) memset(data, 0, BLOCK * sizeof *data);
    unsigned delay = p->stream.s.delay / (RATE / 1000);
    // Report the final hold (including a sub-block beat adjustment) exactly.
    // Otherwise the threshold for ongoing changes can leave lyrics early.
    bool steady = p->stream.s.delay == p->stream.s.goal || (p->stream.s.left && p->stream.s.mixed);
    if (!ready && (delay > p->reported + 15 || delay + 15 < p->reported ||
                   (delay != p->reported && (steady || !delay)))) {
        report->kind = LATENCY;
        report->generation = p->generation;
        report->delay_ms = p->reported = delay;
        return true;
    }
    return ready;
}
