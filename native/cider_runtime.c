// SPDX-License-Identifier: GPL-3.0-only
// One explicitly requested session. All guest input, including forged frame
// messages, is treated as untrusted data. No code runs in the player process.
#include "cider_internal.h"
#include "firefox.h"
#include "lyrics.h"
#include "tools/desktop.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { CHANNEL = CIDER_LIVE_START, SENT, DEADLINE, CHILD, LIMIT = 65536, MAX_QUEUE = 100 };
struct keyed {
    char key[33], id[25];
    int row;
};
struct cider_runtime {
    struct area memory;
    int fd, pidfd;
    pid_t child;
    bool sending, changed, meter, had_signal;
    enum cider_request request;
    int64_t next_spectrum, allow_panel, next_panel;
    int64_t started, last_pong, next_action, notice, frame, period, allow_show;
    unsigned messages, total;
    char input[LIMIT];
    size_t received;
    struct keyed queue[MAX_QUEUE];
    char *pending[16]; // newline-delimited JSON, maximum 16 outstanding updates
    unsigned count;
    size_t sent;
    json_t *state;
};
static int64_t ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * INT64_C(1000) + t.tv_nsec / 1000000;
}
static void status(struct app *a, const char *s) {
    COPY(a->status, s);
    a->dirty = true;
}
static bool verified_path(char *path) {
    const char *override = getenv("PEAR_CIDER_WORKER");
    if (override && *override) {
        if (*override != '/' || strlen(override) >= PATH_MAX) return false;
        strcpy(path, override);
    } else {
        ssize_t n = readlink("/proc/self/exe", path, PATH_MAX - 1);
        if (n < 1 || n >= PATH_MAX - 1) return false;
        path[n] = 0;
        char *base = strrchr(path, '/');
        if (!base || base - path + sizeof "/pear-cider-worker" > PATH_MAX) return false;
        strcpy(base, "/pear-cider-worker");
    }
    struct stat st;
    return !lstat(path, &st) && S_ISREG(st.st_mode) && !(st.st_mode & 0022) &&
           (st.st_uid == geteuid() || !st.st_uid) && !access(path, X_OK);
}
// Share only the Wayland socket with GTK, never an X socket, browser profile,
// bus, audio sockets, user directory or host environment. WebKit's own
// sandbox remains enabled inside this networkless namespace.
static bool launch(struct cider_runtime *r) {
    const char *display = getenv("WAYLAND_DISPLAY"), *root = getenv("XDG_RUNTIME_DIR");
    if (!root || *root != '/' || !display || !*display ||
        strspn(display, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") !=
            strlen(display))
        return false;
    char path[PATH_MAX], sock[PATH_MAX];
    struct stat st;
    int len = snprintf(sock, sizeof sock, "%s/%s", root, display);
    if (len < 1 || (size_t)len >= sizeof sock || lstat(sock, &st) || !S_ISSOCK(st.st_mode) ||
        st.st_uid != geteuid() || !verified_path(path) || access("/usr/bin/bwrap", X_OK))
        return false;
    char *const args[] = {"/usr/bin/bwrap",
                          "--unshare-all",
                          "--die-with-parent",
                          "--new-session",
                          "--cap-drop",
                          "ALL",
                          "--clearenv",
                          "--ro-bind",
                          "/usr",
                          "/usr",
                          "--symlink",
                          "usr/lib",
                          "/lib",
                          "--symlink",
                          "usr/lib64",
                          "/lib64",
                          "--symlink",
                          "usr/bin",
                          "/bin",
                          "--proc",
                          "/proc",
                          "--dev",
                          "/dev",
                          "--tmpfs",
                          "/tmp",
                          "--dir",
                          "/tmp/home",
                          "--dir",
                          "/tmp/run",
                          "--ro-bind",
                          sock,
                          "/tmp/run/wayland-0",
                          "--ro-bind",
                          path,
                          "/worker",
                          "--ro-bind-try",
                          "/etc/fonts",
                          "/etc/fonts",
                          "--ro-bind-try",
                          "/etc/ld.so.cache",
                          "/etc/ld.so.cache",
                          "--ro-bind-try",
                          "/var/cache/fontconfig",
                          "/var/cache/fontconfig",
                          "--dir",
                          "/sys/dev",
                          "--dir",
                          "/sys/kernel",
                          "--dir",
                          "/sys/bus",
                          "--dir",
                          "/sys/fs",
                          "--dir",
                          "/sys/block",
                          "--dir",
                          "/sys/module",
                          "--dir",
                          "/sys/devices",
                          "--dir",
                          "/sys/class",
                          "--dir",
                          "/sys/firmware",
                          "--setenv",
                          "HOME",
                          "/tmp/home",
                          "--setenv",
                          "XDG_RUNTIME_DIR",
                          "/tmp/run",
                          "--setenv",
                          "WAYLAND_DISPLAY",
                          "wayland-0",
                          "--setenv",
                          "GDK_BACKEND",
                          "wayland",
                          "--setenv",
                          "GSK_RENDERER",
                          "cairo",
                          "--setenv",
                          "GTK_A11Y",
                          "none",
                          "--setenv",
                          "GIO_USE_VFS",
                          "local",
                          "--setenv",
                          "LIBGL_ALWAYS_SOFTWARE",
                          "1",
                          "--setenv",
                          "WEBKIT_DISABLE_DMABUF_RENDERER",
                          "1",
                          "--setenv",
                          "PATH",
                          "/usr/bin",
                          "--setenv",
                          "LANG",
                          "C.UTF-8",
                          "--setenv",
                          "PEAR_PLUGIN_PROCESS",
                          "1",
                          "--chdir",
                          "/tmp/home",
                          "--",
                          "/worker",
                          NULL};
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair)) return false;
    pid_t parent = getpid();
    pid_t child = fork();
    if (!child) {
        sigset_t clear;
        sigemptyset(&clear);
        int err = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (err < 0 || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
            prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || parent != getppid() ||
            sigprocmask(SIG_SETMASK, &clear, NULL) || chdir("/") || dup2(pair[1], 0) < 0 ||
            dup2(pair[1], 1) < 0 || dup2(err, 2) < 0 || syscall(SYS_close_range, 3, UINT_MAX, 0) < 0)
            _exit(125);
        char *const empty[] = {NULL};
        execve(args[0], args, empty);
        _exit(126);
    }
    close(pair[1]);
    r->fd = pair[0];
    if (child < 0) return false;
    r->child = child;
    r->pidfd = (int)syscall(SYS_pidfd_open, child, 0);
    return r->pidfd >= 0 && fcntl(r->fd, F_SETFL, O_NONBLOCK) == 0;
}

