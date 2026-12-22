// SPDX-License-Identifier: GPL-3.0-only
// Two-deck DSP port of src/AutoMix.cs, with a bounded local PCM stream worker.
#include "app.h"
#include "mix.h"
#include "sys.h"
#include <fcntl.h>
#include <linux/sched.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/socket.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>

static inline float clamp(float n, float low, float high) {
    return n < low ? low : n > high ? high : n;
}
#include "tools/mix_generated.h"

typedef struct mix_frame frame;
_Static_assert(sizeof(frame) == 8, "stereo F32 wire format");
struct mixer {
    struct area arena;
    struct beat beat;
    int rate, cursor, available, active, from, length, elapsed, loop, waiting, silent, last_beat;
    frame old_bass, new_bass, last, seam;
    float coefficient, limiter, release, old_energy, new_energy, sensitivity, averaging;
    enum mix_action action;
    bool adaptive, incoming, boost;
    frame history[];
};

static frame clean(frame a) { return isfinite(a.l) && isfinite(a.r) ? a : (frame){0}; }
static float power(frame a) { return a.l * a.l + a.r * a.r; }
static frame gain(frame a, float g) { return (frame){a.l * g, a.r * g}; }
static frame lerp(frame a, frame b, float t) {
    return (frame){a.l * (1 - t) + b.l * t, a.r * (1 - t) + b.r * t};
}
static void lowpass(frame *a, frame b, float t) {
    a->l += (b.l - a->l) * t;
    a->r += (b.r - a->r) * t;
}
static void reset(struct mixer *m) {
    m->action = MIX_DIRECT;
    m->available = m->cursor = m->silent = m->length = 0;
    m->beat = (struct beat){0};
    m->limiter = 1;
    m->old_bass = m->new_bass = m->last = (frame){0};
    m->old_energy = m->new_energy = 0;
}
struct mixer *mix_new(int hz) {
    if (hz < 8000 || hz > MIX_MAX_RATE) return NULL;
    struct area arena = area_new(sizeof(struct mixer) + 2 * hz * sizeof(frame), true);
    struct mixer *m = arena.base;
    if (!m) return NULL;
    m->arena = arena;
    m->rate = hz;
    mix_coefficients(hz, &m->coefficient, &m->averaging, &m->release);
    reset(m);
    return m;
}
void mix_free(struct mixer *m) {
    if (!m) return;
    struct area storage = m->arena;
    area_free(&storage);
}
int mix_last_beat(const struct mixer *m) { return m->last_beat; }
int mix_frames(const struct mixer *m) { return m->length; }

