// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "controls.h"
#include "level.h"
#include "output.h"
#include "spicy_lyrics.h"
#include "sys.h"
#include <fcntl.h>
#include <jansson.h>
#include <linux/sched.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/wait.h>

// Perceived loudness follows roughly the square of the amplitude, so the
// natural curve gives the slider even steps of loudness.
double player_gain(const struct app *a, double v) {
    v = isfinite(v) ? fmax(0, fmin(v, 1)) : 0;
    if (a->controls && a->controls->view.natural_volume) v *= v;
    // Sound Check: the loudness Apple states, for Apple playback only.
    const struct preferences *p = a->controls ? &a->controls->view : NULL;
    if (!a->remote || !p || !p->cider_normalization) return v;
    return level_volume(v, level_gain_db(a->loudness, level_target(p->cider_norm_lufs)));
}

void local_init(struct app *a) {
    a->local = (struct local){.fd = -1,
                              .pidfd = -1,
                              .mix_input = -1,
                              .control = -1,
                              .skip_index = -1,
                              .next_index = -1,
                              .automix = MIX_DEFAULTS};
}
static void reset_session(struct app *a) {
    bool mute = a->local.muted_test, playlist = a->local.mix_playlist;
    struct mix_options options = a->local.automix;
    local_init(a);
    a->local.muted_test = mute;
    a->local.mix_playlist = playlist;
    a->local.automix = options;
}

static void drop(struct ring *r, int fd) {
    if (fd >= 0 && !ring_close_fd(r, fd)) close(fd);
}

void local_stop(struct app *a) {
    struct local *p = &a->local;
    if (p->control >= 0) {
        ring_unwatch(a->ring, MIX_CONTROL);
        drop(a->ring, p->control);
        p->control = -1;
    }
    if (p->mix_input >= 0) {
        drop(a->ring, p->mix_input);
        p->mix_input = -1;
    }
    if (p->mix_worker > 0) {
        // We own the child and only reap it here. Its PID cannot be reused.
        kill(p->mix_worker, SIGKILL);
        if (!ring_reap(a->ring, p->mix_worker))
            while (waitpid(p->mix_worker, NULL, 0) < 0 && errno == EINTR) {
            }
        p->mix_worker = 0;
    }
    p->second[0] = 0;
    if (p->opening) {
        ring_unwatch(a->ring, MPV_EXIT);
        p->opening = NULL;
        a->playing = a->pending = a->auto_advance = false;
        a->dirty = true;
    }
    if (p->pid <= 0) {
        reset_session(a);
        return;
    }
    ring_unwatch(a->ring, MPV_READ);
    ring_unwatch(a->ring, MPV_PID);
    if (p->waiting) ring_unwatch(a->ring, MPV_WRITE);
    // The pidfd uniquely identifies this particular player even under rapid
    // track changes. No global mpv instance, filesystem socket, or PID lookup.
    long rc = pear_syscall6(SYS_pidfd_send_signal, p->pidfd, SIGKILL, 0, 0, 0, 0);
    if (rc < 0 && rc != -ESRCH) kill(p->pid, SIGKILL);
    if (!ring_reap(a->ring, p->pid))
        while (waitpid(p->pid, NULL, 0) < 0 && errno == EINTR) {
        }
    drop(a->ring, p->pidfd);
    drop(a->ring, p->fd);
    reset_session(a);
    a->playing = a->pending = a->auto_advance = false;
    a->dirty = true;
}

void local_free(struct app *a) { local_stop(a); }

static bool fail(struct app *a, const char *text) {
    local_stop(a);
    a->dirty = true;
    a->playing = a->pending = false;
    COPY(a->status, text);
    return false;
}

