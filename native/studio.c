// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "controls.h"
#include "studio.h"
#include "queue.h"
#include "stream_plan.h"
#include "studio_dsp.h"
#include "cast.h"
#include "cider.h"
#include "firefox.h"
#include "output.h"
#include "sys.h"
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>

struct studio {
    struct area memory;
    int fd;
    pid_t pid;
    char sink[48];
    bool routed, active, track, monitor, waiting, save;
    unsigned retries;
    uint64_t selection, ready_ns;
    int armed;
    float gain;
    uint32_t generation;
    int sing; // the vocal reduction level the worker has
    struct studio_command candidate;
};
// Sing is the vocal reduction switch and level from Preferences.
static int sing_level(const struct controls *c) {
    int level = c->view.cider_vocal_level;
    return !c->view.cider_vocal_cancel ? 0 : level < 0 ? 0 : level > 100 ? 100 : level;
}
const char *studio_status(const struct app *a) {
    if (!a->studio) return "Choose an effect, then apply to listen.";
    if (!a->studio->routed)
        return a->studio->retries ? "Reconnecting Audio Studio…" : "Preparing the private audio route…";
    return *a->controls->impulse ? "Stereo impulse · 48 kHz" : "Pear playback · 48 kHz stereo";
}
static void stop_worker(struct app *a) {
    struct studio *s = a->studio;
    a->studio_delay_ms = 0;
    cider_feed(a, NULL);
    memset(a->controls->spectrum, 0, sizeof a->controls->spectrum);
    ring_unwatch(a->ring, STUDIO_NOTICE);
    ring_unwatch(a->ring, STUDIO_WATCHDOG);
    ring_unwatch(a->ring, STUDIO_RETRY);
    if (s->pid <= 0) return;
    close(s->fd);
    kill(s->pid, SIGKILL);
    if (!ring_reap(a->ring, s->pid))
        while (waitpid(s->pid, NULL, 0) < 0 && errno == EINTR) {
        }
    s->pid = 0;
    s->fd = -1;
}
void studio_close(struct app *a) {
    struct studio *s = a->studio;
    if (!s) return;
    if (s->routed && !strcmp(output_selected(), s->sink))
        output_override(a, NULL, a->ff ? firefox_pid(a->ff) : 0);
    stop_worker(a);
    a->studio = NULL;
    struct area memory = s->memory;
    area_free(&memory);
}
static bool fail(struct app *a, const char *message) {
    studio_close(a);
    COPY(a->status, message);
    a->dirty = true;
    return false;
}
// A worker owns both the private node and its pinned playback connection.
// Losing either one invalidates the route, including any buffered track tail.
static bool disconnected(struct app *a) {
    struct studio *s = a->studio;
    static const unsigned delay[] = {500, 1000, 2000, 4000, 8000};
    if (s->routed) {
        if (!output_lost(a, s->sink)) return fail(a, "Audio output changed. Studio stopped.");
        s->selection = output_revision(a);
        // A flapping server can accept a connection and drop it immediately.
        if (monotonic_now_ns() - s->ready_ns >= 30000000000ULL) s->retries = 0;
    } else if (s->save || s->selection != output_revision(a)) {
        return fail(a, "Audio Studio disconnected. Check the audio output.");
    }
    stop_worker(a);
    s->routed = s->waiting = s->monitor = s->active = s->track = false;
    s->generation = 0;
    if (s->retries >= LEN(delay) || !ring_timeout(a->ring, delay[s->retries], STUDIO_RETRY, false))
        return fail(a, "Audio Studio disconnected. Check PipeWire and reapply effects.");
    ++s->retries;
    COPY(a->status, "Reconnecting Audio Studio…");
    a->dirty = true;
    return false;
}
static bool executable(char path[PATH_MAX]) {
    const char *explicit = getenv("PEAR_STUDIO_WORKER");
    if (explicit) {
        if (*explicit != '/' || strlen(explicit) >= PATH_MAX) return false;
        strcpy(path, explicit);
    } else {
        ssize_t n = readlink("/proc/self/exe", path, PATH_MAX - 1);
        if (n < 1 || n >= PATH_MAX - 1) return false;
        path[n] = 0;
        char *slash = strrchr(path, '/');
        if (!slash || slash - path + sizeof "/pear-studio-worker" > PATH_MAX) return false;
        strcpy(slash, "/pear-studio-worker");
    }
    struct stat st;
    return !lstat(path, &st) && S_ISREG(st.st_mode) && !(st.st_mode & 0022) &&
           (!st.st_uid || st.st_uid == geteuid()) && !access(path, X_OK);
}
static bool launch(struct app *a) {
    struct studio *s = a->studio;
    char binary[PATH_MAX];
    if (!executable(binary)) return fail(a, "Install the Pear Audio Studio worker to enable effects.");
    if (!s) {
        uint64_t token;
        if (getrandom(&token, sizeof token, GRND_NONBLOCK) != sizeof token) return false;
        struct area mem = area_new(sizeof(struct studio), true);
        s = a->studio = mem.base;
        if (!s) return false;
        s->memory = mem;
        // Keep the name across reconnects. Players already running may have
        // inherited it via PULSE_SINK or target.object at exec time.
        snprintf(s->sink, sizeof s->sink, "pear-studio-%016llx", (unsigned long long)token);
    }
    ring_unwatch(a->ring, STUDIO_RETRY);
    s->selection = output_revision(a);
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair))
        return fail(a, "Could not connect to Audio Studio.");
    // The private arena is wiped in children. Only the two public node names cross fork.
    char sink[48], target[512];
    COPY(sink, s->sink);
    COPY(target, output_selected());
    pid_t owner = getpid(), pid = fork();
    if (!pid) {
        sigset_t mask;
        sigemptyset(&mask);
        if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != owner ||
            sigprocmask(SIG_SETMASK, &mask, NULL) || dup2(pair[1], 3) < 0 ||
            pear_syscall6(SYS_close_range, 4, UINT_MAX, 0, 0, 0, 0) < 0 || !child_allow_only_music())
            _exit(125);
        ring_pin_worker(a->ring);
        char *const args[] = {binary, sink, target, NULL};
        execv(binary, args);
        _exit(126);
    }
    close(pair[1]);
    if (pid < 0) {
        close(pair[0]);
        return fail(a, "Could not start Audio Studio.");
    }
    s->pid = pid;
    s->fd = pair[0];
    if (!ring_recv(a->ring, s->fd, STUDIO_NOTICE) || !ring_timeout(a->ring, 8000, STUDIO_WATCHDOG, false))
        return fail(a, "Could not monitor Audio Studio");
    return true;
}
static bool send_command(struct app *a, const struct studio_command *cmd) {
    ssize_t sent;
    do
        sent = send(a->studio->fd, cmd, sizeof *cmd, MSG_DONTWAIT | MSG_NOSIGNAL);
    while (sent < 0 && errno == EINTR);
    if (sent == sizeof *cmd) return true;
    if (sent < 0 && (errno == EPIPE || errno == ECONNRESET)) return disconnected(a);
    return fail(a, "Audio Studio disconnected. Check PipeWire.");
}
static void commit(struct controls *c, const struct studio_command *cmd) {
    memcpy(c->bands, cmd->bands, sizeof c->bands);
    COPY(c->impulse, cmd->path);
    c->scene = cmd->scene;
    c->changed = true;
}
static struct studio_command request(const struct app *a, bool save) {
    const struct controls *c = a->controls;
    struct mix_options m = a->local.automix;
    struct studio_command cmd = {.op = CONFIGURE,
                                 .apple = m.enabled && m.apple,
                                 .scene = save ? c->scene_draft : c->scene,
                                 .sing = sing_level(c)};
    memcpy(cmd.bands, save ? c->draft_bands : c->bands, sizeof cmd.bands);
    COPY(cmd.path, save ? c->draft_impulse : c->impulse);
    return cmd;
}
// Whether anything besides Sing needs Studio.
static bool effects(const struct studio_command *cmd) {
    bool any = cmd->apple || cmd->scene || *cmd->path;
    for (size_t i = 0; i < LEN(cmd->bands); i++)
        any |= cmd->bands[i] != 0;
    return any;
}
static bool configure(struct app *a, bool save) {
    if (a->guest) return false;
    struct controls *c = a->controls;
    if (a->studio && a->studio->waiting) {
        COPY(a->status, "Wait for the effect to finish loading.");
        return false;
    }
    struct studio_command cmd = request(a, save);
    // Apple's headphone mix of a Dolby Atmos song is already rendered for
    // headphones: the scene sits out that song and comes back after it. The
    // saved setting keeps the user's choice. Sing keeps working there: a
    // front-centre voice still reaches both ears alike.
    struct studio_command sent = cmd;
    c->scene_paused = studio_binaural(a);
    if (c->scene_paused) sent.scene = 0;
    bool any = effects(&sent) || c->view.cider_vocal_cancel;
    if (!any) {
        if (save) commit(c, &cmd);
        if (a->studio) {
            studio_close(a);
            COPY(a->status, cmd.scene ? "Headphone scene paused for Apple's Dolby Atmos headphone mix"
                                      : "Audio Studio bypassed");
        }
        return true;
    }
    if (!a->studio || !a->studio->pid) {
        if (output_overridden(a) || cast_busy(a))
            return fail(a, "Stop casting, then apply Audio Studio again.");
        if (!launch(a)) return false;
        a->studio->sing = sent.sing;
    }
    a->studio->waiting = true;
    a->studio->save = save;
    a->studio->candidate = cmd;
    return send_command(a, &sent);
}
bool studio_binaural(const struct app *a) {
    const struct ff_state *f = a->remote && a->have_song ? firefox_state(a->ff) : NULL;
    return f && f->spatial;
}
bool studio_sync(struct app *a) { return configure(a, false); }
// The level reaches a running worker live from studio_update, so the
// effects are not prepared again. The switch starts Studio when nothing else
// has, and stops what only it kept.
bool studio_sing(struct app *a) {
    if (!a->studio) return studio_sync(a);
    struct studio_command rest = request(a, false);
    if (studio_binaural(a)) rest.scene = 0;
    return a->controls->view.cider_vocal_cancel || effects(&rest) || studio_sync(a);
}
bool studio_apply(struct app *a) { return configure(a, true); }
void pear_transition(struct app *a, int milliseconds) {
    struct studio *s = a->studio;
    if (!s || !s->pid) return;
    a->studio_delay_ms = 0;
    s->armed = -1;
    struct studio_command cmd = {.op = milliseconds > 0 ? TRANSITION : RESET_TRACK,
                                 .ms = milliseconds, .mix = a->local.automix,
                                 .generation = ++s->generation};
    send_command(a, &cmd);
}