static bool flush(struct app *a) {
    struct cider_runtime *r = a->cider->live;
    if (r->sending || !r->count) return true;
    const char *s = r->pending[0] + r->sent;
    // ring_send copies this bounded slice. An immediate Stop can free the
    // package and pending messages without racing the kernel.
    unsigned n = (unsigned)strnlen(s, 4096);
    r->sending = ring_send(a->ring, r->fd, s, n, SENT, false);
    return r->sending;
}
static bool transmit(struct app *a, json_t *json, const char *literal) {
    struct cider_runtime *r = a->cider->live;
    if ((!json && !literal) || r->count >= LEN(r->pending)) {
        json_decref(json);
        return false;
    }
    size_t n = json ? json_dumpb(json, NULL, 0, JSON_COMPACT) : strlen(literal);
    size_t limit = a->cider->view.ready ? 512 * 1024 : 60 * MIB;
    char *s = n && n < limit ? malloc(n + 2) : NULL;
    if (s && json && json_dumpb(json, s, n, JSON_COMPACT) != n) {
        free(s);
        s = NULL;
    }
    if (s && literal) memcpy(s, literal, n);
    json_decref(json);
    if (!s) return false;
    s[n] = '\n';
    s[n + 1] = 0;
    r->pending[r->count++] = s;
    return flush(a);
}
bool cider_valid_text(const char *s, size_t n) {
    if (!s || !*s || strlen(s) >= n) return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (*p < 32 || *p == 127 || (*p == 0xc2 && p[1] < 0xa0) ||
            (*p == 0xe2 && ((p[1] == 0x80 && p[2] >= 0x8b && p[2] <= 0x8f) ||
                            (p[1] == 0x80 && p[2] >= 0xa8 && p[2] <= 0xae) ||
                            (p[1] == 0x81 && p[2] >= 0xa0 && p[2] <= 0xaf))))
            return false;
    return true;
}
static const char *text(json_t *obj, const char *key) {
    const char *s = json_string_value(json_object_get(obj, key));
    return s ? s : "";
}
static bool eligible(const struct song *s) {
    return !s->video && !s->path && !*s->collection && *s->name && *s->id >= '1' && *s->id <= '9' &&
           strlen(s->id) <= 20 && strspn(s->id, "0123456789") == strlen(s->id);
}
static int queue_start(const struct app *a) {
    return a->have_song && a->queue_index >= 0 && a->queue_index < a->tabs[QUEUE].n ? a->queue_index + 1
                                                                                    : 0;
}
static bool same_queue(const struct app *a) {
    const struct list *q = a->tabs + QUEUE;
    const struct cider_runtime *r = a->cider->live;
    unsigned n = 0;
    for (int i = queue_start(a); i < q->n && n < MAX_QUEUE; i++) {
        if (!eligible(q->songs + i)) continue;
        if (n >= r->total || r->queue[n].row != i || strcmp(q->songs[i].id, r->queue[n].id))
            return false;
        ++n;
    }
    return n == r->total;
}
static json_t *queue(struct app *a) {
    struct cider_runtime *r = a->cider->live;
    const struct list *q = a->tabs + QUEUE;
    r->total = 0;
    json_t *list = json_array();
    if (!list) return NULL;
    for (int i = queue_start(a); i < q->n && r->total < MAX_QUEUE; i++) {
        const struct song *s = q->songs + i;
        if (!eligible(s)) continue;
        struct keyed *entry = &r->queue[r->total++];
        entry->row = i;
        COPY(entry->id, s->id);
        unsigned char key[16];
        if (getrandom(key, sizeof key, GRND_NONBLOCK) != sizeof key) goto fail;
        for (unsigned j = 0; j < sizeof key; j++)
            snprintf(entry->key + 2 * j, 3, "%02x", key[j]);
        json_t *row =
            json_pack("{s:s,s:s,s:s,s:s,s:s,s:i}", "id", s->id, "title", s->name, "artist", s->artist,
                      "album", s->album, "key", entry->key, "duration", s->duration);
        if (!row || json_array_append_new(list, row)) goto fail;
    }
    return list;
fail:
    json_decref(list);
    return NULL;
}
static double seconds(double n) {
    return n > 0 && n < 1000000 ? n : 0;
}
static json_t *state(struct app *a) {
    const struct song *s = &a->current;
    bool public = a->have_song && a->remote && !a->pending && eligible(s);
    const char *repeat = a->repeat == REPEAT_ALL ? "all" : a->repeat == REPEAT_ONE ? "one" : "none";
    bool live = a->remote && !strncmp(s->id, "ra.", 3);
    char market[3] = {0};
    for (unsigned i = 0; i < 2; i++)
        market[i] = (char)tolower((unsigned char)a->market[i]);
    json_t *out = json_pack(
        "{s:s,s:s,s:s,s:s,s:s,s:f,s:f,s:b,s:b,s:b,s:b,s:s,s:f,s:f}", "market", market, "id",
        public ? s->id : "", "title", public ? s->name : "", "artist", public ? s->artist : "", "album",
        public ? s->album : "", "duration", seconds(a->duration), "position", seconds(a->position),
        "live", live, "playing", a->playing, "shuffle", a->shuffle, "mini", a->mini, "repeat", repeat,
        "speed", a->speed >= .5 && a->speed <= 2 ? a->speed : 1.0, "volume", seconds(a->volume));
    json_t *lines = json_array();
    size_t used = 0;
    if (public && a->lyrics)
        for (int i = 0; i < lyrics_count(a) && i < 512; i++) {
            const char *line = lyrics_text(a, i);
            if (!line || strlen(line) > 1024 || (used += strlen(line) + 48) > 22000) break;
            json_array_append_new(lines,
                                  json_pack("{s:f,s:s}", "time", lyrics_time(a, i), "text", line));
        }
    json_object_set_new(out, "lyrics", lines);
    return out;
}
static bool boot(struct app *a) {
    struct cider *p = a->cider;
    json_t *initial = state(a);
    if (!initial) return false;
    if (p->view.queue && json_object_set_new(initial, "queue", queue(a))) {
        json_decref(initial);
        return false;
    }
    if (!p->config) p->config = json_object();
    json_t *init = json_pack("{s:s,s:{s:s,s:s,s:s,s:O,s:O,s:O,s:o}}", "type", "init", "pear", "id",
                             p->view.id, "name", p->view.name, "main", p->main, "files", p->files,
                             "modules", p->modules, "config", p->config, "state", initial);
    return transmit(a, init, NULL);
}
void cider_stop(struct app *a) {
    if (!a->cider || !a->cider->live) return;
    struct cider_runtime *r = a->cider->live;
    a->cider->live = NULL;
    for (int i = CHANNEL; i <= CHILD; i++)
        ring_unwatch(a->ring, i);
    if (r->fd >= 0) {
        shutdown(r->fd, SHUT_RDWR);
        close(r->fd);
    }
    if (r->child > 0) {
        // Only our unreaped bubblewrap supervisor. Its isolated PID namespace
        // and --die-with-parent own all descendants including WebKit.
        kill(r->child, SIGKILL);
        if (!ring_reap(a->ring, r->child))
            while (waitpid(r->child, NULL, 0) < 0 && errno == EINTR) {
            }
    }
    if (r->pidfd >= 0) close(r->pidfd);
    json_decref(r->state);
    for (unsigned i = 0; i < r->count; i++)
        free(r->pending[i]);
    struct area mem = r->memory;
    area_free(&mem);
    struct cider_view *v = &a->cider->view;
    v->running = v->ready = v->playback = v->queue = v->spectrum = false;
    v->count = 0;
    memset(v->copy, 0, sizeof v->copy);
    status(a, "Cider plugin stopped");
}
static bool fail(struct app *a, const char *why) {
    cider_stop(a);
    status(a, why);
    return true;
}
bool cider_start(struct app *a, bool playback, bool share) {
    return cider_start_granted(a, playback, share, false);
}
bool cider_start_granted(struct app *a, bool playback, bool share, bool spectrum) {
    struct cider *p = a->cider;
    if (!p || !p->files || !a->ring || p->live || a->guest || a->native_test) return false;
    struct area mem = area_new(sizeof(struct cider_runtime), true);
    if (!mem.base) return false;
    struct cider_runtime *r = p->live = mem.base;
    r->memory = mem;
    r->pidfd = r->fd = -1;
    p->view.playback = playback;
    p->view.queue = share;
    p->view.spectrum = spectrum;
    if (!launch(r) || !ring_recv(a->ring, r->fd, CHANNEL) ||
        !ring_watch(a->ring, r->pidfd, POLLIN, CHILD, false) ||
        !ring_timeout(a->ring, 3000, DEADLINE, false) || !boot(a)) {
        fail(a, "Unable to start the offline Wayland worker. Check WebKitGTK and bubblewrap.");
        return false;
    }
    r->started = r->last_pong = ms();
    p->view.running = true;
    status(a, "Starting sandboxed Cider plugin…");
    return true;
}
enum cider_request cider_poll(struct app *a) {
    struct cider_runtime *r = a->cider ? a->cider->live : NULL;
    if (!r) return CIDER_REQUEST_NONE;
    enum cider_request request = r->request;
    r->request = CIDER_REQUEST_NONE;
    return request;
}
bool cider_meter(const struct app *a) {
    const struct cider_view *v = cider_view(a);
    return v && v->running && v->ready && v->spectrum && a->cider->live && a->cider->live->meter;
}
void cider_feed(struct app *a, const uint8_t levels[28]) {
    if (!cider_meter(a)) return;
    struct cider_runtime *r = a->cider->live;
    int64_t now = ms();
    if (!levels && !r->had_signal) return;
    if (levels && (now < r->next_spectrum || r->count > 1)) return;
    // A frame contains only bounded energy levels. No waveform samples,
    // microphone data or device names cross the process boundary.
    char line[160] = "{\"type\":\"spectrum\",\"bins\":[";
    size_t used = strlen(line);
    for (unsigned i = 0; i < 28; i++) {
        unsigned n = levels ? levels[i] : 0;
        n = n >= 100 ? 255 : (n * 255 + 50) / 100;
        used += (size_t)snprintf(line + used, sizeof line - used, "%u%s", n, i == 27 ? "]}" : ",");
    }
    r->next_spectrum = now + 75;
    r->had_signal = levels != NULL;
    if (!transmit(a, NULL, line)) fail(a, "Plugin meter unavailable");
}
void cider_show(struct app *a) {
    const struct cider_view *v = cider_view(a);
    if (v && v->ready && !transmit(a, NULL, "show")) fail(a, "Plugin unavailable");
}
void cider_clear_copy(struct app *a) {
    if (a->cider) memset(a->cider->view.copy, 0, sizeof a->cider->view.copy);
}
void cider_run(struct app *a, int index) {
    const struct cider_view *v = cider_view(a);
    if (!v || !v->ready || index < 0 || index >= v->count) return;
    a->cider->live->allow_show = ms() + 4000;
    a->cider->live->allow_panel = ms() + 1500;
    if (!transmit(a, json_pack("{s:s,s:i}", "type", "run", "index", index), NULL))
        fail(a, "Plugin unavailable");
}
void cider_update(struct app *a) {
    const struct cider_view *v = cider_view(a);
    if (!v || !v->ready) return;
    struct cider_runtime *r = a->cider->live;
    int64_t now = ms();
    if (r->frame > now || r->count > 2) return;
    r->frame = now + 200;
    if (v->queue && !same_queue(a) &&
        !transmit(a, json_pack("{s:s,s:o}", "type", "queue", "songs", queue(a)), NULL)) {
        fail(a, "Plugin queue unavailable");
        return;
    }
    json_t *s = state(a);
    if (!s || json_equal(r->state, s)) {
        json_decref(s);
        return;
    }
    json_decref(r->state);
    r->state = s;
    if (!transmit(a, json_pack("{s:s,s:O}", "type", "state", "state", s), NULL))
        fail(a, "Plugin unavailable");
}