// Passing an explicit libavformat demuxer keeps playlist sniffing disabled,
// even for an M3U or an EDL disguised with a supported audio extension.
const char *local_demuxer(const char *path) {
    if (!path || strnlen(path, PATH_MAX) == PATH_MAX) return NULL;
    const char *ext = strrchr(path, '.');
    if (!ext) return NULL;
    ++ext;
    static const struct {
        const char *ext, *format;
    } types[] = {{"wav", "wav"},      {"wave", "wav"},      {"flac", "flac"},     {"mp3", "mp3"},
                 {"m4a", "mov"},      {"alac", "mov"},      {"mp4", "mov"},       {"aac", "aac"},
                 {"ogg", "ogg"},      {"opus", "ogg"},      {"oga", "ogg"},       {"aif", "aiff"},
                 {"aiff", "aiff"},    {"mka", "matroska"},  {"webm", "matroska"}, {"wv", "wv"},
                 {"ape", "ape"},      {"ac3", "ac3"},       {"eac3", "eac3"},     {"wma", "asf"},
                 {"thd", "truehd"},   {"truehd", "truehd"}, {"ec3", "eac3"},      {"mlp", "mlp"},
                 {"mkv", "matroska"}, {"mov", "mov"},       {"m4v", "mov"}};
    for (size_t i = 0; i < LEN(types); ++i)
        if (!strcasecmp(ext, types[i].ext)) return types[i].format;
    return NULL;
}

bool local_supported(const char *path) { return local_demuxer(path) != NULL; }

static bool spawn(struct app *a, const char *format, int audio) {
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair)) return false;
    struct local *p = &a->local;
    char input[80];
    snprintf(input, sizeof input, "--demuxer-lavf-format=%s", format);
    char *const args[] = {"mpv",
                          "--idle=yes",
                          "--no-config",
                          "--no-video",
                          "--no-terminal",
                          "--no-audio-display",
                          "--load-scripts=no",
                          "--no-ytdl",
                          "--autoload-files=no",
                          "--demuxer=lavf",
                          input,
                          "--demuxer-lavf-o=protocol_whitelist=file",
                          "--audio-file-auto=no",
                          "--sub-auto=no",
                          p->lossless_pipe ? "--cache=yes" : "--no-cache",
                          "--no-resume-playback",
                          "--no-save-position-on-quit",
                          "--input-terminal=no",
                          "--input-ipc-client=fd://3",
                          "--audio-client-name=Pear Music",
                          p->muted_test ? "--ao=null" : "--ao=pipewire",
                          p->lossless_pipe ? "--cache-on-disk=no"
                            : p->continuous ? "--demuxer-readahead-secs=0" : NULL,
                          p->lossless_pipe ? "--demuxer-max-bytes=4MiB" : "--demuxer-max-bytes=128KiB",
                          "--demuxer-lavf-analyzeduration=0.1",
                          "--audio-buffer=0.08",
                          p->resume_paused ? "--pause=yes" : "--pause=no",
                          NULL};
    struct clone_args options = {
        .flags = CLONE_PIDFD, .pidfd = (uintptr_t)&p->pidfd, .exit_signal = SIGCHLD};
    struct ring *ring = a->ring;
    pid_t parent = getpid();
    long pid = pear_syscall6(SYS_clone3, (long)&options, sizeof options, 0, 0, 0, 0);
    if (pid == 0) {
        // Only inherit stdio, the private socket and the already-checked
        // regular file. Pin the file description so a path replacement
        // between scanning and playback cannot redirect the player.
        int saved_audio = fcntl(audio, F_DUPFD_CLOEXEC, 5);
        if (saved_audio < 0 || prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != parent ||
            prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
            (pair[1] != 3 && pear_syscall6(SYS_dup3, pair[1], 3, 0, 0, 0, 0) < 0) ||
            fcntl(3, F_SETFD, 0) < 0 || pear_syscall6(SYS_dup3, saved_audio, 4, 0, 0, 0, 0) < 0 ||
            pear_syscall6(SYS_close_range, 5, UINT_MAX, 0, 0, 0, 0) < 0 || !child_allow_only_music())
            _exit(126);
        sigset_t mask;
        sigemptyset(&mask);
        sigprocmask(SIG_SETMASK, &mask, NULL);
        ring_pin_worker(ring);
        pear_syscall6(SYS_setpriority, 0, 0, 2, 0, 0, 0);
        if (!output_child()) _exit(125);
        execv("/usr/bin/mpv", args);
        _exit(127);
    }
    drop(a->ring, pair[1]);
    if (pid < 0) {
        drop(a->ring, pair[0]);
        return false;
    }
    p->pid = (pid_t)pid;
    p->fd = pair[0];
    return ring_recv(a->ring, p->fd, MPV_READ) && ring_watch(a->ring, p->pidfd, POLLIN, MPV_PID, false);
}