void mix_request(struct mixer *m, enum mix_action action, int deck, int ms, struct mix_options o) {
    m->from = m->active;
    m->active = deck & 1;
    if (action == MIX_DIRECT || action == MIX_CLEAR) {
        reset(m);
        m->action = action;
        return;
    }
    m->boost = o.energy;
    m->adaptive = o.adaptive;
    m->sensitivity = clamp(o.loudness, 0, 100) / 100.f;
    m->new_energy = 0;
    int beat =
        o.adaptive && o.tempo > 0 ? beat_period(&m->beat, m->rate, (int)clamp(o.tempo, 0, 100)) : 0;
    m->last_beat = beat;
    int max = m->rate * (int)clamp(ms, 500, 10000) / 1000;
    m->length = beat && beat < max ? max / beat * beat : max;
    m->elapsed = m->waiting = 0;
    m->incoming = false;
    m->new_bass = (frame){0};
    m->action = action;
    if (action == MIX_ECHO) {
        m->seam = m->last;
        m->loop = beat ? beat : m->rate / 4;
        if (m->available < m->loop || m->silent > m->rate / 2) {
            reset(m);
            return;
        }
        if (!beat && m->length > m->rate / 2) m->length = m->rate / 2;
    }
    m->beat = (struct beat){0};
    m->available = 0;
}
static frame blend(struct mixer *m, frame old, frame next, float t) {
    lowpass(&m->old_bass, old, m->coefficient);
    m->new_energy += (power(next) - m->new_energy) * m->averaging;
    float center = 4 * t * (1 - t);
    if (m->old_energy > 1e-7f && m->new_energy > 1e-7f) {
        float ratio = (m->old_energy - m->new_energy) / (m->old_energy + m->new_energy);
        next = gain(next, 1 + center * clamp(ratio, -.5f, .5f) * m->sensitivity * .6f);
    }
    lowpass(&m->new_bass, next, m->coefficient);
    float high = mix_curve(t, false);
    frame mix = lerp(m->old_bass, m->new_bass, mix_curve(t, m->adaptive));
    float down = sqrtf(1 - high), up = sqrtf(high);
    mix.l += (old.l - m->old_bass.l) * down;
    mix.r += (old.r - m->old_bass.r) * down;
    mix.l += (next.l - m->new_bass.l) * up;
    mix.r += (next.r - m->new_bass.r) * up;
    if (m->boost) mix = gain(mix, 1 + .12f * center);
    float peak = fmaxf(fabsf(mix.l), fabsf(mix.r));
    m->limiter = fminf(m->limiter + m->release * (1 - m->limiter), .96f / fmaxf(.96f, peak));
    return gain(mix, m->limiter);
}
void mix_render(struct mixer *m, const frame *a, const frame *b, frame *out, size_t count) {
    int rate = m->rate, cap = rate * 2;
    const frame *source = m->active ? b : a, *from = m->from ? b : a;
    for (size_t i = 0; i < count; i++) {
        frame sample = source ? clean(source[i]) : (frame){0};
        float p = power(sample);
        frame y = sample;
        if (m->action == MIX_ECHO || m->action == MIX_OVERLAP) {
            if (p > 1e-9f) m->incoming = true;
            frame old;
            if (m->action == MIX_OVERLAP)
                old = from ? from[i] : (frame){0};
            else {
                int pos = m->cursor - m->loop;
                old = m->history[pos < 0 ? pos + cap : pos];
                int age = m->waiting + m->elapsed, phase = age % m->loop;
                if (!phase) m->seam = m->last;
                if (phase < rate / 250) old = lerp(m->seam, old, smooth(250.f * phase / rate));
                old = gain(old, fmaxf(0, 1 - (float)age / m->length));
            }
            old = clean(old);
            if (!m->incoming && ++m->waiting >= rate / 5 && m->action == MIX_OVERLAP)
                m->incoming = true;
            int duration = m->action == MIX_ECHO ? m->length - m->waiting : m->length;
            y = duration > 0 ? blend(m, old, sample, (float)m->elapsed / duration) : sample;
            m->history[m->cursor] = m->action == MIX_ECHO ? old : sample;
            if (duration <= 0 || (m->incoming && ++m->elapsed >= duration)) {
                m->action = MIX_DIRECT;
                m->old_bass = m->new_bass;
                m->old_energy = m->new_energy;
                m->available = 0;
            }
        } else {
            if (m->limiter < .9999f) {
                m->limiter += m->release * (1 - m->limiter);
                y = gain(y, m->limiter);
            }
            if (m->action == MIX_CLEAR) {
                out[i] = y;
                continue;
            }
            m->history[m->cursor] = sample;
            m->old_energy += (p - m->old_energy) * m->averaging;
            if (m->available < cap) m->available++;
            lowpass(&m->old_bass, sample, m->coefficient);
        }
        m->last = y;
        if (++m->cursor == cap) m->cursor = 0;
        if (p > 1e-9f)
            m->silent = 0;
        else if (m->silent < rate)
            m->silent++;
        beat_push(&m->beat, p, rate);
        out[i] = y;
    }
}

// The mixer runs outside the display loop. Both decoders receive pinned
// descriptors and an explicit demuxer, never an arbitrary URL or playlist.
// We retain at most one transition from each deck, even for a long album.
enum { RATE = 48000, BLOCK = 1024 };
struct decoder {
    pid_t pid;
    int fd;
};
struct stream {
    struct ring *ring;
    struct mixer *m;
    frame block[BLOCK], out[BLOCK];
    int sink;
    uint64_t emitted;
};