// Permission decisions belong to Pear. The PluginKit shims and even the
// entire message envelope can be forged by the plugin.
static void action(struct app *a, json_t *msg, int64_t now) {
    struct cider_view *v = &a->cider->view;
    struct cider_runtime *r = a->cider->live;
    const char *name = text(msg, "action"), *value = text(msg, "value");
    json_t *arg = json_object_get(msg, "value");
    if (!v->ready) return;
    if (!strcmp(name, "panel")) {
        // Native commands and GTK input each allow one request. A forged
        // frame event cannot mint a user activation or choose a device.
        if (now > r->allow_panel || now < r->next_panel || r->request) return;
        if (!strcmp(value, "studio"))
            r->request = CIDER_REQUEST_STUDIO;
        else if (!strcmp(value, "airplay"))
            r->request = CIDER_REQUEST_AIRPLAY;
        else if (v->playback && !strcmp(value, "mini"))
            r->request = CIDER_REQUEST_MINI;
        else
            return;
        r->allow_panel = 0;
        r->next_panel = now + 2000;
        return;
    }
    if (!strcmp(name, "copy")) {
        if (!*v->copy && cider_valid_text(value, sizeof v->copy)) {
            COPY(v->copy, value);
            r->changed = true;
            status(a, "Review requested clipboard text in Cider plugins");
        }
        return;
    }
    if (!v->playback || now < r->next_action) return;
    r->next_action = now + 150;
    if (!arg || json_is_null(arg)) {
        if (!strcmp(name, "play") && !a->playing && !a->pending && a->have_song)
            player_action(a, PLAY, 0);
        else if (!strcmp(name, "pause") && a->playing)
            player_action(a, PLAY, 0);
        else if (!strcmp(name, "toggle") && a->have_song)
            player_action(a, PLAY, 0);
        else if (!strcmp(name, "stop"))
            player_action(a, STOP, 0);
        else if (!strcmp(name, "previous"))
            player_action(a, PREV, 0);
        else if (!strcmp(name, "next"))
            player_action(a, NEXT, 0);
    } else if (!strcmp(name, "shuffle") && json_is_boolean(arg) && a->shuffle != json_is_true(arg)) {
        player_action(a, SHUFFLE, 0);
    } else if (!strcmp(name, "repeat")) {
        enum repeat_mode mode;
        if (!strcmp(value, "all"))
            mode = REPEAT_ALL;
        else if (!strcmp(value, "one"))
            mode = REPEAT_ONE;
        else if (!strcmp(value, "none"))
            mode = REPEAT_OFF;
        else
            return;
        for (int i = 0; i < 2 && a->repeat != mode; i++)
            player_action(a, REPEAT, 0);
    } else if (json_is_number(arg)) {
        double n = json_number_value(arg);
        if (!strcmp(name, "seek") && n >= 0 && n <= a->duration && a->duration > 0)
            player_action(a, SEEK, n / a->duration);
        else if (!strcmp(name, "volume") && n >= 0 && n <= a->volume && n <= 1)
            player_action(a, VOLUME, n);
        else if (!strcmp(name, "speed")) {
            for (size_t i = 0; i < LEN(playback_rates); i++)
                if (playback_rates[i] == n) {
                    a->speed = n;
                    local_control(a, "speed", n);
                    firefox_control(a->ff, "speed", n);
                    a->dirty = true;
                }
        }
    } else if (v->queue && (!strcmp(name, "queued") || !strcmp(name, "song")) && same_queue(a)) {
        // Never open arbitrary URLs, paths or unshared library identifiers.
        for (unsigned i = 0; i < r->total; i++) {
            const struct keyed *slot = r->queue + i;
            if (strcmp(value, !strcmp(name, "queued") ? slot->key : slot->id)) continue;
            enum page old = a->page;
            a->page = QUEUE;
            player_select(a, slot->row);
            a->page = old;
            break;
        }
    }
}
static bool receive(struct app *a, json_t *msg, int64_t now) {
    struct cider_runtime *r = a->cider->live;
    struct cider_view *v = &a->cider->view;
    const char *type = text(msg, "type");
    if (!*type || !strcmp(type, "error")) return false;
    if (!strcmp(type, "spectrum")) {
        r->meter = v->spectrum && json_is_true(json_object_get(msg, "value"));
        if (!r->meter) r->had_signal = false;
        return true;
    }
    if (!strcmp(type, "ready")) {
        json_t *commands = json_object_get(msg, "commands");
        if (!json_is_array(commands) || json_array_size(commands) > LEN(v->labels)) return false;
        int n = (int)json_array_size(commands);
        bool changed = !v->ready || n != v->count;
        for (int i = 0; i < n; i++) {
            const char *label = text(json_array_get(commands, i), "label");
            if (!cider_valid_text(label, sizeof v->labels[i])) return false;
            if (strcmp(v->labels[i], label)) {
                COPY(v->labels[i], label);
                changed = true;
            }
        }
        v->count = n;
        v->ready = true;
        if (changed) {
            r->changed = true;
            status(a, "Cider plugin ready");
        }
    } else if (!strcmp(type, "config")) {
        json_t *cfg = json_object_get(msg, "value");
        size_t bytes = json_is_object(cfg) ? json_dumpb(cfg, NULL, 0, JSON_COMPACT) : 0;
        if (bytes && bytes <= 32768) {
            json_decref(a->cider->config);
            a->cider->config = json_incref(cfg);
        }
    } else if (!strcmp(type, "action"))
        action(a, msg, now);
    else if (!strcmp(type, "show") && v->ready && now <= r->allow_show) {
        r->allow_show = 0;
        return transmit(a, NULL, "show");
    } else if (!strcmp(type, "window") && v->ready) {
        const char *command = text(msg, "action");
        if (!strcmp(command, "hide") || !strcmp(command, "minimize") || !strcmp(command, "maximize"))
            return transmit(a, NULL, command);
    } else if (!strcmp(type, "toast") && now >= r->notice) {
        const char *s = text(msg, "text");
        if (cider_valid_text(s, sizeof a->status - 10)) {
            snprintf(a->status, sizeof a->status, "Plugin · %s", s);
            a->dirty = true;
            r->notice = now + 3000;
        }
    } else if (!strcmp(type, "catalog")) {
        json_t *key = json_object_get(msg, "key");
        if (json_is_integer(key))
            return transmit(a, json_pack("{s:s,s:O}", "type", "catalog", "key", key), NULL);
    }
    return true;
}
static bool incoming(struct app *a, const char *data, size_t n) {
    struct cider_runtime *r = a->cider->live;
    if (!data) return false;
    const int64_t now = ms();
    if (now >= r->period) {
        r->messages = 0;
        r->period = now + 1000;
    }
    while (n--) {
        char c = *data++;
        if (c != '\n') {
            if (!c || r->received == sizeof r->input) return false;
            r->input[r->received++] = c;
            continue;
        }
        if (++r->messages > 100) return false;
        if (r->received == 4 && !memcmp(r->input, "pong", 4))
            r->last_pong = now;
        else if (r->received == 7 && !memcmp(r->input, "gesture", 7))
            r->allow_panel = now + 1500;
        else {
            json_t *m = json_loadb(r->input, r->received, JSON_REJECT_DUPLICATES, NULL);
            bool ok = json_is_object(m) && receive(a, m, now);
            json_decref(m);
            if (!ok) return false;
        }
        r->received = 0;
    }
    return true;
}
bool cider_live_event(struct app *a, uint64_t tag, int result, bool more) {
    if (!a->cider || !a->cider->live) return false;
    struct cider_runtime *r = a->cider->live;
    if (tag == CHILD) return fail(a, "Plugin worker closed. Check WebKitGTK, Wayland and bubblewrap.");
    if (tag == DEADLINE) {
        int64_t now = ms();
        if (now - r->last_pong > 18000 || (!a->cider->view.ready && now - r->started > 20000) ||
            !transmit(a, json_pack("{s:s}", "type", "ping"), NULL) ||
            !ring_timeout(a->ring, 3000, DEADLINE, false))
            return fail(a, "Plugin timed out");
    } else if (tag == SENT) {
        if (!r->sending || !r->count || result < 1 ||
            (size_t)result > strnlen(r->pending[0] + r->sent, 4096))
            return fail(a, "Plugin worker disconnected");
        r->sent += (size_t)result;
        r->sending = false;
        if (!r->pending[0][r->sent]) {
            free(r->pending[0]);
            --r->count;
            memmove(r->pending, r->pending + 1, r->count * sizeof r->pending[0]);
            r->sent = 0;
        }
        if (!flush(a)) return fail(a, "Plugin connection unavailable");
    } else if (tag == CHANNEL) {
        if (result > 0) {
            if (!incoming(a, ring_data(a->ring), (size_t)result))
                return fail(a, "Plugin failed or used an unsupported message");
        } else if (result != -ENOBUFS)
            return fail(a, "Plugin worker disconnected");
        if (!more && !ring_recv(a->ring, r->fd, CHANNEL))
            return fail(a, "Plugin connection unavailable");
    }
    bool changed = r->changed;
    r->changed = false;
    return changed;
}