static bool flush(struct app *a) {
    struct local *p = &a->local;
    if (!p->waiting && p->unsent) {
        unsigned n = p->unsent > 4096 ? 4096 : (unsigned)p->unsent;
        if (!ring_send(a->ring, p->fd, p->out, n, MPV_WRITE, false))
            return fail(a, "Could not send a playback command.");
        p->waiting = true;
    }
    return true;
}

static double volume(double value) { return !isfinite(value) || value < 0 ? 0 : value > 1 ? 1 : value; }

static const char *const filters[] = {"", "lavfi=[volume=-2dB,equalizer=f=160:t=q:w=0.8:g=2]",
                                      "lavfi=[volume=-2.5dB,equalizer=f=2300:t=q:w=0.9:g=2.5]",
                                      "lavfi=[volume=-4dB,bass=f=95:t=q:w=0.7:g=4]"};

static bool prepare(struct app *a) {
    struct local *p = &a->local;
    p->codec[0] = 0;
    p->rate = p->kbps = p->readings = 0;
    p->bitrate_sum = 0;
    int speed = a->speed >= .5 && a->speed <= 2 ? (int)(a->speed * 1000 + .5) : 1000;
    int eq = (unsigned)a->equalizer < LEN(filters) ? a->equalizer : 0;
    int n = snprintf(p->out, sizeof p->out,
                     "{\"command\":[\"observe_property\",1,\"pause\"]}\n"
                     "{\"command\":[\"observe_property\",2,\"time-pos\"]}\n"
                     "{\"command\":[\"observe_property\",3,\"duration\"]}\n"
                     "{\"command\":[\"observe_property\",4,\"audio-codec-name\"]}\n"
                     "{\"command\":[\"observe_property\",5,\"audio-params/samplerate\"]}\n"
                     "{\"command\":[\"observe_property\",6,\"audio-bitrate\"]}\n"
                     "{\"command\":[\"set_property\",\"volume\",%d]}\n"
                     "{\"command\":[\"set_property\",\"speed\",%d.%03d],\"request_id\":2}\n"
                     "{\"command\":[\"af\",\"set\",\"%s\"],\"request_id\":3}\n"
                     "{\"command\":[\"loadfile\",\"fd://4\",\"replace\"],\"request_id\":1}\n",
                     (int)(volume(player_gain(a, a->volume)) * 100 + .5), speed / 1000, speed % 1000, filters[eq]);
    if (n < 0 || (size_t)n >= sizeof p->out) return fail(a, "Could not prepare playback.");
    p->unsent = (size_t)n;
    return true;
}

bool local_play_flac(struct app *a, int fd) {
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || (!S_ISREG(st.st_mode) && !S_ISFIFO(st.st_mode))) return false;
    local_stop(a);
    a->local.lossless = true;
    a->local.lossless_pipe = S_ISFIFO(st.st_mode);
    if (!prepare(a)) return false;
    if (!spawn(a, "flac", fd)) return fail(a, "Could not open the FLAC player.");
    a->position = a->duration = 0;
    a->playing = a->auto_advance = false;
    a->dirty = a->pending = true;
    return flush(a);
}

static bool start(struct app *a, const char *path, const char *second, struct mix_options o) {
    local_stop(a);
    const char *format = local_demuxer(path);
    if (!format || *path != '/') return fail(a, "Choose a local audio file.");
    struct local *p = &a->local;
    p->continuous = !second && p->automix.enabled && !access("/usr/bin/ffmpeg", X_OK);
    if (second) {
        if (!local_demuxer(second) || *second != '/' || !strcmp(path, second))
            return fail(a, "Choose two different local audio files.");
        if (access("/usr/bin/ffmpeg", X_OK)) return fail(a, "Install FFmpeg to use Auto Mix.");
        COPY(p->second, second);
        p->mix = o;
    }
    if (!prepare(a)) return false;
    if (!ring_open_local(a->ring, path, false, MPV_EXIT))
        return fail(a, "Could not queue the audio file.");
    p->opening = format;
    a->position = a->duration = 0;
    a->playing = a->auto_advance = false;
    a->dirty = a->pending = true;
    return true;
}