static bool decoder_open(struct decoder *d, int audio, const char *format, double seek) {
    int pipes[2];
    if (pipe2(pipes, O_CLOEXEC)) return false;
    pid_t parent = getpid();
    struct clone_args args = {.exit_signal = SIGCHLD};
    long pid = pear_syscall6(SYS_clone3, (long)&args, sizeof args, 0, 0, 0, 0);
    if (!pid) {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != parent || dup2(pipes[1], 1) < 0 ||
            dup2(audio, 3) < 0 || fcntl(3, F_SETFD, 0) ||
            pear_syscall6(SYS_close_range, 4, UINT_MAX, 0, 0, 0, 0) < 0)
            _exit(126);
        char offset[32];
        uint64_t us = (uint64_t)(seek * 1000000 + .5);
        snprintf(offset, sizeof offset, "%llu.%06u", (unsigned long long)(us / 1000000),
                 (unsigned)(us % 1000000));
        char *const argv[] = {"ffmpeg",
                              "-nostdin",
                              "-loglevel",
                              "quiet",
                              "-threads",
                              "1",
                              "-filter_threads",
                              "1",
                              "-protocol_whitelist",
                              "file",
                              "-f",
                              (char *)format,
                              "-ss",
                              offset,
                              "-i",
                              "/proc/self/fd/3",
                              "-map",
                              "0:a:0",
                              "-vn",
                              "-sn",
                              "-dn",
                              "-ac",
                              "2",
                              "-ar",
                              "48000",
                              "-f",
                              "f32le",
                              "pipe:1",
                              NULL};
        execv("/usr/bin/ffmpeg", argv);
        _exit(127);
    }
    close(pipes[1]);
    if (pid < 0) {
        close(pipes[0]);
        return false;
    }
    d->pid = (pid_t)pid;
    d->fd = pipes[0];
    return true;
}
static bool decoder_finish(struct decoder *d, bool cancel) {
    if (d->pid <= 0) return false;
    if (cancel) kill(d->pid, SIGKILL);
    close(d->fd);
    int status = 0;
    pid_t pid;
    do pid = waitpid(d->pid, &status, 0);
    while (pid < 0 && errno == EINTR);
    d->pid = 0;
    return pid > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
static int transfer(struct stream *s, int fd, void *p, unsigned bytes) {
    unsigned done = 0;
    while (done < bytes) {
        char *at = (char *)p + done;
        bool submitted = fd == s->sink ? ring_write_fd(s->ring, fd, at, bytes - done, 1)
                                       : ring_read_fd(s->ring, fd, at, bytes - done, 1);
        uint64_t tag;
        int result;
        bool more;
        if (!submitted || ring_next(s->ring, &tag, &result, &more, true) != 1 || tag != 1 ||
            result < 0 || (unsigned)result > bytes - done)
            return -1;
        if (!result) break;
        done += (unsigned)result;
    }
    return (int)done;
}
static int frames(struct stream *s, struct decoder *d, frame *p, int n) {
    int bytes = transfer(s, d->fd, p, (unsigned)n * sizeof(frame));
    return bytes < 0 || bytes % (int)sizeof(frame) ? -1 : bytes / (int)sizeof(frame);
}
static bool emit(struct stream *s, const frame *a, const frame *b, int count) {
    while (count > 0) {
        int n = count < BLOCK ? count : BLOCK;
        mix_render(s->m, a, b, s->out, n);
        int bytes = n * (int)sizeof(frame);
        if (transfer(s, s->sink, s->out, bytes) != bytes) return false;
        s->emitted += n;
        if (a) a += n;
        if (b) b += n;
        count -= n;
    }
    return true;
}
struct tail {
    frame *samples;
    int cap, cursor;
};
static bool drain(struct stream *s, struct tail *t, const frame *b, int n) {
    while (n > 0) {
        int part = t->cap - t->cursor;
        if (part > n) part = n;
        if (!emit(s, t->samples + t->cursor, b, part)) return false;
        t->cursor = (t->cursor + part) % t->cap;
        if (b) b += part;
        n -= part;
    }
    return true;
}
// Streaming RIFF uses unknown lengths. The pipe is deliberately non-seekable.
static unsigned char wav[] = {'R', 'I', 'F',  'F',  255, 255, 255, 255,  'W', 'A', 'V',
                              'E', 'f', 'm',  't',  ' ', 16,  0,   0,    0,   3,   0,
                              2,   0,   0x80, 0xbb, 0,   0,   0,   0xdc, 5,   0,   8,
                              0,   32,  0,    'd',  'a', 't', 'a', 255,  255, 255, 255};
static bool pump(struct stream *s, struct decoder *a, struct decoder *b, struct area *scratch,
                 struct mix_options o) {
    int cap = (int)clamp(o.seconds, 1, 10) * RATE;
    struct tail t = {take(scratch, cap * sizeof(frame)), cap, 0};
    frame *intro = take(scratch, cap * sizeof(frame));
    if (!t.samples || !intro) return false;
    int head = frames(s, b, intro, cap);
    if (head <= 0) return false;
    int kept = frames(s, a, t.samples, cap);
    if (kept <= 0 || transfer(s, s->sink, wav, sizeof wav) != sizeof wav) return false;
    int64_t total = kept;
    while (kept == cap) {
        int n = frames(s, a, s->block, BLOCK);
        if (n < 0) return false;
        if (!n) break;
        int prev = t.cursor;
        if (!drain(s, &t, NULL, n)) return false;
        int first = cap - prev < n ? cap - prev : n;
        memcpy(t.samples + prev, s->block, first * sizeof(frame));
        if (n > first) memcpy(t.samples, s->block + first, (n - first) * sizeof(frame));
        total += n;
    }
    if (!decoder_finish(a, false)) return false;
    int ms = mix_window(o.seconds, (double)total / RATE, 0, 1);
    if (head < cap) {
        int incoming_ms = mix_window(o.seconds, (double)head / RATE, 0, 1);
        if (incoming_ms < ms) ms = incoming_ms;
    }
    int n = RATE * ms / 1000;
    if (n > kept || n > head || !drain(s, &t, NULL, kept - n)) return false;
    if (n) {
        // Retain the whole ending, even when the best beat-aligned transition
        // is shorter than the user's requested length.
        int beat =
            o.adaptive && o.tempo > 0 ? beat_period(&s->m->beat, RATE, (int)clamp(o.tempo, 0, 100)) : 0;
        if (beat && beat < n) {
            if (!drain(s, &t, NULL, n % beat)) return false;
            n -= n % beat;
        }
        int lead = 0;
        while (lead < RATE / 5 - 1 && power(clean(intro[lead])) <= 1e-9f) lead++;
        mix_request(s->m, MIX_OVERLAP, 1, ms, o);
        s->m->length = n - lead;
        if (!drain(s, &t, intro, n)) return false;
    } else
        mix_request(s->m, MIX_DIRECT, 1, 0, o);
    if (!emit(s, NULL, intro + n, head - n)) return false;
    while (head == cap) {
        int part = frames(s, b, s->block, BLOCK);
        if (part < 0) return false;
        if (!part) break;
        if (!emit(s, NULL, s->block, part)) return false;
    }
    return decoder_finish(b, false);
}
static bool worker(int in1, const char *fmt1, int in2, const char *fmt2, int sink,
                   struct mix_options o) {
    struct stream s = {.sink = sink};
    struct decoder a = {0}, b = {0};
    struct area scratch = area_new((size_t)clamp(o.seconds, 1, 10) * RATE * sizeof(frame) * 2, true);
    s.m = mix_new(RATE);
    s.ring = ring_open(false);
    bool ok = scratch.base && s.m && s.ring && decoder_open(&a, in1, fmt1, 0) &&
              decoder_open(&b, in2, fmt2, 0) && pump(&s, &a, &b, &scratch, o);
    decoder_finish(&a, true);
    decoder_finish(&b, true);
    ring_close(s.ring);
    mix_free(s.m);
    area_free(&scratch);
    return ok;
}
static bool continuous_worker(int audio, const char *format, int control, int output,
                              struct mix_options options, double speed, double seek);
static int fork_stream(struct ring *r, int fd1, const char *fmt1, int fd2, const char *fmt2,
                       struct mix_options options, pid_t *pid, double speed, double seek) {
    if (!r || !pid || !fmt1 || fd1 < 0 || fd2 < 0 || access("/usr/bin/ffmpeg", X_OK)) return -1;
    int pipes[2];
    if (pipe2(pipes, O_CLOEXEC)) return -1;
    struct clone_args args = {.exit_signal = SIGCHLD};
    pid_t parent = getpid();
    long child = pear_syscall6(SYS_clone3, (long)&args, sizeof args, 0, 0, 0, 0);
    if (!child) {
        sigset_t mask;
        sigemptyset(&mask);
        sigaddset(&mask, SIGPIPE);
        if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != parent ||
            sigprocmask(SIG_SETMASK, &mask, NULL))
            _exit(125);
        ring_pin_worker(r);
        int left = fcntl(fd1, F_DUPFD_CLOEXEC, 6);
        int right = fcntl(fd2, F_DUPFD_CLOEXEC, 6);
        int output = fcntl(pipes[1], F_DUPFD_CLOEXEC, 6);
        if (left < 0 || right < 0 || output < 0 || dup2(left, 3) < 0 || dup2(right, 4) < 0 ||
            dup2(output, 5) < 0 || pear_syscall6(SYS_close_range, 6, UINT_MAX, 0, 0, 0, 0) < 0 ||
            prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || !child_allow_only_music())
            _exit(126);
        bool ok = fmt2 ? worker(3, fmt1, 4, fmt2, 5, options)
                       : continuous_worker(3, fmt1, 4, 5, options, speed, seek);
        _exit(ok ? 0 : 1);
    }
    close(pipes[1]);
    if (child < 0) {
        close(pipes[0]);
        return -1;
    }
    *pid = (pid_t)child;
    return pipes[0];
}

