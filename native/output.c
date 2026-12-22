// SPDX-License-Identifier: GPL-3.0-only
#include "output.h"
#include "sys.h"
#include <errno.h>
#include <fcntl.h>
#include <jansson.h>
#include <linux/openat2.h>
#include <linux/sched.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>

// The command line is always literal argv. Only the currently selected
// player's process tree is eligible. Never change a server default.
enum { DEVICE_LIMIT = 64, INPUT_LIMIT = 64, MAX_DEPTH = 8 };
enum job { NONE, DEVICES, STREAMS, ANCESTRY, MOVE, VERSIONS, RECHECK };
enum transport { LOCAL, NETWORK, AIRPLAY, CAST };
struct device {
    char name[256], description[288];
    enum transport kind;
};
struct input {
    uint32_t index;
    pid_t pid;
};
struct output {
    struct device sinks[DEVICE_LIMIT];
    struct input pending[INPUT_LIMIT];
    int count, streams, next, moved, failed;
    enum job job;
    pid_t command, player, checking;
    int pidfd, fd, player_fd, stream_fd, depth;
    bool eof, exited;
    char response[MIB], stat[4096];
    size_t used;
    pid_t discovery;
    int log_fd, discovery_fd;
    char line[1024];
    size_t filled;
    bool airplay_selected;
    char previous[256];
    bool overridden, previous_explicit, routing;
    int route_state;
    uint64_t revision;
    unsigned rechecks;
    bool remote;
    pid_t warm_player;
    int warm_fd;
};