bool local_play(struct app *a, const char *path) {
    bool direct = a->local.retry_direct;
    bool ok = start(a, path, NULL, MIX_DEFAULTS);
    if (direct) a->local.continuous = false;
    return ok;
}
void local_apply_mix(struct app *a, struct mix_options options) {
    struct local *p = &a->local;
    bool enable = options.enabled && !p->automix.enabled;
    p->automix = options;
    if (!enable || p->continuous || p->second[0] || a->remote || !a->have_song || !a->current.path ||
        !p->loaded || p->pid <= 0 || access("/usr/bin/ffmpeg", X_OK))
        return;
    double seek = a->position, duration = a->duration;
    bool paused = p->paused;
    if (local_play(a, a->current.path)) {
        p->resume_paused = paused;
        p->seek = a->position = seek;
        a->duration = duration;
    }
}
bool local_mix(struct app *a, const char *first, const char *second, struct mix_options o) {
    if (!second) return false;
    return start(a, first, second, o);
}

void local_control(struct app *a, const char *command, double value) {
    struct local *p = &a->local;
    if ((p->pid <= 0 && !p->opening) || !command) return;
    char *out = p->out + p->unsent;
    size_t free = sizeof p->out - p->unsent;
    int n;
    if (!strcmp(command, "toggle"))
        n = snprintf(out, free, "{\"command\":[\"cycle\",\"pause\"]}\n");
    else if (!strcmp(command, "pause"))
        n = snprintf(out, free, "{\"command\":[\"set_property\",\"pause\",true]}\n");
    else if (!strcmp(command, "volume"))
        n = snprintf(out, free, "{\"command\":[\"set_property\",\"volume\",%d]}\n",
                     (int)(volume(value) * 100 + .5));
    else if (!strcmp(command, "speed") && value >= .5 && value <= 2) {
        int milli = (int)(value * 1000 + .5);
        n = snprintf(out, free, "{\"command\":[\"set_property\",\"speed\",%d.%03d],\"request_id\":2}\n",
                     milli / 1000, milli % 1000);
    } else if (!strcmp(command, "eq") && value >= 0 && value < LEN(filters) && value == (int)value) {
        n = snprintf(out, free, "{\"command\":[\"af\",\"set\",\"%s\"],\"request_id\":3}\n",
                     filters[(int)value]);
    } else if (!strcmp(command, "seek") && !*p->second && isfinite(value) && value >= 0 &&
               value < 1e9) {
        if (p->lossless_pipe) {
            COPY(a->status, "HTTPS FLAC is forward-only. Save a copy to seek.");
            a->dirty = true;
            return;
        }
        if (p->continuous && a->current.path) {
            // A streaming WAV pipe cannot seek. Re-pin only the selected file
            // and seek its decoder, retaining transport state and the queue.
            bool paused = p->paused || p->resume_paused;
            double duration = a->duration;
            if (local_play(a, a->current.path)) {
                a->duration = duration;
                if (p->continuous) {
                    p->resume_paused = paused;
                    p->seek = a->position = value;
                } else {
                    local_control(a, "seek", value);
                    if (paused) local_control(a, "pause", 0);
                }
            }
            return;
        }
        uint64_t ms = (uint64_t)(value * 1000 + .5);
        n = snprintf(out, free, "{\"command\":[\"seek\",%u.%03u,\"absolute+exact\"]}\n",
                     (unsigned)(ms / 1000), (unsigned)(ms % 1000));
    } else
        return;
    if (n <= 0 || (size_t)n >= free) return;
    p->unsent += (size_t)n;
    if (p->pid > 0) flush(a);
}

static bool equals(json_t *v, const char *text) {
    return json_is_string(v) && !strcmp(json_string_value(v), text);
}