// C# MixSettings stores typed, PascalCase fields. Validate into a draft
// before applying so malformed imports cannot partially change playback.
static bool setting_bool(json_t *obj, const char *key, bool *dest, bool invert) {
    json_t *v = json_object_get(obj, key);
    if (!v || json_is_null(v)) return true;
    if (!json_is_boolean(v)) return false;
    *dest = json_is_true(v) != invert;
    return true;
}
static bool setting_int(json_t *obj, const char *key, int *dest, int lo, int hi) {
    json_t *v = json_object_get(obj, key);
    if (!v) return true;
    json_int_t n = json_integer_value(v);
    if (!json_is_integer(v) || n < lo || n > hi) return false;
    *dest = (int)n;
    return true;
}
bool mix_load(struct mix_options *o, json_t *obj) {
    struct mix_options m = MIX_DEFAULTS;
    if (!o || !json_is_object(obj) || !setting_int(obj, "Seconds", &m.seconds, 1, 10) ||
        !setting_int(obj, "Tempo", &m.tempo, 0, 100) ||
        !setting_int(obj, "Loudness", &m.loudness, 0, 100) ||
        !setting_bool(obj, "Enabled", &m.enabled, false) ||
        !setting_bool(obj, "Adaptive", &m.adaptive, false) ||
        !setting_bool(obj, "Apple", &m.apple, false) || !setting_bool(obj, "Skips", &m.skips, false) ||
        !setting_bool(obj, "Albums", &m.albums, false) ||
        !setting_bool(obj, "Playlists", &m.playlists, false) ||
        !setting_bool(obj, "Autoplay", &m.autoplay, false) ||
        !setting_bool(obj, "Live", &m.live, false) || !setting_bool(obj, "Dj", &m.dj, false) ||
        !setting_bool(obj, "Energy", &m.energy, false))
        return false;
    *o = m;
    return true;
}
json_t *mix_save(struct mix_options o) {
    return json_pack("{s:b,s:i,s:b,s:b,s:b,s:b,s:b,s:b,s:b,s:i,s:i,s:b,s:b}", "Enabled", o.enabled,
                     "Seconds", o.seconds, "Adaptive", o.adaptive, "Apple", o.apple, "Skips", o.skips,
                     "Albums", o.albums, "Playlists", o.playlists, "Live", o.live, "Dj", o.dj, "Tempo",
                     o.tempo, "Loudness", o.loudness, "Energy", o.energy, "Autoplay", o.autoplay);
}
static bool percent(json_t *obj, const char *key, int *field) {
    json_t *v = json_object_get(obj, key);
    if (!v || json_is_null(v)) return true;
    double n = json_number_value(v);
    if (!json_is_number(v) || !(n >= 0 && n <= 1)) return false;
    *field = (int)nearbyint(n * 100);
    return true;
}
static bool within_depth(json_t *node, unsigned remaining) {
    if (!json_is_array(node) && !json_is_object(node)) return true;
    if (!remaining) return false;
    const char *key;
    json_t *value;
    size_t i;
    json_object_foreach(node, key, value) if (!within_depth(value, remaining - 1)) return false;
    json_array_foreach(node, i, value) if (!within_depth(value, remaining - 1)) return false;
    return true;
}
bool mix_import(struct mix_options *o, const char *json) {
    if (!o || !json || !*json || strnlen(json, 8193) > 8192) return false;
    json_t *root = json_loads(json, JSON_REJECT_DUPLICATES, NULL);
    json_t *d = json_object_get(root, "data");
    if (!d || json_is_null(d)) d = root;
    struct mix_options m = *o;
    json_t *exclude = json_object_get(d, "exclusions");
    json_t *duration = json_object_get(d, "durationSec"),
           *ms = json_object_get(d, "normalizeDurationMs");
    bool dj = ms || json_object_get(d, "energyBoost");
    bool cross = duration || json_object_get(d, "skipEnabled") ||
                 json_object_get(d, "tempoSensitivity") || json_object_get(d, "loudnessSensitivity");
    bool ok = within_depth(root, 6) && (dj || cross || exclude) &&
              (!exclude || json_is_object(exclude) || json_is_null(exclude)) &&
              setting_bool(d, "enabled", &m.enabled, false) &&
              setting_bool(d, "skipEnabled", &m.skips, false) &&
              setting_bool(d, "energyBoost", &m.energy, false) &&
              percent(d, "tempoSensitivity", &m.tempo) &&
              percent(d, "loudnessSensitivity", &m.loudness) &&
              setting_bool(exclude, "albums", &m.albums, true) &&
              setting_bool(exclude, "playlists", &m.playlists, true) &&
              setting_bool(exclude, "autoplay", &m.autoplay, true) &&
              setting_bool(exclude, "liveAlbums", &m.live, true) &&
              setting_bool(exclude, "djMixes", &m.dj, true);
    m.adaptive = dj || (!cross && m.adaptive);
    double seconds = m.seconds;
    if (duration && !json_is_null(duration)) {
        ok &= json_is_number(duration);
        seconds = json_number_value(duration);
    } else if (ms && !json_is_null(ms)) {
        ok &= json_is_integer(ms);
        seconds = json_integer_value(ms) / 1000.;
    }
    m.seconds = (int)fmin(10, fmax(1, nearbyint(seconds)));
    json_decref(root);
    if (ok) *o = m;
    return ok;
}
static bool excluded(struct mix_options o, const char *album) {
    return (!o.dj && strcasestr(album, "DJ Mix")) ||
           (!o.live && (strcasestr(album, "(Live") || strcasestr(album, "[Live") ||
                        !strncasecmp(album, "Live at ", 8)));
}
bool mix_allows(struct mix_options o, bool automatic, bool playlist, const char *album,
                const char *next) {
    return o.enabled && (automatic || o.skips) && (!playlist || o.playlists) &&
           (o.albums || !*album || strcmp(album, next)) && !excluded(o, album) && !excluded(o, next);
}
int mix_stream_ms(struct mix_options o, bool eligible, const char *current, const char *next) {
    if (!eligible || !o.enabled || !o.apple || !current || !next || !*current || !*next ||
        !strcmp(current, next) || !strncmp(current, "ra.", 3) || !strncmp(next, "ra.", 3))
        return 0;
    return (int)clamp(o.seconds, 1, MIX_STREAM_SECONDS) * 1000;
}