void studio_update(struct app *a) {
    struct controls *c = a->controls;
    if (a->studio && !a->studio->routed) {
        if (a->studio->selection != output_revision(a))
            fail(a, "Audio output changed. Studio stopped.");
        return;
    }
    // A song change can start or end the headphone mix: pause or resume the scene.
    if (c->scene && c->scene_paused != studio_binaural(a) && !(a->studio && a->studio->waiting)) {
        studio_sync(a);
        c->scene_paused = studio_binaural(a);
    }
    struct studio *s = a->studio;
    if (!s || !s->routed) return;
    // One message per pass at most, however fast a slider moves.
    if (s->sing != sing_level(c)) {
        if (!send_command(a, &(struct studio_command){.op = SING, .sing = sing_level(c)})) return;
        s->sing = sing_level(c);
    }
    if (output_override_state(a) < 0) {
        fail(a, "Could not route Pear audio. Studio stopped.");
        return;
    }
    bool active = a->have_song && (a->playing || a->pending);
    bool song = a->remote && a->have_song && !a->current.video && a->current.id[0] >= '0' &&
                a->current.id[0] <= '9' && a->ff && firefox_state(a->ff)->authorized;
    if (s->track != song) {
        s->track = song;
        s->gain = -1;
        s->armed = -1;
        a->studio_delay_ms = 0;
        if (!send_command(a, &(struct studio_command){.op = APPLE_TRACK, .apple = song})) return;
    }
    if (song) {
        float gain = a->volume;
        if (c->view.natural_volume) gain *= gain;
        if (gain != s->gain) {
            if (!send_command(a, &(struct studio_command){.op = STREAM_GAIN, .gain = gain})) return;
            s->gain = gain;
        }
    }
    if (active != s->active) {
        s->active = active;
        if (!send_command(a, &(struct studio_command){.op = ACTIVE, .apple = active})) return;
        // Only a real pause may retain the unread tail. A cancelled or
        // failed load never started, and an ended song cannot be resumed.
        bool paused = song && a->started && !firefox_state(a->ff)->ended &&
                      a->local.automix.enabled && a->local.automix.apple;
        if (!active && !paused) {
            s->armed = -1;
            a->studio_delay_ms = 0;
            if (!send_command(a, &(struct studio_command){
                    .op = RESET_TRACK, .generation = ++s->generation})) return;
        }
    }
    if (song && a->playing && !a->pending && a->started) {
        int ms = a->duration > 0 ? planned_fade(a) : 0;
        if (ms != s->armed) {
            double at = a->seekbar.until ? a->seekbar.target : firefox_state(a->ff)->position;
            double remaining = fmax(0, (a->duration - at) * 1000);
            struct studio_command cmd = {.op = ARM_FADE,
                                         .ms = ms,
                                         .generation = s->generation,
                                         .remaining_ms = (int)fmin(86400000, remaining)};
            if (!send_command(a, &cmd)) return;
            s->armed = ms;
        }
    }
    bool visualize = c->sheet == STUDIO_SPECTRUM || c->view.cider_bar_vis ||
                     (c->sheet == IMMERSIVE && c->view.cider_imm_bg == 3);
    bool meter = (visualize || cider_meter(a)) && active;
    if (!meter && s->monitor) cider_feed(a, NULL);
    if (s->monitor != meter) {
        s->monitor = meter;
        if (!meter) memset(a->controls->spectrum, 0, sizeof a->controls->spectrum);
        send_command(a, &(struct studio_command){.op = MONITOR, .meter = meter});
    }
}
bool studio_event(struct app *a, uint64_t tag, int result, bool more) {
    struct studio *s = a->studio;
    if (!s) return false;
    if (!s->routed && s->selection != output_revision(a)) {
        fail(a, "Audio output changed. Studio stopped.");
        return true;
    }
    if (tag == STUDIO_RETRY) {
        if (!s->pid) studio_sync(a);
        return true;
    }
    if (!s->pid) return false;
    if (tag == STUDIO_WATCHDOG || result == 0 || result == -ECONNRESET || result == -EPIPE) {
        disconnected(a);
        return true;
    }
    if (result != sizeof(struct studio_report) || !ring_data(a->ring)) {
        fail(a, "Studio unavailable. Check PipeWire Pulse and pw-cli.");
        return true;
    }
    struct studio_report report;
    memcpy(&report, ring_data(a->ring), sizeof report);
    if (!more && !ring_recv(a->ring, s->fd, STUDIO_NOTICE)) {
        fail(a, "Studio disconnected");
        return true;
    }
    if (report.kind == LATENCY) {
        if (s->track && s->generation == report.generation) a->studio_delay_ms = report.delay_ms;
        return false;
    }
    if (report.kind == LEVELS) {
        if (s->monitor) {
            cider_feed(a, report.levels);
            if (a->controls->sheet == STUDIO_SPECTRUM || a->controls->view.cider_bar_vis ||
                (a->controls->sheet == IMMERSIVE && a->controls->view.cider_imm_bg == 3)) {
                memcpy(a->controls->spectrum, report.levels, sizeof report.levels);
                a->dirty = true;
            }
        }
        return false;
    }
    s->waiting = false;
    if (report.kind != READY) {
        if (!s->routed)
            fail(a, "Could not load the effect. Check the stereo WAV.");
        else {
            COPY(a->status, "Invalid effect. The previous one is still active.");
            a->dirty = true;
        }
        return true;
    }
    ring_unwatch(a->ring, STUDIO_WATCHDOG);
    if (!s->routed) s->ready_ns = monotonic_now_ns();
    if (!s->routed && !output_override(a, s->sink, a->ff ? firefox_pid(a->ff) : 0)) {
        fail(a, "Could not select the Audio Studio sink.");
        return true;
    }
    if (s->save) commit(a->controls, &s->candidate);
    s->routed = true;
    s->armed = -1;
    COPY(a->status, "Audio Studio ready");
    a->dirty = true;
    studio_update(a);
    return true;
}