static void message(struct app *a, json_t *msg) {
    struct local *p = &a->local;
    json_t *event = json_object_get(msg, "event");
    if (equals(event, "file-loaded")) {
        p->loaded = true;
        a->pending = false;
        a->playing = !p->paused;
        a->dirty = true;
        a->status[0] = 0;
    } else if (equals(event, "property-change")) {
        json_t *data = json_object_get(msg, "data");
        int property = (int)json_integer_value(json_object_get(msg, "id"));
        if (property == 4 && json_is_string(data) && strcmp(p->codec, json_string_value(data))) {
            COPY(p->codec, json_string_value(data));
            a->dirty = true;
        }
        if (property == 5 && json_is_integer(data)) {
            json_int_t rate = json_integer_value(data);
            unsigned value = rate > 0 && rate <= 768000 ? (unsigned)rate : 0;
            a->dirty |= value != p->rate;
            p->rate = value;
        }
        if (property == 6 && json_is_number(data)) {
            double bits = json_number_value(data);
            if (bits > 0 && bits < 1e8) {
                p->bitrate_sum += bits;
                p->readings++;
                unsigned kbps = (unsigned)(p->bitrate_sum / p->readings / 1000 + .5);
                // Redraw only when the shown figure moves visibly.
                if (kbps + 3 < p->kbps || kbps > p->kbps + 3 || !p->kbps) {
                    p->kbps = kbps;
                    a->dirty = true;
                }
            }
        }
        if (property == 1 && json_is_boolean(data)) {
            p->paused = json_is_true(data);
            p->resume_paused = false;
            a->playing = p->loaded && !p->paused;
            a->dirty = true;
        }
        if ((property == 2 || (property == 3 && !*p->second && !p->continuous)) &&
            json_is_number(data)) {
            double value = json_number_value(data);
            if (value < 0 || value > 1e9) return;
            if (property == 2 && p->continuous) {
                p->stream_time = value;
                value = fmax(0, value - p->base + p->seek);
            }
            double *field = property == 2 ? &a->position : &a->duration;
            if (property == 2) {
                a->progress_dirty |= (int)*field != (int)value;
                a->position_wall_ms = sl_now_ms();
                a->position_ns = monotonic_now_ns();
            }
            else
                a->dirty |= *field != value;
            *field = value;
        }
    } else if (equals(event, "end-file")) {
        if (p->loaded && equals(json_object_get(msg, "reason"), "eof")) {
            bool pair = *p->second != 0, retry = p->retry_direct, one_off = p->lossless;
            local_stop(a);
            p->retry_direct = retry;
            a->auto_advance = !pair && !one_off;
            if (pair || one_off) {
                a->have_song = false;
                a->current = (struct song){0};
                a->position = a->duration = 0;
                COPY(a->status, one_off ? "FLAC playback ended" : "Auto Mix finished");
            }
        } else {
            fail(a, "Could not decode this audio file.");
        }
    } else if (json_integer_value(json_object_get(msg, "request_id")) == 1 &&
               !equals(json_object_get(msg, "error"), "success")) {
        fail(a, "The audio file could not be opened.");
    } else if (!equals(json_object_get(msg, "error"), "success")) {
        json_int_t id = json_integer_value(json_object_get(msg, "request_id"));
        if (id == 2 || id == 3) {
            COPY(a->status, id == 2 ? "Playback speed unavailable" : "Equalizer unavailable");
            a->dirty = true;
        }
    }
}

bool local_skip(struct app *a, int index) {
    struct local *p = &a->local;
    if (!p->continuous || p->control < 0 || p->draining || p->next_path || p->skip_index >= 0 ||
        !a->playing || a->pending || p->paused)
        return false;
    struct mix_target skip = {.serial = p->serial, .skip = true};
    if (send(p->control, &skip, sizeof skip, MSG_NOSIGNAL | MSG_DONTWAIT) != sizeof skip) return false;
    p->skip_index = index;
    return true;
}

void local_target(struct app *a, int index, bool overlap) {
    struct local *p = &a->local;
    struct mix_target target = {.serial = p->serial, .speed = a->speed, .options = p->automix};
    target.options.enabled = overlap;
    if (index >= 0 && index < a->tabs[QUEUE].n) {
        const char *path = a->tabs[QUEUE].songs[index].path;
        if (path && *path == '/' && local_demuxer(path)) {
            COPY(target.path, path);
            p->next_path = path;
            p->next_index = index;
        }
    }
    p->draining = !*target.path;
    p->skip_index = -1;
    p->want = false;
    if (send(p->control, &target, sizeof target, MSG_NOSIGNAL | MSG_DONTWAIT) != sizeof target)
        fail(a, "Lost the Auto Mix connection.");
}