// Only one native application instance per address space. This small
// copy survives fork even when the browser's arena has WIPEONFORK set.
static char sink[256];
static bool explicit_choice;
bool output_child(void) {
    if (!explicit_choice) return true;
    if (!*sink) return !unsetenv("PULSE_SINK");
    if (setenv("PULSE_SINK", sink, 1)) return false;
    const char *existing = getenv("PIPEWIRE_PROPS");
    char props[4096];
    int n = snprintf(props, sizeof props, "%s target.object=%s", existing ? existing : "", sink);
    return n > 0 && (size_t)n < sizeof props && !setenv("PIPEWIRE_PROPS", props, 1);
}
int output_count(const struct app *a) {
    return 1 + (a->output ? a->output->count : 0);
}
const char *output_name(const struct app *a, int index) {
    if (!index) return "System default";
    return index > 0 && index < output_count(a) ? a->output->sinks[index - 1].description : "";
}
int output_active(const struct app *a) {
    if (!*sink) return 0;
    for (int i = 1; i < output_count(a); ++i)
        if (!strcmp(sink, a->output->sinks[i - 1].name)) return i;
    return -1;
}
static bool notice(struct app *a, const char *message) {
    COPY(a->status, message);
    a->dirty = true;
    return false;
}
static bool ensure(struct app *a) {
    if (a->guest || !a->ring) return false;
    if (!a->output) {
        struct output *o = a->output = take(&a->storage, sizeof *o);
        if (!o) return notice(a, "No room to load audio outputs.");
        o->pidfd = o->fd = o->player_fd = o->stream_fd = -1;
        o->warm_fd = -1;
        o->discovery_fd = o->log_fd = -1;
    }
    if (a->output->job != NONE) return notice(a, "Wait for the audio output request.");
    return true;
}
static void drop(struct app *a, int *fd) {
    if (*fd >= 0 && !ring_close_fd(a->ring, *fd)) close(*fd);
    *fd = -1;
}
static void forget_warm_player(struct app *a) {
    a->output->warm_player = 0;
    drop(a, &a->output->warm_fd);
}
static void stop_command(struct app *a) {
    struct output *o = a->output;
    if (o->command > 0) {
        ring_unwatch(a->ring, OUTPUT_DATA);
        ring_unwatch(a->ring, OUTPUT_PID);
        ring_unwatch(a->ring, OUTPUT_TIMEOUT);
        if (!o->exited) {
            // The child is ours and has not yet been reaped.
            kill(o->command, SIGKILL);
            if (!ring_reap(a->ring, o->command))
                while (waitpid(o->command, NULL, 0) < 0 && errno == EINTR) {
                }
        }
    }
    drop(a, &o->pidfd);
    drop(a, &o->fd);
    o->command = 0;
}
static void done(struct app *a) {
    struct output *o = a->output;
    stop_command(a);
    if (o->job == ANCESTRY) ring_unwatch(a->ring, OUTPUT_PARENT);
    if (o->job == RECHECK) ring_unwatch(a->ring, OUTPUT_RECHECK);
    drop(a, &o->player_fd);
    drop(a, &o->stream_fd);
    o->job = NONE;
    if (o->routing) {
        o->route_state = -1;
        o->routing = false;
    }
    a->dirty = true;
}
static void stop_discovery(struct app *a) {
    struct output *o = a->output;
    ring_unwatch(a->ring, OUTPUT_RAOP_REFRESH);
    if (!o->discovery) return;
    ring_unwatch(a->ring, OUTPUT_RAOP_DATA);
    ring_unwatch(a->ring, OUTPUT_RAOP_PID);
    kill(o->discovery, SIGKILL);
    if (!ring_reap(a->ring, o->discovery))
        while (waitpid(o->discovery, NULL, 0) < 0 && errno == EINTR) {
        }
    drop(a, &o->discovery_fd);
    drop(a, &o->log_fd);
    o->discovery = 0;
    o->filled = 0;
}
void output_close(struct app *a) {
    if (a->output) {
        forget_warm_player(a);
        stop_discovery(a);
        done(a);
    }
    a->output = NULL;
    *sink = 0;
    explicit_choice = false;
}
static bool fail(struct app *a) {
    enum job job = a->output->job;
    if (job == DEVICES) a->output->count = 0;
    done(a);
    return notice(a, job == VERSIONS ? "Check the PipeWire packages or install pipewire-zeroconf."
                     : job == DEVICES
                         ? "Could not list devices. Check pactl and PipeWire Pulse."
                         : "Output selected for future playback. Could not move the active stream.");
}
static bool alive(int pidfd) {
    return pidfd >= 0 && pear_syscall6(SYS_pidfd_send_signal, pidfd, 0, 0, 0, 0, 0) == 0;
}
static bool launch(struct app *a, enum job job) {
    struct output *o = a->output;
    o->job = job;
    char index[16];
    char *list[] = {"pactl", "-f", "json", "list", job == DEVICES ? "sinks" : "sink-inputs", NULL};
    char *move[] = {"pactl", "move-sink-input", index, *sink ? sink : "@DEFAULT_SINK@", NULL};
    char *versions[] = {"pacman", "-Q", "pipewire", "pipewire-audio", "libpipewire", NULL};
    if (job == MOVE) snprintf(index, sizeof index, "%u", o->pending[o->next - 1].index);
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair)) return fail(a);
    struct clone_args opts = {
        .flags = CLONE_PIDFD, .pidfd = (uintptr_t)&o->pidfd, .exit_signal = SIGCHLD};
    struct ring *ring = a->ring;
    pid_t parent = getpid();
    long pid = pear_syscall6(SYS_clone3, (long)&opts, sizeof opts, 0, 0, 0, 0);
    if (pid == 0) {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != parent ||
            dup2(pair[1], STDOUT_FILENO) < 0)
            _exit(125);
        if (job == MOVE && (!alive(o->player_fd) || !alive(o->stream_fd))) _exit(125);
        sigset_t mask;
        sigemptyset(&mask);
        sigprocmask(SIG_SETMASK, &mask, NULL);
        ring_pin_worker(ring);
        if (pear_syscall6(SYS_close_range, 3, UINT_MAX, 0, 0, 0, 0) < 0) _exit(125);
        if (job == VERSIONS)
            execv("/usr/bin/pacman", versions);
        else
            execv("/usr/bin/pactl", job == MOVE ? move : list);
        _exit(127);
    }
    close(pair[1]);
    o->fd = pair[0];
    if (pid < 0) return fail(a);
    o->command = (pid_t)pid;
    o->used = 0;
    o->eof = o->exited = false;
    if (!ring_recv(ring, o->fd, OUTPUT_DATA) || !ring_watch(ring, o->pidfd, POLLIN, OUTPUT_PID, false) ||
        !ring_timeout(ring, 3500, OUTPUT_TIMEOUT, false))
        return fail(a);
    return true;
}
bool output_refresh(struct app *a) {
    if (!ensure(a)) return false;
    notice(a, "Finding audio outputs…");
    return launch(a, DEVICES);
}
static bool move_player(struct app *a, pid_t firefox_child) {
    struct output *o = a->output;
    o->remote = a->remote;
    o->player = a->remote ? firefox_child : a->local.pid;
    o->rechecks = 0;
    o->next = o->moved = o->streams = o->failed = 0;
    notice(a, "Audio output selected for future playback.");
    if (o->player <= 1 || o->player == getpid()) return true;
    o->player_fd = (int)pear_syscall6(SYS_pidfd_open, o->player, 0, 0, 0, 0, 0);
    if (o->player_fd < 0) return true;
    return launch(a, STREAMS);
}
bool output_select(struct app *a, int index, pid_t firefox_child) {
    if (output_overridden(a)) return notice(a, "Stop casting or Audio Studio before changing outputs.");
    if (!ensure(a) || index < 0 || index >= output_count(a)) return false;
    struct output *o = a->output;
    COPY(sink, index ? o->sinks[index - 1].name : "");
    ++o->revision;
    o->airplay_selected = index && o->sinks[index - 1].kind == AIRPLAY;
    explicit_choice = true;
    return move_player(a, firefox_child);
}
const char *output_selected(void) {
    return sink;
}
uint64_t output_revision(const struct app *a) {
    return a->output ? a->output->revision : 0;
}
bool output_overridden(const struct app *a) {
    return a->output && a->output->overridden;
}
int output_override_state(const struct app *a) {
    return output_overridden(a) ? a->output->route_state : -1;
}
bool output_lost(struct app *a, const char *name) {
    if (!output_overridden(a) || !name || strcmp(name, sink)) return false;
    struct output *o = a->output;
    forget_warm_player(a);
    done(a);
    COPY(sink, o->previous);
    explicit_choice = o->previous_explicit;
    o->overridden = false;
    ++o->revision;
    return true;
}
bool output_override(struct app *a, const char *name, pid_t firefox_child) {
    if (!name) {
        return output_lost(a, sink) && move_player(a, firefox_child);
    }
    const char *id = !strncmp(name, "pearcast-", 9)        ? name + 9
                     : !strncmp(name, "pear-studio-", 12)  ? name + 12
                     : !strncmp(name, "pear-airplay2-", 14) ? name + 14
                                                           : "";
    if (!*id || strlen(id) > 64 || id[strspn(id, "abcdef0123456789ABCDEF")] || output_overridden(a) ||
        !ensure(a))
        return false;
    struct output *o = a->output;
    COPY(o->previous, sink);
    o->previous_explicit = explicit_choice;
    ++o->revision;
    o->overridden = o->routing = explicit_choice = true;
    o->route_state = 0;
    COPY(sink, name);
    // A Firefox started for library access may have inherited the old
    // target before it had a playback stream. Only this exact instance can
    // need a later move. New processes already inherit the private sink.
    if (firefox_child > 1 && firefox_child != getpid() &&
        (!a->remote || !a->playing || a->pending)) {
        o->warm_fd = (int)pear_syscall6(SYS_pidfd_open, firefox_child, 0, 0, 0, 0, 0);
        if (o->warm_fd >= 0) o->warm_player = firefox_child;
    }
    if (!move_player(a, firefox_child)) {
        output_override(a, NULL, firefox_child);
        return false;
    }
    if (o->job == NONE) {
        o->routing = false;
        o->route_state = 1;
    }
    return true;
}
static void end_recheck(struct app *a) {
    // A new player already inherited the private sink. Don't move the old one.
    a->output->routing = false;
    a->output->route_state = 1;
    done(a);
}
void output_update(struct app *a, pid_t firefox_child) {
    struct output *o = a->output;
    if (!o || !o->overridden) return;
    if (o->job == RECHECK &&
        (a->remote != o->remote || (a->remote ? firefox_child : a->local.pid) != o->player))
        end_recheck(a);
    if (!o->warm_player) return;
    if (firefox_child != o->warm_player || o->route_state < 0) {
        forget_warm_player(a);
        return;
    }
    if (!a->remote || !a->have_song || !a->playing || a->pending || o->job != NONE) return;
    // Consume the saved pidfd before the first request. Neither pause/resume
    // nor a second song can re-arm this check.
    if (!alive(o->warm_fd)) {
        forget_warm_player(a);
        return;
    }
    o->player = o->warm_player;
    o->remote = true;
    o->rechecks = 0;
    o->player_fd = o->warm_fd;
    o->warm_player = 0;
    o->warm_fd = -1;
    o->next = o->moved = o->streams = o->failed = 0;
    o->routing = true;
    o->route_state = 0;
    launch(a, STREAMS);
}
static bool property(json_t *object, const char *key, const char *expected) {
    const char *value = json_string_value(json_object_get(object, key));
    return value && !strcasecmp(value, expected);
}
static enum transport transport(const char *name, json_t *props) {
    if (!strncasecmp(name, "raop_", 5) || property(props, "device.api", "raop")) return AIRPLAY;
    if (!strncasecmp(name, "chromecast.", 11) || property(props, "device.api", "chromecast") ||
        property(props, "device.api", "googlecast"))
        return CAST;
    if (!strncasecmp(name, "tunnel.", 7) || property(props, "device.bus", "network") ||
        property(props, "device.api", "rtp") || property(props, "device.api", "snapcast"))
        return NETWORK;
    return LOCAL;
}
static int compare_devices(const void *left, const void *right) {
    const struct device *a = left, *b = right;
    if ((a->kind == LOCAL) != (b->kind == LOCAL)) return a->kind == LOCAL ? 1 : -1;
    return strcasecmp(a->description, b->description);
}
static void parse_sinks(struct output *o, json_t *list) {
    static const char *const prefixes[] = {"", "Network · ", "AirPlay · ", "Google Cast · "};
    size_t i;
    json_t *item;
    bool duplicate[DEVICE_LIMIT] = {0};
    o->count = 0;
    json_array_foreach(list, i, item) {
        const char *name = json_string_value(json_object_get(item, "name"));
        const char *desc = json_string_value(json_object_get(item, "description"));
        size_t n = name ? strlen(name) : 0;
        if (!n || *name == '-' || n >= sizeof o->sinks[0].name || !strncasecmp(name, "pear-", 5) ||
            !strncasecmp(name, "pearcast-", 9) || (n >= 8 && !strcmp(name + n - 8, ".monitor")) ||
            strspn(name, "0123456789") == n ||
            name[strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-:")])
            continue;
        int j = 0;
        while (j < o->count && strcmp(o->sinks[j].name, name))
            ++j;
        if (j < o->count) {
            duplicate[j] = true;
            continue;
        }
        if (o->count >= DEVICE_LIMIT) continue;
        if (!desc || !*desc || strlen(desc) > 180) desc = name;
        for (const unsigned char *p = (const unsigned char *)desc; *p; ++p)
            if (*p < 32 || *p == 127) {
                desc = name;
                break;
            }
        struct device *device = o->sinks + o->count++;
        COPY(device->name, name);
        device->kind = transport(name, json_object_get(item, "properties"));
        snprintf(device->description, sizeof device->description, "%s%s", prefixes[device->kind], desc);
    }
    int count = 0;
    for (int j = 0; j < o->count; ++j)
        if (!duplicate[j]) o->sinks[count++] = o->sinks[j];
    o->count = count;
    qsort(o->sinks, o->count, sizeof o->sinks[0], compare_devices);
}
static pid_t process(json_t *field) {
    json_int_t n = json_integer_value(field);
    if (json_is_string(field)) {
        const char *id = json_string_value(field);
        if (!*id || strlen(id) > 10 || id[strspn(id, "0123456789")]) return 0;
        n = strtoll(id, NULL, 10);
    }
    return n > 1 && n <= INT_MAX ? (pid_t)n : 0;
}
static void parse_inputs(struct output *o, json_t *list) {
    size_t i;
    json_t *item;
    json_array_foreach(list, i, item) {
        json_t *properties = json_object_get(item, "properties");
        json_t *index = json_object_get(item, "index");
        pid_t pid = process(json_object_get(properties, "application.process.id"));
        json_int_t id = json_integer_value(index);
        if (!pid || !json_is_integer(index) || id < 0 || id >= UINT32_MAX) continue;
        o->pending[o->streams++] = (struct input){(uint32_t)id, pid};
        if (o->streams == INPUT_LIMIT) break;
    }
}

static bool inspect_parent(struct app *a, pid_t pid) {
    struct output *o = a->output;
    if (pid <= 1 || pid == getpid() || ++o->depth > MAX_DEPTH) return false;
    o->checking = pid;
    o->job = ANCESTRY;
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/stat", pid);
    return ring_read_file(a->ring, path, o->stat, sizeof(o->stat) - 1, OUTPUT_PARENT);
}
// A restart can break a list request or leave the player briefly absent.
// Retain its original pidfd. Never replay a move or poll a healthy route.
static bool recheck_streams(struct app *a) {
    struct output *o = a->output;
    static const unsigned delay[] = {250, 750, 1500};
    if (!o->routing || o->failed || o->moved || !a->playing || !a->have_song ||
        strncmp(sink, "pear-studio-", 12) || o->rechecks >= LEN(delay) || !alive(o->player_fd) ||
        !ring_timeout(a->ring, delay[o->rechecks], OUTPUT_RECHECK, false))
        return false;
    stop_command(a);
    ++o->rechecks;
    o->job = RECHECK;
    return true;
}
static void next_input(struct app *a) {
    struct output *o = a->output;
    drop(a, &o->stream_fd);
    while (o->next < o->streams && alive(o->player_fd)) {
        pid_t pid = o->pending[o->next++].pid;
        o->depth = 0;
        o->stream_fd = (int)pear_syscall6(SYS_pidfd_open, pid, 0, 0, 0, 0, 0);
        if (o->stream_fd >= 0 && inspect_parent(a, pid)) return;
        drop(a, &o->stream_fd);
    }
    if (o->routing) {
        if (o->moved && o->warm_player == o->player) forget_warm_player(a);
        // The playback notification can race a scan of a still-idle
        // browser. Let its one-shot check run before rejecting the route.
        bool waiting = a->remote && o->warm_player;
        if (!waiting && recheck_streams(a)) return;
        o->route_state = (o->failed || (!o->moved && a->playing && !waiting)) ? -1 : 1;
        o->routing = false;
    }
    done(a);
    notice(a, o->failed
                  ? "An active stream could not be moved. New playback will use the selected output."
              : o->moved ? "Pear audio output changed."
                         : "Output selected for future playback.");
}
static void verify(struct app *a, int result) {
    struct output *o = a->output;
    if (result > 0 && alive(o->player_fd) && alive(o->stream_fd)) {
        o->stat[result] = 0;
        // comm may contain ')' or spaces. The final ')' precedes state and PPID.
        const char *end = strrchr(o->stat, ')');
        int parent;
        if (end && sscanf(end + 1, " %*c %d", &parent) == 1) {
            if (o->checking == o->player) {
                if (parent == getpid()) {
                    launch(a, MOVE);
                    return;
                }
            } else if (inspect_parent(a, parent))
                return;
        }
    }
    next_input(a);
}
// AirPlay.cs uses a local pw-cli monitor. Its module vanishes with this
// process. Discovery neither captures audio nor changes the system default.
#define PW_DIR "/usr/lib/pipewire-0.3"
#define DISCOVER "libpipewire-module-raop-discover"
#define RAOP_SINK "libpipewire-module-raop-sink"
static bool trusted_module(const char *directory, const char *name) {
    char path[PATH_MAX];
    if (snprintf(path, sizeof path, "%s/%s", directory, name) >= PATH_MAX) return false;
    struct open_how how = {.flags = O_PATH | O_CLOEXEC, .resolve = RESOLVE_NO_SYMLINKS};
    long fd = pear_syscall6(SYS_openat2, AT_FDCWD, (long)path, (long)&how, sizeof how, 0, 0);
    if (fd < 0) return false;
    struct stat st;
    bool ok = !fstat((int)fd, &st) && !(st.st_mode & 0022) && (st.st_uid == getuid() || !st.st_uid) &&
              (*name ? S_ISREG(st.st_mode) && st.st_size > 0 : S_ISDIR(st.st_mode));
    close((int)fd);
    return ok;
}
// Match the complete epoch, upstream version and package release before
// reusing an explicitly installed Pear module pair on Arch.
static bool private_modules(struct app *a, char path[PATH_MAX]) {
    struct output *o = a->output;
    const char prefix[] = "pipewire ";
    if (o->used >= sizeof o->response) return false;
    o->response[o->used] = 0;
    if (strncmp(o->response, prefix, sizeof prefix - 1)) return false;
    const char *v = o->response + sizeof prefix - 1;
    size_t n = strspn(v, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-:+");
    if (!n || n > 80 || v[n] != '\n' || strcspn(v, "0123456789") >= n) return false;
    char expected[352], version[81], dir[PATH_MAX];
    memcpy(version, v, n);
    version[n] = 0;
    int count = snprintf(expected, sizeof expected, "pipewire %s\npipewire-audio %s\nlibpipewire %s\n",
                         version, version, version);
    if (count != (int)o->used || memcmp(expected, o->response, o->used)) return false;
    for (char *p = version; *p; ++p)
        if (*p == ':') *p = '_';
    return snprintf(dir, sizeof dir, "%s/pipewire/%s", a->root, version) < PATH_MAX &&
           trusted_module(dir, "") && trusted_module(dir, DISCOVER ".so") &&
           trusted_module(dir, RAOP_SINK ".so") &&
           snprintf(path, PATH_MAX, PW_DIR ":%s", dir) < PATH_MAX;
}
bool output_discovering(const struct app *a) {
    return a->output && (a->output->discovery > 0 || a->output->job == VERSIONS);
}
static bool discovery_failed(struct app *a) {
    stop_discovery(a);
    notice(a, "AirPlay stopped. Check Avahi, pw-cli and the PipeWire RAOP modules.");
    return false;
}
static bool start_discovery(struct app *a, const char *modules) {
    struct output *o = a->output;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair)) return discovery_failed(a);
    struct clone_args opts = {
        .flags = CLONE_PIDFD, .pidfd = (uintptr_t)&o->discovery_fd, .exit_signal = SIGCHLD};
    pid_t parent = getpid();
    long pid = pear_syscall6(SYS_clone3, (long)&opts, sizeof opts, 0, 0, 0, 0);
    if (!pid) {
        sigset_t mask;
        sigemptyset(&mask);
        char *argv[] = {
            "pw-cli",
            "-m",
            "load-module",
            DISCOVER,
            "{ stream.rules = [ { matches = [ { raop.ip = \"~.*\" } ] actions = { create-stream = { "
            "stream.props = { node.virtual = true priority.session = 0 } } } } ] }",
            NULL};
        int nil = open("/dev/null", O_RDONLY);
        if (nil < 0 || prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != parent ||
            sigprocmask(SIG_SETMASK, &mask, NULL) || dup2(nil, 0) < 0 || dup2(pair[1], 1) < 0 ||
            dup2(pair[1], 2) < 0 || pear_syscall6(SYS_close_range, 3, UINT_MAX, 0, 0, 0, 0) < 0 ||
            setenv("LC_ALL", "C", 1) || (modules && setenv("PIPEWIRE_MODULE_DIR", modules, 1)))
            _exit(125);
        ring_pin_worker(a->ring);
        execv("/usr/bin/pw-cli", argv);
        _exit(127);
    }
    close(pair[1]);
    if (pid < 0) {
        close(pair[0]);
        return discovery_failed(a);
    }
    o->discovery = (pid_t)pid;
    o->log_fd = pair[0];
    ring_unwatch(a->ring, OUTPUT_RAOP_REFRESH);
    if (!ring_recv(a->ring, o->log_fd, OUTPUT_RAOP_DATA) ||
        !ring_watch(a->ring, o->discovery_fd, POLLIN, OUTPUT_RAOP_PID, false) ||
        !ring_timeout(a->ring, 1800, OUTPUT_RAOP_REFRESH, false))
        return discovery_failed(a);
    notice(a, "Looking for AirPlay speakers. Select an output to send audio.");
    return true;
}
bool output_discover(struct app *a, bool enable) {
    struct output *o = a->output;
    if (!enable) {
        if (!output_discovering(a)) return false;
        if (o->airplay_selected)
            return notice(a, "Choose another output before stopping AirPlay discovery.");
        if (o->job == VERSIONS) done(a);
        stop_discovery(a);
        ring_timeout(a->ring, 350, OUTPUT_RAOP_REFRESH, false);
        notice(a, "AirPlay discovery stopped.");
        return true;
    }
    if (a->offline || a->guest) return notice(a, "Network discovery is unavailable in offline mode.");
    if (output_discovering(a) || !ensure(a)) return false;
    o = a->output;
    for (int i = 0; i < o->count; ++i)
        if (o->sinks[i].kind == AIRPLAY)
            return notice(a, "AirPlay speakers are already listed. Select an output.");
    if (*a->root == '/' && !strchr(a->root, ':') && !getenv("PIPEWIRE_MODULE_DIR") &&
        !access("/usr/bin/pacman", X_OK) && access(PW_DIR "/" DISCOVER ".so", F_OK) &&
        access(PW_DIR "/" RAOP_SINK ".so", F_OK)) {
        char dir[PATH_MAX];
        if (snprintf(dir, sizeof dir, "%s/pipewire", a->root) < PATH_MAX && trusted_module(dir, "")) {
            notice(a, "Checking the installed PipeWire version…");
            return launch(a, VERSIONS);
        }
    }
    return start_discovery(a, NULL);
}
static bool discovery_event(struct app *a, uint64_t tag, int result, bool more) {
    struct output *o = a->output;
    if (tag == OUTPUT_RAOP_REFRESH) {
        if (o->job == NONE) output_refresh(a);
        return false;
    }
    if (!o->discovery) return false;
    const char *data = ring_data(a->ring);
    if (tag == OUTPUT_RAOP_PID || result <= 0 || !data) {
        discovery_failed(a);
        return true;
    }
    // pw-cli may stay alive even when the module failed to load. Its log
    // can split lines across packets. Never echo untrusted receiver names.
    for (int i = 0; i < result; ++i) {
        if (data[i] != '\n' && o->filled + 1 < sizeof o->line) {
            o->line[o->filled++] = data[i];
            continue;
        }
        o->line[o->filled] = 0;
        o->filled = 0;
        if (strcasestr(o->line, "error:") || strcasestr(o->line, "could not load module") ||
            strcasestr(o->line, "can't make browser") || strcasestr(o->line, "can't load module")) {
            discovery_failed(a);
            return true;
        }
    }
    if (!more && !ring_recv(a->ring, o->log_fd, OUTPUT_RAOP_DATA)) {
        discovery_failed(a);
        return true;
    }
    return false;
}

bool output_event(struct app *a, uint64_t tag, int result, bool more) {
    struct output *o = a->output;
    if (!o) return false;
    if (tag >= OUTPUT_RAOP_DATA && tag < OUTPUT_END) return discovery_event(a, tag, result, more);
    if (o->job == NONE) return false;
    if (tag == OUTPUT_RECHECK) {
        if (o->job != RECHECK) return false;
        if (!a->playing || !a->have_song || a->remote != o->remote ||
            (!o->remote && a->local.pid != o->player) || !alive(o->player_fd)) {
            end_recheck(a);
            return true;
        }
        o->next = o->streams = 0;
        return !launch(a, STREAMS);
    }
    if (tag == OUTPUT_PARENT) {
        if (o->job != ANCESTRY) return false;
        verify(a, result);
        return o->job == NONE;
    }
    if (tag == OUTPUT_DATA) {
        if (result < 0 || (size_t)result > sizeof(o->response) - o->used) {
            fail(a);
            return true;
        }
        if (!result)
            o->eof = true;
        else {
            const void *data = ring_data(a->ring);
            if (!data || (!more && !ring_recv(a->ring, o->fd, OUTPUT_DATA))) {
                fail(a);
                return true;
            }
            memcpy(o->response + o->used, data, (size_t)result);
            o->used += (size_t)result;
        }
    } else if (tag == OUTPUT_PID) {
        int status = 0;
        pid_t pid;
        do
            pid = waitpid(o->command, &status, WNOHANG);
        while (pid < 0 && errno == EINTR);
        if (pid != o->command || !WIFEXITED(status) || WEXITSTATUS(status)) {
            o->exited = pid != 0;
            if (o->job == STREAMS && recheck_streams(a)) return false;
            if (o->job == MOVE) {
                stop_command(a);
                ++o->failed;
                next_input(a);
                return o->job == NONE;
            }
            fail(a);
            return true;
        }
        o->exited = true;
    } else if (tag == OUTPUT_TIMEOUT) {
        if (o->job == STREAMS && recheck_streams(a)) return false;
        fail(a);
        return true;
    }
    if (!o->exited || !o->eof) return false;
    stop_command(a);
    if (o->job == VERSIONS) {
        char modules[PATH_MAX];
        if (!private_modules(a, modules)) {
            fail(a);
            return true;
        }
        done(a);
        start_discovery(a, modules);
    } else if (o->job == MOVE) {
        ++o->moved;
        next_input(a);
    } else {
        json_t *list = json_loadb(o->response, o->used, JSON_REJECT_DUPLICATES, NULL);
        if (!json_is_array(list)) {
            json_decref(list);
            fail(a);
            return true;
        }
        if (o->job == DEVICES) {
            parse_sinks(o, list);
            done(a);
            notice(a, !o->overridden && output_active(a) < 0
                          ? "Selected output unavailable. Reconnect it or choose another output."
                          : o->count ? "" : "No additional devices found.");
        } else {
            parse_inputs(o, list);
            next_input(a);
        }
        json_decref(list);
    }
    return o->job == NONE;
}