int mix_stream(struct ring *r, int fd1, const char *fmt1, int fd2, const char *fmt2,
               struct mix_options options, pid_t *pid) {
    return fmt2 ? fork_stream(r, fd1, fmt1, fd2, fmt2, options, pid, 1, 0) : -1;
}

int mix_continuous(struct ring *r, int fd, const char *format, struct mix_options options, double speed,
                   double seek, pid_t *pid, int *control) {
    int pair[2];
    if (!control || !(seek >= 0 && seek <= 1e9) ||
        socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair))
        return -1;
    int audio = fork_stream(r, fd, format, pair[1], NULL, options, pid, speed, seek);
    close(pair[1]);
    if (audio < 0)
        close(pair[0]);
    else
        *control = pair[0];
    return audio;
}

// Best-effort duration for the UI and the incoming track's short-song cap.
// The audio stream itself never depends on container duration estimates.
static double probe(int audio, const char *format) {
    int pipes[2];
    if (pipe2(pipes, O_CLOEXEC)) return 0;
    pid_t parent = getpid();
    struct clone_args args = {.exit_signal = SIGCHLD};
    long pid = pear_syscall6(SYS_clone3, (long)&args, sizeof args, 0, 0, 0, 0);
    if (!pid) {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != parent || dup2(pipes[1], 1) < 0 ||
            dup2(audio, 3) < 0 || fcntl(3, F_SETFD, 0) ||
            pear_syscall6(SYS_close_range, 4, UINT_MAX, 0, 0, 0, 0) < 0)
            _exit(126);
        char *const argv[] = {"ffprobe",
                              "-loglevel",
                              "quiet",
                              "-protocol_whitelist",
                              "file",
                              "-f",
                              (char *)format,
                              "-show_entries",
                              "format=duration",
                              "-of",
                              "default=noprint_wrappers=1:nokey=1",
                              "/proc/self/fd/3",
                              NULL};
        execv("/usr/bin/ffprobe", argv);
        _exit(127);
    }
    close(pipes[1]);
    char buf[64] = {0};
    ssize_t n = read(pipes[0], buf, sizeof buf - 1);
    close(pipes[0]);
    if (pid <= 0) return 0;
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    double length = n > 0 && WIFEXITED(status) && !WEXITSTATUS(status) ? strtod(buf, NULL) : 0;
    return length > 0 && length <= 1e9 ? length : 0;
}