static void transition_event(struct app *a) {
    struct local *p = &a->local;
    struct mix_signal state;
    if (p->control < 0) return;
    ssize_t n = recv(p->control, &state, sizeof state, MSG_DONTWAIT);
    if (!n) {
        drop(a->ring, p->control);
        p->control = -1;
        return;
    }
    if ((n != sizeof state && !(n < 0 && (errno == EAGAIN || errno == EINTR))) ||
        !ring_watch(a->ring, p->control, POLLIN, MIX_CONTROL, false)) {
        fail(a, "Lost the Auto Mix connection.");
        return;
    }
    if (n < 0) return;
    switch (state.kind) {
    case MIX_LENGTH:
        if (state.duration > 0) a->duration = state.duration;
        a->dirty = true;
        break;
    case MIX_WANT:
        p->serial = state.serial;
        p->want = true;
        break;
    case MIX_CUE:
        p->serial = state.serial;
        p->next = state;
        p->cue = true;
        break;
    case MIX_FAILED:
        p->retry_direct = true;
        p->draining = true;
        p->next_path = NULL;
        COPY(a->status, "Could not mix the next file. Retrying with direct playback.");
        a->dirty = true;
        break;
    }
}

void local_event(struct app *a, uint64_t tag, int res, bool more) {
    struct local *p = &a->local;
    if (tag == MIX_CONTROL) {
        transition_event(a);
        return;
    }
    if (tag == MPV_EXIT) {
        const char *format = p->opening;
        if (res < 0) {
            fail(a, "Choose a regular local audio file without symlinks.");
            return;
        }
        if (*p->second && p->mix_input < 0) {
            p->mix_input = res;
            if (!ring_open_local(a->ring, p->second, false, MPV_EXIT))
                fail(a, "Could not open the next track.");
            return;
        }
        if (*p->second) {
            int fd = mix_stream(a->ring, p->mix_input, format, res, local_demuxer(p->second), p->mix,
                                &p->mix_worker);
            drop(a->ring, p->mix_input);
            p->mix_input = -1;
            drop(a->ring, res);
            if (fd < 0) {
                fail(a, "Could not start Auto Mix.");
                return;
            }
            res = fd;
            format = "wav";
        }
        if (p->continuous) {
            int fd = mix_continuous(a->ring, res, format, p->automix, a->speed, p->seek, &p->mix_worker,
                                    &p->control);
            if (fd >= 0) {
                drop(a->ring, res);
                if (!ring_watch(a->ring, p->control, POLLIN, MIX_CONTROL, false)) {
                    drop(a->ring, fd);
                    fail(a, "Could not watch Auto Mix.");
                    return;
                }
                res = fd;
                format = "wav";
            } else
                p->continuous = false;
        }
        p->opening = NULL;
        bool started = format && spawn(a, format, res);
        drop(a->ring, res);
        if (!started)
            fail(a, "Unable to start local playback.");
        else
            flush(a);
        return;
    }
    if (p->pid <= 0 || tag < MPV_READ || tag > MPV_WRITE) return;
    // A long compositor stall can consume every provided buffer. The socket
    // is still healthy, and consuming earlier CQEs has replenished the pool.
    if (tag == MPV_READ && res == -ENOBUFS && !more && ring_recv(a->ring, p->fd, MPV_READ)) return;
    if (tag == MPV_PID || res <= 0) {
        fail(a, "Local player stopped. Check mpv and your audio output.");
    } else if (tag == MPV_WRITE) {
        p->waiting = false;
        if ((size_t)res > p->unsent) {
            fail(a, "Local player sent an invalid response.");
            return;
        }
        p->unsent -= (size_t)res;
        memmove(p->out, p->out + res, p->unsent);
        flush(a);
    } else if (tag == MPV_READ) {
        const char *data = ring_data(a->ring);
        if (!data) {
            fail(a, "No playback data received.");
            return;
        }
        for (int i = 0; i < res && p->pid > 0; ++i) {
            if (data[i] == '\n') {
                if (!p->skipping) {
                    json_t *msg = json_loadb(p->line, p->len, 0, NULL);
                    if (msg) {
                        message(a, msg);
                        json_decref(msg);
                    }
                }
                p->skipping = false;
                p->len = 0;
            } else if (p->len < sizeof p->line) {
                p->line[p->len++] = data[i];
            } else
                p->skipping = true;
        }
        if (!more && p->pid > 0 && !ring_recv(a->ring, p->fd, MPV_READ))
            fail(a, "Lost the local audio connection.");
    }
}