static int next_file(struct stream *s, const char *path) {
    uint64_t tag;
    int result;
    bool more;
    if (!ring_open_local(s->ring, path, false, 2) ||
        ring_next(s->ring, &tag, &result, &more, true) != 1 || tag != 2 || result < 0)
        return -1;
    return result;
}
static bool notify(int control, enum mix_signal_kind kind, unsigned serial, uint64_t start,
                   double duration) {
    struct mix_signal state = {kind, serial, (double)start / RATE, duration};
    return send(control, &state, sizeof state, MSG_NOSIGNAL) == sizeof state;
}
static double playback_speed(double speed) { return speed >= .5 && speed <= 2 ? speed : 1; }
// The front end owns the queue. Ask at the transition, not at file load,
// so inserts, moves, shuffle, repeat, removals and album exclusions survive
// long tracks. Stale skip commands cannot skip an additional deck.
static bool request_target(int control, unsigned serial, struct mix_target *target) {
    if (!notify(control, MIX_WANT, serial, 0, 0)) return false;
    for (;;) {
        ssize_t n = recv(control, target, sizeof *target, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n != sizeof *target) return false;
        if (!target->skip && serial == target->serial) return true;
    }
}
static bool skip_requested(int control, unsigned serial) {
    struct mix_target cmd;
    return recv(control, &cmd, sizeof cmd, MSG_DONTWAIT) == sizeof cmd && cmd.skip &&
           cmd.serial == serial;
}
// Hold at most one transition of the outgoing song in a circular buffer.
// Every full block is emitted exactly once, including the head left over
// from the preceding transition.
static int keep_tail(struct stream *s, struct decoder *d, struct tail *t, int initial, int control,
                     unsigned serial, bool *skip, uint64_t *total) {
    int n = frames(s, d, t->samples + initial, t->cap - initial);
    if (n < 0) return -1;
    int kept = initial + n;
    *total += n;
    while (kept == t->cap) {
        if (skip_requested(control, serial)) {
            *skip = true;
            break;
        }
        int count = frames(s, d, s->block, BLOCK);
        if (count < 0) return -1;
        if (!count) break;
        int prev = t->cursor;
        if (!drain(s, t, NULL, count)) return -1;
        int first = t->cap - prev < count ? t->cap - prev : count;
        memcpy(t->samples + prev, s->block, first * sizeof(frame));
        if (first < count) memcpy(t->samples, s->block + first, (count - first) * sizeof(frame));
        *total += count;
    }
    return kept;
}

static int lookahead(struct mix_options o, double speed, double duration) {
    int frames = (int)(clamp(o.seconds, 1, 10) * RATE * speed);
    // A short track can only contribute a third of its duration. Avoid
    // committing the following choice at startup for brief snippets.
    if (duration > 0 && duration / 3 * RATE < frames)
        frames = (int)fmax(RATE / 2, ceil(duration / 3 * RATE));
    return frames;
}

static bool run_queue(struct stream *s, int control, struct decoder *current, struct decoder *incoming,
                      struct area *scratch, struct mix_options o, double speed, double seek,
                      double duration) {
    enum { MAX_FADE = 20 * RATE }; // 10 seconds at up to 2x playback.
    frame *a = take(scratch, MAX_FADE * sizeof *a), *b = take(scratch, MAX_FADE * sizeof *b);
    if (!a || !b || !notify(control, MIX_LENGTH, 0, 0, duration) ||
        transfer(s, s->sink, wav, sizeof wav) != sizeof wav)
        return false;
    unsigned serial = 0;
    int leftover = 0;
    uint64_t total = 0;
    for (;;) {
        speed = playback_speed(speed);
        int cap = lookahead(o, speed, duration);
        struct tail t = {a, cap, 0};
        bool skip = false;
        int kept = keep_tail(s, current, &t, leftover, control, serial, &skip, &total);
        if (kept < 0 || !total) return false;
        if (!decoder_finish(current, skip) && !skip) return false;
        struct mix_target target;
        if (!request_target(control, serial, &target)) return false;
        if (!*target.path) return drain(s, &t, NULL, kept);
        const char *format = local_demuxer(target.path);
        int fd = format ? next_file(s, target.path) : -1;
        double next_length = fd >= 0 ? probe(fd, format) : 0;
        bool ok = fd >= 0 && decoder_open(incoming, fd, format, 0);
        if (fd >= 0) close(fd);
        o = target.options;
        speed = playback_speed(target.speed);
        int next_cap = lookahead(o, speed, next_length);
        int head = ok ? frames(s, incoming, b, next_cap) : -1;
        if (head <= 0) {
            notify(control, MIX_FAILED, serial, 0, 0);
            return drain(s, &t, NULL, kept);
        }
        // At normal EOF use the exact decoded duration. For a skip, the
        // outgoing deck is deliberately cut at the end of its held tail.
        double length = skip && duration > 0 ? duration : seek + (double)total / RATE;
        int ms = o.enabled ? mix_window(o.seconds, length, seek, speed) : 0;
        if (head < next_cap || next_length > 0) {
            int limit =
                mix_window(o.seconds, head < next_cap ? (double)head / RATE : next_length, 0, speed);
            if (ms > limit) ms = limit;
        }
        int n = (int)llround(ms * speed * RATE / 1000.);
        if (n > kept) n = kept;
        if (n > head) n = head;
        if (!skip && !drain(s, &t, NULL, kept - n)) return false;
        if (n) {
            int beat = o.adaptive && o.tempo > 0
                           ? beat_period(&s->m->beat, RATE, (int)clamp(o.tempo, 0, 100))
                           : 0;
            if (beat && beat < n) {
                if (!skip && !drain(s, &t, NULL, n % beat)) return false;
                n -= n % beat;
            }
            int lead = 0;
            while (lead < n - 1 && lead < RATE / 5 - 1 && power(clean(b[lead])) <= 1e-9f) lead++;
            mix_request(s->m, MIX_OVERLAP, 1, ms, o);
            s->m->length = n - lead;
        } else
            mix_request(s->m, MIX_DIRECT, 0, 0, o);
        if (!notify(control, MIX_CUE, ++serial, s->emitted, next_length) || (n && !drain(s, &t, b, n)))
            return false;
        // Promote B without resetting the beat/energy history collected
        // during overlap. Future decoder output is always the A argument.
        s->m->active = 0;
        leftover = head - n;
        memcpy(a, b + n, leftover * sizeof *a);
        total = head;
        *current = *incoming;
        incoming->pid = 0;
        duration = next_length;
        seek = 0;
    }
}

static bool continuous_worker(int audio, const char *format, int control, int output,
                              struct mix_options options, double speed, double seek) {
    struct stream stream = {.sink = output};
    struct decoder current = {0}, incoming = {0};
    struct area scratch = area_new((size_t)40 * RATE * sizeof(frame), true);
    stream.m = mix_new(RATE);
    stream.ring = ring_open(false);
    double duration = probe(audio, format);
    bool ok = scratch.base && stream.m && stream.ring && decoder_open(&current, audio, format, seek);
    close(audio);
    if (ok)
        ok = run_queue(&stream, control, &current, &incoming, &scratch, options, speed, seek, duration);
    decoder_finish(&current, true);
    decoder_finish(&incoming, true);
    ring_close(stream.ring);
    mix_free(stream.m);
    area_free(&scratch);
    return ok;
}
