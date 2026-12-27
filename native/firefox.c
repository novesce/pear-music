// SPDX-License-Identifier: GPL-3.0-only
// Only Apple requests and the optional early start can launch Gecko. Never discover running
// browser ports or read sign-in fields. Keep transport and navigation
// ordered. Independent GETs and one verified heart can overlap playback.
#include "firefox.h"
#include "collection_route.h"
#include "app.h"
#include "level.h"
#include "output.h"
#include "spicy_lyrics.h"
#include "lyric_language.h"
#include "sys.h"
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/sched.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern const char js_MusicKit[], js_Session[], js_SongInfo[], js_Favorite[], js_Transport[], js_HiddenMedia[], js_Spatial[];
extern const char js_Loudness[];
extern const char js_Pages[];

enum { MAX_READS = 8, STARTUP_MS = 60000 };
enum tag { CHILD = 1000, LOG, IO, CLOCK, PREFS, HEART_CLOCK, REORDER_CLOCK, READ_CLOCK,
           LAST_TAG = READ_CLOCK + MAX_READS };
enum step {
    IDLE,
    OPENING,
    CONNECTING,
    SESSION,
    TREE,
    VIEWPORT,
    GUARD,
    SPATIAL,
    LOUDNESS,
    SUBSCRIBE,
    HOME,
    KIT,
    TRANSPORT,
    OBSERVE,
    MEDIA,
    STATUS,
    ACTION,
    CANCEL,
    REQUEST,
    HEART,
    STANDBY,
    CLOSING
};
enum request { NONE, SONGS, SAVE, PLAYLIST, APPEND, PLAYLIST_RENAME, PLAYLIST_REMOVE, PLAYLIST_REORDER, FORMATS, LYRICS, EDITORIAL, SONG_INFO, PAGE };
static bool background_read(enum request kind) {
    return kind == SONGS || kind == FORMATS || kind == LYRICS || kind == EDITORIAL || kind == SONG_INFO || kind == PAGE;
}
struct ff_read {
    enum request kind;
    int seq; // Zero until the complete WebSocket frame has left the writer.
    unsigned offset;
    char route[240], id[21];
    void (*done)(void *, json_t *);
    void *opaque;
};
enum { PLAYLIST_BLOCK = 100 };
struct playlist_reorder {
    json_t *body; // Immutable JSON string, released once the frame owns a copy.
    char id[130];
    int seq;
    unsigned timeout;
};
struct playlist_batch {
    char (*ids)[21];
    unsigned count, confirmed;
    bool creating;
};
struct firefox {
    struct area storage;
    struct ring *ring;
    struct ff_state state;
    char data[PATH_MAX], profile_path[PATH_MAX], market[3], context[128], song[96];
    bool windowed, video, login, verified, changed_store, station, audio, end, preview, blocked, keyed;
    bool watching, timer, busy, restarting, guest, fresh, submitted, oneshot;
    bool warming, quick, no_spatial, motion_covers;
    bool signals, wake, cancelling;
    bool fast_poll, forget_pages, login_complete, login_dialog;
    enum ff_account confirmed; // Last definitive profile verdict across child restarts.
    unsigned fast_count;
    char observer[128];
    int heart_seq;
    bool draining;
    struct ff_read reads[MAX_READS], *reading;
    char heart_id[21];
    bool heart_recheck, heart_artist;
    int heart_wanted; // -1 reads the flag, 0 removes, 1 adds, -2 suggest less, -3 clear rating
    char region[3];
    int64_t store_by;
    unsigned serial, sent_serial, offset;
    double volume, seek, duration, position, speed, sampled;
    double media_sent_ms, sampled_wall_ms;
    char route[240], body[8000];
    struct playlist_batch batch;
    struct playlist_reorder reorder;
    char rename_to[121];
    struct playlist_change changed_playlist;
    int64_t deadline, guest_since, button_since, play_by;
    enum step step;
    enum request request;
    char favorite[21], action[12];

    pid_t child;
    int log, pidfd, runtime;
    char line[1024];
    size_t used, preparing;
    CURL *ws;
    CURLM *multi;
    curl_socket_t fd;
    int interest;
    int seq;
    size_t received, sent, len;
    char *large_tx;
    char tx[65536], rx[1024 * 1024];
};

static int64_t millis(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * INT64_C(1000) + t.tv_nsec / 1000000;
}

static const char *text(json_t *o, const char *key) {
    const char *s = json_string_value(json_object_get(o, key));
    return s ? s : "";
}
static bool yes(json_t *o, const char *key) { return json_is_true(json_object_get(o, key)); }
static bool numeric(const char *id) {
    return id && id[0] >= '1' && id[0] <= '9' && strlen(id) <= 20 && id[strspn(id, "0123456789")] == 0;
}
static bool station_id(const char *id) {
    if (!id || strncmp(id, "ra.", 3)) return false;
    const char *s = id + 3;
    if (numeric(s)) return true;
    if ((s[0] == 'q' || s[0] == 'u') && s[1] == '-') {
        const char *p = s + 2;
        size_t n = strspn(p, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-");
        return n >= 4 && n <= 88 && p[n] == 0;
    }
    return false;
}
static bool country(const char *s) {
    return s && strlen(s) == 2 && strspn(s, "abcdefghijklmnopqrstuvwxyz") == 2;
}
static void message(struct firefox *f, const char *s) {
    if (f->warming) return;
    snprintf(f->state.message, sizeof f->state.message, "%s", s);
}
static bool heart_waiting(const struct firefox *f) { return f->heart_id[0] && !f->heart_seq; }
// Keep one immutable target from the click until Apple reads it back. A
// timeout, navigation or tab failure must never replay a potential write.
static void heart_done(struct firefox *f, json_t *value) {
    if (!f->heart_id[0]) return;
    if (f->heart_seq) ring_unwatch(f->ring, HEART_CLOCK);
    f->heart_seq = 0;
    struct ff_state *s = &f->state;
    s->favorite_result++;
    int status = (int)json_integer_value(json_object_get(value, "status"));
    bool on = yes(value, "on");
    json_t *rval = json_object_get(value, "rating");
    int rating = json_is_integer(rval) ? (int)json_integer_value(rval) : (on ? 1 : 0);
    bool match = f->heart_wanted == -1 ||
                 (f->heart_wanted == -2 && rating == -1 && !on) ||
                 (f->heart_wanted == -3 && rating == 0 && !on) ||
                 (f->heart_wanted >= 0 && on == (bool)f->heart_wanted);
    if (yes(value, "ok") && !strcmp(text(value, "id"), f->heart_id) &&
        json_is_boolean(json_object_get(value, "on")) && match) {
        strcpy(s->favorite_id, f->heart_id);
        s->favorite_on = on;
        s->favorite_artist = f->heart_artist;
        s->favorite_rating = rating;
        s->favorite_neutral = f->heart_wanted == -1 && yes(value, "neutral");
        s->favorite_seq++;
        if (f->heart_wanted == -2)
            message(f, "Marked Suggest Less on Apple Music");
        else if (f->heart_wanted == -3)
            message(f, "Cleared Apple Music rating");
        else if (f->heart_wanted >= 0)
            message(f, on ? "Saved to Apple favorites" : "Removed from Apple favorites");
    } else if (status == 401 || status == 403)
        message(f, "Sign in to Apple Music again to update favorites.");
    else if (status == 404)
        message(f, "This song isn't available in your Apple Music region.");
    else if (status == 429)
        message(f, "Apple Music is busy. Try again later.");
    else
        message(f, f->heart_artist ? "Apple Music couldn't confirm the artist favorite." :
                                     "Apple Music couldn't confirm the favorite. Check Favorite Songs.");
    f->heart_id[0] = 0;
}
static struct ff_read *read_by_id(struct firefox *f, json_int_t id) {
    if (id > 0)
        for (unsigned i = 0; i < MAX_READS; i++)
            if (f->reads[i].seq == id) return f->reads + i;
    return NULL;
}
static bool has_reads(const struct firefox *f) {
    for (unsigned i = 0; i < MAX_READS; i++)
        if (f->reads[i].kind) return true;
    return false;
}

// Only the writer owns route/favorite. Each GET retains its own immutable
// arguments while Gecko starts, another command sends, or playback loads.
static void stage_read(struct firefox *f) {
    if (f->request != NONE || f->draining) return;
    for (unsigned i = 0; i < MAX_READS; i++) {
        struct ff_read *r = f->reads + i;
        if (!r->kind || r->seq) continue;
        f->reading = r;
        f->request = r->kind;
        f->offset = r->offset;
        strcpy(f->route, r->route);
        strcpy(f->favorite, r->id);
        break;
    }
}
static void finish_read(struct firefox *f, struct ff_read *r, json_t *page) {
    if (r->seq) ring_unwatch(f->ring, READ_CLOCK + (r - f->reads));
    void (*done)(void *, json_t *) = r->done;
    void *arg = r->opaque;
    *r = (struct ff_read){0}; // Pagination can reuse this slot from the callback.
    if (done) done(arg, page);
}
static void cancel_reads(struct firefox *f, bool all) {
    f->draining = true;
    if (all && f->reading) {
        f->request = NONE;
        f->reading = NULL;
    }
    for (unsigned i = 0; i < MAX_READS; i++)
        if (f->reads[i].seq || (all && f->reads[i].kind)) finish_read(f, f->reads + i, NULL);
    f->draining = false;
}
static bool playlist_chunk(struct firefox *f, const char *name);
static bool valid_private_playlist_id(const char *id);

bool firefox_take_playlist(struct firefox *f, struct playlist_change *change) {
    if (!f || !f->changed_playlist.id[0]) return false;
    *change = f->changed_playlist;
    f->changed_playlist = (struct playlist_change){0};
    return true;
}

// A mismatch before the PUT means the displayed order is stale. A lost
// response after dispatch is ambiguous. Refresh in both cases, never retry.
static void reorder_done(struct firefox *f, json_t *value) {
    struct playlist_reorder *r = &f->reorder;
    if (r->seq) ring_unwatch(f->ring, REORDER_CLOCK);
    if (r->seq || f->submitted) {
        json_t *page = json_object_get(value, "data");
        if (yes(value, "ok") && json_is_object(page) && !json_object_size(page))
            message(f, "Apple playlist order updated");
        else if (json_integer_value(json_object_get(value, "status")) == 409)
            message(f, "Playlist changed. Refresh and try again.");
        else
            message(f, "Edit unconfirmed. Check the playlist before retrying.");
        COPY(f->changed_playlist.id, r->id);
        f->changed_playlist.name[0] = 0;
    }
    json_decref(r->body);
    *r = (struct playlist_reorder){0};
}

// Only a confirmed response advances the cursor. Never restart a write after
// a lost response, even if the browser reconnects with the same account.
static bool playlist_next(struct firefox *f, json_t *page) {
    struct playlist_batch *b = &f->batch;
    if (!b->ids || !json_is_object(page)) return false;
    if (f->request == PLAYLIST) {
        json_t *rows = json_object_get(page, "data"), *item = json_array_get(rows, 0);
        json_t *id = json_object_get(item, "id");
        const char *p = json_string_value(id);
        if (json_array_size(rows) != 1 || json_object_get(page, "next") ||
            strcmp(text(item, "type"), "library-playlists") ||
            !valid_private_playlist_id(p) || json_string_length(id) != strlen(p)) return false;
        COPY(f->route, p);
    } else if (f->request != APPEND || json_object_size(page)) return false;
    unsigned remaining = b->count - b->confirmed;
    b->confirmed += remaining < PLAYLIST_BLOCK ? remaining : PLAYLIST_BLOCK;
    if (b->confirmed == b->count || !playlist_chunk(f, NULL)) return false;
    f->request = APPEND;
    f->submitted = false;
    return true;
}

static void complete(struct firefox *f, json_t *page) {
    struct playlist_batch *b = &f->batch;
    bool changed = false;
    if (b->ids) {
        changed = b->confirmed > 0;
        if (b->confirmed == b->count)
            message(f, b->creating ? "Private Apple playlist created" : "Songs added to Apple playlist");
        else if (changed || f->submitted)
            snprintf(f->state.message, sizeof f->state.message,
                     "%u of %u tracks confirmed. Check the playlist before retrying.", b->confirmed, b->count);
        free(b->ids);
        *b = (struct playlist_batch){0};
    } else if (f->request == PLAYLIST_REORDER) {
        reorder_done(f, NULL);
    } else if (f->request == PLAYLIST_RENAME || f->request == PLAYLIST_REMOVE) {
        changed = json_is_object(page) && !json_object_size(page);
        if (changed)
            message(f, f->request == PLAYLIST_RENAME ? "Apple playlist renamed" : "Track removed from Apple playlist");
        else if (f->submitted) message(f, "Edit unconfirmed. Check the playlist before retrying.");
    }
    if (changed) {
        COPY(f->changed_playlist.id, f->route);
        COPY(f->changed_playlist.name, f->request == PLAYLIST_RENAME ? f->rename_to : "");
    }
    struct ff_read *r = f->reading;
    f->reading = NULL;
    f->request = NONE;
    f->submitted = false;
    if (r) finish_read(f, r, page);
    stage_read(f);
}

static bool timeout_ms(struct firefox *f, unsigned ms) {
    if (f->timer) ring_unwatch(f->ring, CLOCK);
    f->timer = ring_timeout(f->ring, ms, CLOCK, false);
    return f->timer;
}
static bool watch_io(struct firefox *f, int mask) {
    if (f->watching) ring_unwatch(f->ring, IO);
    bool persistent = mask == POLLIN && f->step != CONNECTING && !f->oneshot;
    f->watching = ring_watch(f->ring, f->fd, (unsigned)mask, IO, persistent);
    return f->watching;
}

static void release_ws(struct firefox *f) {
    f->state.authorized = false;
    if (f->reorder.seq) reorder_done(f, NULL);
    if (f->batch.confirmed || f->submitted) complete(f, NULL);
    if (f->heart_seq || f->step == HEART) heart_done(f, NULL);
    cancel_reads(f, false);
    f->signals = f->wake = f->cancelling = false;
    f->observer[0] = 0;
    if (f->watching) ring_unwatch(f->ring, IO);
    if (f->timer) ring_unwatch(f->ring, CLOCK);
    f->timer = f->watching = false;
    if (f->multi && f->ws) curl_multi_remove_handle(f->multi, f->ws);
    if (f->ws) curl_easy_cleanup(f->ws);
    if (f->multi) curl_multi_cleanup(f->multi);
    f->ws = NULL;
    f->multi = NULL;
    f->verified = f->busy = false;
    free(f->large_tx);
    f->large_tx = NULL;
    f->received = f->sent = f->len = 0;
    f->fd = -1;
}

static void child_signal(struct firefox *f, int sig) {
    if (f->pidfd >= 0)
        pear_syscall6(SYS_pidfd_send_signal, f->pidfd, sig, 0, 0, 0, 0);
    else if (f->child > 0)
        kill(f->child, sig); // An unreaped direct child still owns its pid.
}

static void drop(struct firefox *f, int fd) {
    if (fd >= 0 && !ring_close_fd(f->ring, fd)) close(fd);
}
static void reap(struct firefox *f) {
    // Firefox can relaunch itself and leave a process holding the profile.
    // The unreaped child still owns the ID of its private process group.
    kill(-f->child, SIGKILL);
    if (!ring_reap(f->ring, f->child))
        while (waitpid(f->child, NULL, 0) < 0 && errno == EINTR) {
        }
}

static void finish_child(struct firefox *f) {
    release_ws(f);
    ring_unwatch(f->ring, CHILD);
    ring_unwatch(f->ring, LOG);
    drop(f, f->log);
    drop(f, f->pidfd);
    if (f->runtime >= 0) close(f->runtime);
    f->runtime = f->pidfd = f->log = -1;
    f->child = 0;
    f->fresh = false;
    f->step = IDLE;
    f->used = 0;
}

static void retire(struct firefox *f) {
    // Ask the verified owner to flush the profile before releasing it.
    if (f->verified && f->sent == f->len) {
        static const char bye[] = "{\"id\":0,\"method\":\"browser.close\",\"params\":{}}";
        size_t sent = 0;
        if (curl_ws_send(f->ws, bye, sizeof bye - 1, &sent, 0, CURLWS_TEXT) != CURLE_OK ||
            sent != sizeof bye - 1)
            child_signal(f, SIGTERM);
    } else
        child_signal(f, SIGTERM);
    release_ws(f);
    f->step = CLOSING;
    if (!timeout_ms(f, 3000)) child_signal(f, SIGKILL);
}

static void fail(struct firefox *f, const char *why) {
    heart_done(f, NULL);
    f->restarting = f->login = f->login_dialog = false;
    enum ff_account account = f->state.account;
    if (account == FF_SIGNING_IN || account == FF_CHECKING) account = f->confirmed;
    f->state = (struct ff_state){.account = account,
                                 .favorite_seq = f->state.favorite_seq,
                                 .favorite_result = f->state.favorite_result};
    f->song[0] = f->action[0] = 0;
    message(f, why);
    f->warming = false;
    if (f->child && f->step != CLOSING) retire(f);
    cancel_reads(f, true);
    complete(f, NULL);
}

static bool private_directory(const char *dir) {
    struct stat s;
    return !lstat(dir, &s) && S_ISDIR(s.st_mode) && s.st_uid == getuid() && !(s.st_mode & 0022);
}

static bool browser_home(const char *profile, char path[PATH_MAX]) {
    return snprintf(path, PATH_MAX, "%s/.browser", profile) < PATH_MAX &&
           (!mkdir(path, 0700) || errno == EEXIST) && private_directory(path);
}

static bool browser_environment(const char *home) {
    // Restart variables can take precedence over --profile. Start every
    // child with fresh Firefox state and a private home, including on hosts
    // where Gecko still stores app-wide files in ~/.mozilla.
    static const char *const inherited[] = {
        "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME",
        "XRE_PROFILE_PATH", "XRE_PROFILE_LOCAL_PATH", "XRE_RESTART_TO_PROFILE_MANAGER",
        "XRE_START_OFFLINE", "XRE_BINARY_PATH", "XUL_APP_FILE", "MOZ_APP_RESTART",
        "MOZ_SAFE_MODE_RESTART", "MOZ_LAUNCHED_CHILD", "MOZ_HEADLESS"};
    for (size_t i = 0; i < LEN(inherited); i++)
        if (unsetenv(inherited[i])) return false;
    // Firefox's own recovery restart can drop the BiDi command line.
    return !setenv("HOME", home, 1) && !setenv("MOZ_APP_REMOTINGNAME", "pear-music-browser", 1) &&
           !setenv("MOZ_NEW_INSTANCE", "1", 1) && !setenv("MOZ_DISABLE_AUTO_SAFE_MODE", "1", 1) &&
           !setenv("MOZ_CRASHREPORTER_DISABLE", "1", 1) && !setenv("MOZ_DISABLE_GFX_SANITY_TEST", "1", 1);
}

static bool legacy_or_pear_user_js(const char *path) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT;
    struct stat s;
    char buf[64] = {0};
    ssize_t n = 0;
    bool ok = !fstat(fd, &s) && S_ISREG(s.st_mode) && s.st_uid == getuid() && !(s.st_mode & 0022);
    if (ok && s.st_size > 0 && s.st_size < 4096) n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (!ok || n <= 0) return false;
    // Upgrade legacy Pear v1 user.js or older pear-gecko-profile versions, never user-edited files.
    if (!strncmp(buf, "// pear-gecko-profile v3\n", 25)) return false;
    if (!strncmp(buf, "// pear-gecko-profile v", 23)) return true;
    return s.st_size < 650 && !strncmp(buf, "user_pref(\"browser.shell.checkDefaultBrowser\", false);\n", 55);
}

static bool write_user_js_sync(const char *init, const char *prefs, size_t len) {
    char tmp[PATH_MAX];
    if (snprintf(tmp, sizeof tmp, "%s.tmp.%ld", init, (long)getpid()) >= PATH_MAX) return false;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    size_t done = 0;
    while (done < len) {
        ssize_t w = write(fd, prefs + done, len - done);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            close(fd);
            unlink(tmp);
            return false;
        }
        done += (size_t)w;
    }
    close(fd);
    if (rename(tmp, init)) {
        unlink(tmp);
        return false;
    }
    return true;
}

static bool choose_profile(const struct firefox *f, char exe[PATH_MAX], char path[PATH_MAX]) {
    bool nightly = true;
    const char *override = getenv("PEAR_FIREFOX");
    if (override && *override) {
        if (*override != '/' || strlen(override) >= PATH_MAX) return false;
        strcpy(exe, override);
        nightly = strstr(override, "nightly") != NULL || strstr(override, "/gecko/") != NULL;
    } else {
        if (snprintf(exe, PATH_MAX, "%s/gecko/current/firefox", f->data) >= PATH_MAX) return false;
#if !defined(__x86_64__)
        // The private Nightly installer currently targets Linux x86-64.
        if (access(exe, X_OK)) {
            if (!access("/usr/bin/firefox-nightly", X_OK))
                strcpy(exe, "/usr/bin/firefox-nightly");
            else if (!access("/opt/firefox-nightly/firefox", X_OK))
                strcpy(exe, "/opt/firefox-nightly/firefox");
            else {
                nightly = false;
                strcpy(exe,
                       access("/usr/bin/firefox", X_OK) ? "/usr/bin/firefox-esr" : "/usr/bin/firefox");
            }
        }
#endif
    }
    struct stat st;
    if (access(exe, X_OK) || stat(exe, &st) || !S_ISREG(st.st_mode) ||
        snprintf(path, PATH_MAX, "%s/%s", f->data, nightly ? "firefox-nightly" : "firefox") >= PATH_MAX)
        return false;
    return true;
}
bool firefox_profile(const struct firefox *f, char *path) {
    char exe[PATH_MAX];
    return f && choose_profile(f, exe, path);
}
bool firefox_forget_pages(struct firefox *f) {
    if (!f || !f->forget_pages) return false;
    f->forget_pages = false;
    return true;
}
bool firefox_take_login(struct firefox *f) {
    if (!f || !f->login_complete) return false;
    f->login_complete = false;
    return true;
}
static bool profile(struct firefox *f, char exe[PATH_MAX], char path[PATH_MAX]) {
    if ((!f->warming && mkdir(f->data, 0700) && errno != EEXIST) || !private_directory(f->data))
        return false;
    if (!choose_profile(f, exe, path)) return false;
    static const char prefs[] =
        "// pear-gecko-profile v3\n"
        "user_pref(\"browser.shell.checkDefaultBrowser\", false);\n"
        "user_pref(\"browser.startup.page\", 0);\n"
        "user_pref(\"browser.aboutwelcome.enabled\", false);\n"
        "user_pref(\"browser.startup.homepage_override.mstone\", \"ignore\");\n"
        "user_pref(\"browser.newtabpage.enabled\", false);\n"
        "user_pref(\"browser.tabs.warnOnClose\", false);\n"
        "user_pref(\"media.hardwaremediakeys.enabled\", false);\n"
        "user_pref(\"media.eme.enabled\", true);\n"
        "user_pref(\"dom.ipc.processPrelaunch.enabled\", false);\n"
        "user_pref(\"dom.ipc.processCount\", 1);\n"
        "user_pref(\"dom.ipc.processCount.webIsolated\", 1);\n"
        "user_pref(\"dom.ipc.keepProcessesAlive.web\", 0);\n"
        "user_pref(\"dom.ipc.forkserver.enable\", false);\n"
        "user_pref(\"extensions.webextensions.remote\", false);\n"
        "user_pref(\"gfx.webrender.software\", true);\n"
        "user_pref(\"layers.acceleration.disabled\", true);\n"
        "user_pref(\"webgl.disabled\", true);\n"
        "user_pref(\"media.hardware-video-decoding.enabled\", false);\n"
        "user_pref(\"media.ffmpeg.vaapi.enabled\", false);\n"
        "user_pref(\"ui.prefersReducedMotion\", 1);\n"
        "user_pref(\"image.animation_mode\", \"none\");\n"
        "user_pref(\"accessibility.force_disabled\", 1);\n"
        "user_pref(\"browser.sessionhistory.max_total_viewers\", 0);\n"
        "user_pref(\"browser.sessionstore.resume_from_crash\", false);\n"
        "user_pref(\"browser.sessionstore.interval\", 3600000);\n"
        "user_pref(\"browser.cache.disk.enable\", false);\n"
        "user_pref(\"browser.cache.memory.capacity\", 4096);\n"
        "user_pref(\"places.history.enabled\", false);\n"
        "user_pref(\"browser.safebrowsing.malware.enabled\", false);\n"
        "user_pref(\"browser.safebrowsing.phishing.enabled\", false);\n"
        "user_pref(\"browser.safebrowsing.downloads.enabled\", false);\n"
        "user_pref(\"datareporting.healthreport.uploadEnabled\", false);\n"
        "user_pref(\"toolkit.telemetry.enabled\", false);\n"
        "user_pref(\"toolkit.telemetry.unified\", false);\n"
        "user_pref(\"app.normandy.enabled\", false);\n"
        "user_pref(\"app.shield.optoutstudies.enabled\", false);\n"
        "user_pref(\"extensions.Pocket.enabled\", false);\n"
        "user_pref(\"identity.fxaccounts.enabled\", false);\n"
        "user_pref(\"app.update.enabled\", false);\n"
        "user_pref(\"app.update.auto\", false);\n"
        "user_pref(\"network.prefetch-next\", false);\n"
        "user_pref(\"network.dns.disablePrefetch\", true);\n"
        "user_pref(\"network.predictor.enabled\", false);\n"
        "user_pref(\"network.captive-portal-service.enabled\", false);\n"
        "user_pref(\"network.connectivity-service.enabled\", false);\n"
        "user_pref(\"network.http.http3.enable\", true);\n"
        "user_pref(\"network.http.http3.enable_0rtt\", true);\n"
        "user_pref(\"security.tls.enable_0rtt_data\", true);\n"
        "user_pref(\"network.tcp.tcp_fastopen_enable\", true);\n"
        "user_pref(\"network.http.keep-alive.timeout\", 180);\n"
        "user_pref(\"network.http.max-persistent-connections-per-server\", 8);\n"
        "user_pref(\"network.dnsCacheExpiration\", 300);\n"
        "user_pref(\"network.dnsCacheEntries\", 256);\n"
        "user_pref(\"media.peerconnection.enabled\", false);\n"
        "user_pref(\"media.webspeech.synth.enabled\", false);\n"
        "user_pref(\"media.webspeech.recognition.enable\", false);\n"
        "user_pref(\"dom.push.enabled\", false);\n"
        "user_pref(\"dom.webnotifications.enabled\", false);\n"
        "user_pref(\"layout.spellcheckDefault\", 0);\n"
        "user_pref(\"pdfjs.disabled\", true);\n"
        "user_pref(\"reader.parse-on-load.enabled\", false);\n"
        "user_pref(\"javascript.options.mem.high_water_mark\", 32);\n";
    char init[PATH_MAX];
    if (snprintf(init, sizeof init, "%s/user.js", path) >= PATH_MAX) return false;
    if (f->warming) {
        if (!private_directory(path)) return false;
        if (legacy_or_pear_user_js(init)) write_user_js_sync(init, prefs, sizeof prefs - 1);
        return true;
    }
    if (mkdir(path, 0700)) {
        if (errno != EEXIST || !private_directory(path)) return false;
        if (legacy_or_pear_user_js(init)) write_user_js_sync(init, prefs, sizeof prefs - 1);
        return true;
    }
    if (!ring_create_file(f->ring, init, prefs, sizeof prefs - 1, PREFS)) return false;
    f->preparing = sizeof prefs - 1;
    return true;
}

static bool spawn(struct firefox *f) {
    char exe[PATH_MAX], path[PATH_MAX], home[PATH_MAX];
    int p[2];
    f->state.pending = !f->warming;
    f->state.authorized = false;
    f->state.account = f->login ? FF_SIGNING_IN : FF_CHECKING;
    message(f, f->login ? "Opening Apple sign-in" : "Starting the Apple Music player…");
    if (f->preparing) return true;
    if (!profile(f, exe, path)) return false;
    if (f->preparing) return true;
    if (!realpath(path, f->profile_path) || !browser_home(f->profile_path, home)) return false;
    strcpy(path, f->profile_path);
    if (!f->login && *f->region) strcpy(f->market, f->region);
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, p)) return false;
    // Pin the release behind "current" until this child exits. A later
    // update may change the symlink but must not prune a playing browser.
    const char *override = getenv("PEAR_FIREFOX");
    if ((!override || !*override) && !strncmp(exe, f->data, strlen(f->data))) {
        char resolved[PATH_MAX];
        if (!realpath(exe, resolved) || (f->runtime = open(resolved, O_RDONLY | O_CLOEXEC)) < 0 ||
            flock(f->runtime, LOCK_SH | LOCK_NB)) {
            if (f->runtime >= 0) close(f->runtime);
            f->runtime = -1;
            close(p[0]);
            close(p[1]);
            return false;
        }
        strcpy(exe, resolved);
    }
    struct clone_args options = {
        .flags = CLONE_PIDFD, .pidfd = (uintptr_t)&f->pidfd, .exit_signal = SIGCHLD};
    struct ring *ring = f->ring;
    bool login = f->windowed;
    pid_t parent = getpid();
    long child = pear_syscall6(SYS_clone3, (long)&options, sizeof options, 0, 0, 0, 0);
    if (!child) {
        sigset_t empty;
        sigemptyset(&empty);
        if (setpgid(0, 0) || sigprocmask(SIG_SETMASK, &empty, NULL) ||
            prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0) ||
            getppid() != parent || chdir("/") || dup2(p[1], 2) < 0 || dup2(p[1], 1) < 0)
            _exit(125);
        ring_pin_worker(ring);
        if (pear_syscall6(SYS_close_range, 3, UINT_MAX, 0, 0, 0, 0) < 0) _exit(125);
        char *argv[] = {
            exe, "--no-remote", "--new-instance", "--profile", path, "--remote-debugging-port",
            "0", "--headless",  "about:blank",    NULL};
        if (!browser_environment(home)) _exit(125);
        if (login) {
            argv[7] = "about:blank";
            argv[8] = NULL;
        } else if (setenv("MOZ_HEADLESS_WIDTH", "1", 1) || setenv("MOZ_HEADLESS_HEIGHT", "1", 1) ||
                   setenv("MOZ_WEBRENDER", "0", 1)) {
            _exit(125);
        }
        // Private musl driver overrides must not follow a glibc Firefox.
        if (getenv("PEAR_PRIVATE_ICD")) {
            unsetenv("VK_DRIVER_FILES");
            unsetenv("VK_LOADER_LAYERS_DISABLE");
            unsetenv("PEAR_PRIVATE_ICD");
        }
        if (!output_child()) _exit(125);
        execv(exe, argv);
        _exit(126);
    }
    drop(f, p[1]);
    if (child < 0) {
        if (f->runtime >= 0) close(f->runtime);
        f->runtime = -1;
        drop(f, p[0]);
        return false;
    }
    f->child = (pid_t)child;
    f->log = p[0];
    f->step = OPENING;
    f->changed_store = f->guest = false;
    f->store_by = 0;
    f->guest_since = f->button_since = 0;
    if (f->pidfd < 0 || !ring_watch(f->ring, f->pidfd, POLLIN, CHILD, false)) {
        child_signal(f, SIGKILL);
        reap(f);
        finish_child(f);
        return false;
    }
    return ring_recv(f->ring, f->log, LOG) && timeout_ms(f, 15000);
}

static bool flush(struct firefox *f) {
    const char *tx = f->large_tx ? f->large_tx : f->tx;
    while (f->sent < f->len) {
        size_t sent = 0;
        CURLcode rc = curl_ws_send(f->ws, tx + f->sent, f->len - f->sent, &sent, 0, CURLWS_TEXT);
        if (rc != CURLE_OK && rc != CURLE_AGAIN) return false;
        f->sent += sent;
        if (rc == CURLE_AGAIN && f->sent < f->len) return watch_io(f, POLLIN | POLLOUT);
        if (!sent) return false;
    }
    free(f->large_tx);
    f->large_tx = NULL;
    return f->watching || watch_io(f, POLLIN);
}

// The socket has one writer. Keep the buffer until the whole frame is sent.
static bool call(struct firefox *f, enum step step, const char *method, json_t *args) {
    if (!args || f->busy) {
        json_decref(args);
        return false;
    }
    do {
        f->seq = f->seq == INT_MAX ? 1 : f->seq + 1;
    } while (read_by_id(f, f->seq) || f->seq == f->heart_seq || f->seq == f->reorder.seq);
    json_t *request = json_pack("{s:i,s:s,s:o}", "id", f->seq, "method", method, "params", args);
    if (!request) return false;
    f->len = json_dumpb(request, f->tx, sizeof f->tx, JSON_COMPACT);
    // The largest pair of 128-byte IDs, row syntax and BiDi string escapes
    // fit in 320 bytes per track. Allocate only for the active frame.
    if (f->len > sizeof f->tx) {
        if (step == REQUEST && f->request == PLAYLIST_REORDER && f->len <= 80 * MIB)
            f->large_tx = malloc(f->len);
        if (!f->large_tx || json_dumpb(request, f->large_tx, f->len, JSON_COMPACT) != f->len) {
            free(f->large_tx);
            f->large_tx = NULL;
            f->len = 0;
        }
    }
    json_decref(request);
    if (!f->len) return false;
    f->sent = 0;
    f->step = step;
    f->busy = true;
    return timeout_ms(f, step == HOME ? STARTUP_MS : 15000) && flush(f);
}

static int socket_interest(CURL *easy, curl_socket_t fd, int mask, void *opaque, void *socket_data) {
    (void)easy;
    (void)socket_data;
    struct firefox *f = opaque;
    f->fd = fd;
    f->interest = (mask == CURL_POLL_IN      ? POLLIN
                   : mask == CURL_POLL_OUT   ? POLLOUT
                   : mask == CURL_POLL_INOUT ? POLLIN | POLLOUT
                                             : 0);
    return 0;
}

static bool connect_step(struct firefox *f, int fd, int events) {
    int running, remaining;
    if (curl_multi_socket_action(f->multi, fd, events, &running) != CURLM_OK) return false;
    if (running) return f->interest && watch_io(f, f->interest);
    CURLMsg *m = curl_multi_info_read(f->multi, &remaining);
    if (!m || m->msg != CURLMSG_DONE || m->data.result != CURLE_OK ||
        curl_easy_getinfo(f->ws, CURLINFO_ACTIVESOCKET, &f->fd) != CURLE_OK || f->fd < 0)
        return false;
    int one = 1;
    (void)setsockopt(f->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#ifdef TCP_QUICKACK
    (void)setsockopt(f->fd, IPPROTO_TCP, TCP_QUICKACK, &one, sizeof one);
#endif
    return call(f, SESSION, "session.new", json_pack("{s:{}}", "capabilities"));
}

static bool connect_line(struct firefox *f) {
    // Only accept a numeric loopback listener announced on our own child's
    // pipe. Do not consult a port file, proxy, redirect or system profile.
    static const char prefix[] = "WebDriver BiDi listening on ws://";
    if (strncmp(f->line, prefix, sizeof prefix - 1)) return true;
    const char *host = f->line + sizeof prefix - 1;
    const char *port = !strncmp(host, "127.0.0.1:", 10) ? host + 10
                       : !strncmp(host, "[::1]:", 6)    ? host + 6
                                                        : NULL;
    if (!port || !*port || strlen(port) > 5 || port[strspn(port, "0123456789")] || atoi(port) < 1 ||
        atoi(port) > 65535)
        return false;
    char url[64];
    snprintf(url, sizeof url, "ws://%.16s/session", host);
    f->step = CONNECTING;
    f->ws = curl_easy_init();
    f->multi = curl_multi_init();
    if (!f->ws || !f->multi || curl_easy_setopt(f->ws, CURLOPT_URL, url) ||
        curl_easy_setopt(f->ws, CURLOPT_PROXY, "") || curl_easy_setopt(f->ws, CURLOPT_NOSIGNAL, 1L) ||
        curl_easy_setopt(f->ws, CURLOPT_FOLLOWLOCATION, 0L) ||
        curl_easy_setopt(f->ws, CURLOPT_TCP_NODELAY, 1L) ||
        curl_easy_setopt(f->ws, CURLOPT_CONNECT_ONLY, 2L) ||
        curl_multi_setopt(f->multi, CURLMOPT_SOCKETFUNCTION, socket_interest) ||
        curl_multi_setopt(f->multi, CURLMOPT_SOCKETDATA, f) || curl_multi_add_handle(f->multi, f->ws))
        return false;
    return connect_step(f, CURL_SOCKET_TIMEOUT, 0);
}

static bool parse_log(struct firefox *f, int n) {
    const char *chunk = ring_data(f->ring);
    if (n <= 0 || !chunk) return false;
    for (int i = 0; i < n && f->step == OPENING; i++) {
        if (chunk[i] == '\n') {
            if (f->used < sizeof f->line) {
                f->line[f->used] = 0;
                if (!connect_line(f)) return false;
            }
            f->used = 0;
        } else if (f->used < sizeof f->line)
            f->line[f->used++] = chunk[i];
    }
    return true;
}

static bool home(struct firefox *f) {
    cancel_reads(f, false);
    f->observer[0] = 0;
    f->wake = false;
    char url[64];
    snprintf(url, sizeof url, "https://music.apple.com/%s/home", f->market);
    f->state.authorized = false;
    if (!f->login)
        message(f, f->changed_store ? "Switching to your Apple Music region…" : "Loading Apple Music…");
    f->guest_since = f->button_since = 0;
    f->play_by = 0;
    // Starting from about:blank, probe MusicKit as soon as the trusted
    // document exists. Waiting for every deferred script can take longer
    // than the command timeout. A region switch must leave the old document
    // first, since it has the same origin and an already authorized player.
    f->deadline = millis() + STARTUP_MS;
    return call(f, HOME, "browsingContext.navigate",
                json_pack("{s:s,s:s,s:s}", "context", f->context, "url", url,
                          "wait", f->changed_store ? "interactive" : "none"));
}

static bool eval(struct firefox *f, enum step step, const char *code, bool isolated) {
    // Check on each invocation, even after redirects or a tab replacement.
    char expr[49152];
    int n =
        snprintf(expr, sizeof expr,
                 "(location.origin==='https://music.apple.com' && window===window.top && !window.opener)"
                 "?Promise.resolve((\n%s\n)).then(value=>JSON.stringify(value)):null",
                 code);
    if (n < 0 || (size_t)n >= sizeof expr) return false;
    json_t *target = isolated ? json_pack("{s:s,s:s}", "context", f->context, "sandbox", "Pear.Transport")
                              : json_pack("{s:s}", "context", f->context);
    if (!target) return false;
    return call(f, step, "script.evaluate",
                json_pack("{s:o,s:b,s:b,s:s}", "target", target, "awaitPromise", 1, "userActivation", 1,
                          "expression", expr));
}

// The only input inserted into scripts is a validated id, an unsigned
// decimal or a constant. Fixed point avoids LC_NUMERIC dependencies.
static unsigned level(double v) { return (unsigned)(fmax(0, fmin(1, v)) * 1000000.0 + 0.5); }

static bool media(struct firefox *f) {
    f->wake = false;
    char code[160], rate[32] = "null";
    if (!f->station && !f->login && !f->video)
        snprintf(rate, sizeof rate, "%u/1000", (unsigned)(f->speed * 1000));
    bool open = f->login && !f->login_dialog &&
                (f->fresh || (f->button_since && millis() - f->button_since >= 1800));
    snprintf(code, sizeof code, "globalThis.pear?.read(%u/1000000,%s,%s)", level(f->volume),
             open ? "true" : "false", rate);
    f->sent_serial = f->serial;
    f->media_sent_ms = sl_now_ms();
    return eval(f, MEDIA, code, true);
}

// Port of MusicSurface.MediaChanged and MediaObserver.Install. Only a
// zero-length signal crosses the channel. All state is still read from the
// verified transport and MusicKit contexts, including after an event.
#define MEDIA_CHANNEL "Pear.Media"
static bool subscribe(struct firefox *f) {
    if (f->login) return home(f);
    return call(f, SUBSCRIBE, "session.subscribe",
                json_pack("{s:[s],s:[s]}", "events", "script.message", "contexts", f->context));
}
static bool observe(struct firefox *f) {
    if (!f->signals) return media(f);
    static const char install[] =
        "(notify)=>{"
        "if(location.origin!=='https://music.apple.com'||window!==window.top||window.opener)return;"
        "globalThis.pearMediaChanged=notify;"
        "if(globalThis.pearObserving)return;globalThis.pearObserving=true;"
        "let queued=false;const wake=e=>{"
        "if(queued||!e.isTrusted||!(e.target instanceof HTMLMediaElement))return;"
        "queued=true;queueMicrotask(()=>{queued=false;globalThis.pearMediaChanged('')})};"
        "for(const name of ['play','playing','pause','ended','loadedmetadata','seeked'])"
        "document.addEventListener(name,wake,true)}";
    return call(f, OBSERVE, "script.callFunction",
                json_pack("{s:{s:s,s:s},s:b,s:s,s:[{s:s,s:{s:s}}]}", "target", "context", f->context,
                          "sandbox", "Pear.Transport", "awaitPromise", 0, "functionDeclaration", install,
                          "arguments", "type", "channel", "value", "channel", MEDIA_CHANNEL));
}

static bool kit(struct firefox *f) {
    char code[560];
    const char *id = f->state.pending && f->state.authorized && !f->login ? f->song : "";
    // Gecko startup, document readiness and queueing have separate bounds.
    // Start the queue deadline on the first authorized selection only.
    if (*id && !f->play_by) {
        f->play_by = millis() + 30000;
        message(f, f->station ? "Tuning in…" : "Buffering Apple Music…");
    }
    // The setting goes with each read, so it is in place before a selection loads.
    snprintf(code, sizeof code,
             "(()=>{if(globalThis.pearSpatial)pearSpatial.enabled=%s;"
             "if(globalThis.pearMotion)pearMotion.enabled=%s;"
             "const s=globalThis.pearKit?(pearKit.read(%u,'%s',false,'%s')??false):null;"
             "if(s&&typeof s==='object'&&globalThis.pearMotion){"
             "const m=pearMotion.read();if(m){s.motionVideo=m.url||'';s.motionPoster=m.poster||'';}}"
             "return s})()",
             f->no_spatial ? "false" : "true", f->motion_covers ? "true" : "false", f->serial,
             f->station ? "" : id, f->station ? id : "");
    if (f->video)
        snprintf(
            code, sizeof code,
            "globalThis.pearKit ? (pearKit.read(%u,'',false,'','%s',%u/1000000,%u/1000) ?? false) : null",
            f->serial, id, level(f->volume), (unsigned)(f->speed * 1000));
    // A background read has no selection. Include the current page region
    // so that an Apple redirect never triggers a redundant second reload.
    if (f->warming)
        return eval(f, STATUS,
                    "(()=>{const s=globalThis.pearKit?.read(0,'',false);"
                    "if(s?.authorized)s.pageStore=globalThis.MusicKit?.getInstance?.()?.storefrontId;"
                    "return s??false})()",
                    false);
    return eval(f, STATUS, code, false);
}

static bool tick(struct firefox *f);
static bool standby(struct firefox *f);

// Reuse the writer only after the whole frame has left it. The reorder's
// preflight and readback can span thousands of pages. Keep its write lock
// and watchdog separate so playback and independent GETs can continue.
static bool yield_writer(struct firefox *f) {
    if (!f->busy || f->sent != f->len) return true;
    if (f->step == REQUEST && f->request == PLAYLIST_REORDER) {
        if (!ring_timeout(f->ring, f->reorder.timeout, REORDER_CLOCK, false)) return false;
        f->reorder.seq = f->seq;
        f->busy = f->submitted = false;
        f->request = NONE;
        stage_read(f);
        if (f->song[0] || heart_waiting(f) || f->request != NONE) return tick(f);
        return standby(f);
    }
    if (f->step == HEART) {
        if (!ring_timeout(f->ring, 15000, HEART_CLOCK, false)) return false;
        f->heart_seq = f->seq;
        f->busy = false;
        if (f->song[0] || f->request != NONE) return tick(f);
        return standby(f);
    }
    if (f->step != REQUEST || !f->reading) return true;
    struct ff_read *r = f->reading;
    if (!ring_timeout(f->ring, 15000, READ_CLOCK + (r - f->reads), false)) return true;
    r->seq = f->seq;
    f->reading = NULL;
    f->request = NONE;
    f->busy = false;
    stage_read(f);
    if (f->song[0] || heart_waiting(f) || f->request != NONE) return tick(f);
    return standby(f);
}

// Pass a single quoted JSON string as a BiDi argument, outside the fixed
// script source buffers. Only Session.js may turn it into one guarded PUT.
static bool send_reorder(struct firefox *f) {
    json_t *fn = json_sprintf(
        "body=>(location.origin==='https://music.apple.com' && window===window.top && !window.opener)"
        "?Promise.resolve((\n%s('PUT','/v1/me/library/playlists/%s/tracks',body)\n))"
        ".then(value=>JSON.stringify(value)):null", js_Session, f->reorder.id);
    if (!fn) return false;
    json_t *args = json_pack("{s:o,s:{s:s},s:b,s:b,s:[{s:s,s:o}]}",
                             "functionDeclaration", fn, "target", "context", f->context,
                             "awaitPromise", 1, "userActivation", 1, "arguments",
                             "type", "string", "value", f->reorder.body);
    f->reorder.body = NULL;
    return call(f, REQUEST, "script.callFunction", args) && yield_writer(f);
}

static bool request(struct firefox *f) {
    char code[40960];
    int n;
    // A timeout or process restart must never repeat a non-idempotent POST/PATCH/PUT/DELETE.
    if (f->request == PLAYLIST || f->request == APPEND || f->request == PLAYLIST_RENAME ||
        f->request == PLAYLIST_REMOVE || f->request == PLAYLIST_REORDER) {
        if (f->submitted) return false;
        f->submitted = true;
        if (f->request == PLAYLIST_REORDER) return send_reorder(f);
    }
    if (f->request == SONGS && (!strcmp(f->route, "editable") || !strcmp(f->route, "favorite-playlists")))
        n = snprintf(code, sizeof code, "%s('GET','/v1/me/library/playlists?limit=100&offset=%u%s')",
                     js_Session, f->offset, !strcmp(f->route, "favorite-playlists") ? "&l=en-US" : "");
    else if (f->request == SONGS && !strncmp(f->route, "catalog/", 8))
        n = snprintf(code, sizeof code, "%s('GET','/v1/catalog/%s/%s?limit=50&offset=%u')",
                     js_Session, country(f->region) ? f->region : f->market, f->route + 8, f->offset);
    else if (f->request == SONGS)
        n = snprintf(
            code, sizeof code,
            "%s('GET','/v1/me/library/%s?limit=%u&offset=%u&include=catalog&extend=inFavorites')",
            js_Session, f->route, !strcmp(f->route, "recently-added") ? 25u : 50u, f->offset);
    else if (f->request == SAVE)
        n = snprintf(code, sizeof code, "%s('POST','/v1/me/library?ids%%5B%s%%5D=%s')", js_Session,
                     f->route, f->favorite);
    else if (f->request == PLAYLIST)
        n = snprintf(code, sizeof code, "%s('POST','/v1/me/library/playlists',%s)", js_Session, f->body);
    else if (f->request == APPEND)
        n = snprintf(code, sizeof code, "%s('POST','/v1/me/library/playlists/%s/tracks',%s)", js_Session,
                     f->route, f->body);
    else if (f->request == PLAYLIST_RENAME)
        n = snprintf(code, sizeof code, "%s('PATCH','/v1/me/library/playlists/%s',%s)", js_Session,
                     f->route, f->body);
    else if (f->request == PLAYLIST_REMOVE)
        n = snprintf(code, sizeof code, "%s('DELETE','/v1/me/library/playlists/%s/tracks?ids%%5B%s%%5D=%s')",
                     js_Session, f->route, f->favorite[0] == 'i' ? "library-songs" : "songs", f->favorite);
    else if (f->request == SONG_INFO)
        n = snprintf(code, sizeof code, "%s('%s','%s')", js_SongInfo,
                     country(f->region) ? f->region : f->market, f->favorite);
    else if (f->request == FORMATS)
        n = snprintf(code, sizeof code, "%s('GET','/v1/catalog/%s/songs?ids=%s&extend=audioVariants')",
                     js_Session, f->market, f->favorite);
    else if (f->request == LYRICS && !strcmp(f->route, "syllable-lyrics")) {
        // Word timing comes with translations into the system's language
        // and Latin transliterations. Apple's line route ignores both.
        char language[LYRIC_LANGUAGE];
        lyric_language(language);
        n = snprintf(code, sizeof code,
                     "%s('GET','/v1/catalog/%s/songs/%s/%s?extend=ttmlLocalizations&l%%5Blyrics%%5D=%s"
                     "&l%%5Bscript%%5D=en-Latn')",
                     js_Session, f->market, f->favorite, f->route, language);
    } else if (f->request == LYRICS)
        n = snprintf(code, sizeof code, "%s('GET','/v1/catalog/%s/songs/%s/%s')", js_Session, f->market,
                     f->favorite, f->route);
    else if (f->request == EDITORIAL) {
        const char *ep = !strcmp(f->route, "home")       ? "/v1/me/recommendations"
                         : !strcmp(f->route, "new")      ? "/v1/editorial/auto/groupings?name=music"
                         : !strcmp(f->route, "radio")    ? "/v1/editorial/auto/groupings?name=radio"
                         : !strcmp(f->route, "concerts") ? "/v1/concerts/auto/hub"
                                                         : NULL;
        if (!ep) return false;
        n = snprintf(code, sizeof code, "%s('GET','%s')", js_Session, ep);
    } else if (f->request == PAGE)
        n = snprintf(code, sizeof code, "%s('%s','%s','%s')", js_Pages, f->market, f->route, f->favorite);
    else
        return false;
    if (n < 0 || (size_t)n >= sizeof code) return false;
    return eval(f, REQUEST, code, false) && yield_writer(f);
}

static bool send_heart(struct firefox *f) {
    char code[16384];
    const char *operation = f->heart_recheck || f->heart_wanted == -1 ? "null"
                            : f->heart_wanted == -2                   ? "-1"
                            : f->heart_wanted == -3                   ? "0"
                            : f->heart_wanted                         ? "true"
                                                                      : "false";
    int n = snprintf(code, sizeof code, "%s('%s',%s,'%s',%s,%s)", js_Favorite, f->heart_id, operation,
                     country(f->region) ? f->region : "", f->heart_wanted == -1 ? "true" : "false",
                     f->heart_artist ? "true" : "false");
    return n > 0 && (size_t)n < sizeof code && eval(f, HEART, code, false) && yield_writer(f);
}
static bool tick(struct firefox *f) {
    if (f->busy) return false;
    if (f->cancelling) {
        // Invalidate MusicKit's outstanding selection before pausing. Its
        // pump also checks the serial after each await, so a late queue
        // result cannot resume the cancelled song.
        f->cancelling = false;
        return eval(f, CANCEL,
                    "(async()=>{const m=globalThis.MusicKit?.getInstance?.();"
                    "if(!m?.isAuthorized||!globalThis.pearKit)return false;"
                    "pearKit.cancel();await m.pause();return !m.isPlaying})()",
                    false);
    }
    if (f->step == KIT) return eval(f, KIT, js_MusicKit, false);
    if (f->action[0] && f->video) {
        char video_cmd[120];
        snprintf(video_cmd, sizeof video_cmd, "globalThis.pearKit?.videoControl('%s',%u/1000)", f->action,
                 (unsigned)(f->seek * 1000));
        f->action[0] = 0;
        return eval(f, ACTION, video_cmd, false);
    }
    if (f->action[0]) {
        if (f->station && (f->state.seeded || !strcmp(f->action, "next") || !strcmp(f->action, "previous"))) {
            char code[128];
            snprintf(code, sizeof code, "globalThis.pearKit?.controlStation(%u,'%s')", f->serial, f->action);
            f->action[0] = 0;
            return eval(f, ACTION, code, false);
        }
        if (f->station) {
            f->action[0] = 0;
            if (f->state.playing) return eval(f, ACTION, "globalThis.pearKit?.stopStation()", false);
            // Live broadcasts cannot resume an expired media element.
            f->serial++;
            f->play_by = 0;
            f->state.pending = true;
            return media(f);
        }
        char code[196];
        snprintf(code, sizeof code, "globalThis.pear?.control('%s',%u/1000,%u/1000)", f->action,
                 (unsigned)(f->seek * 1000), (unsigned)(f->state.duration * 1000));
        f->action[0] = 0;
        return eval(f, ACTION, code, true);
    }
    if (f->state.authorized && !f->login && heart_waiting(f)) return send_heart(f);
    // A paginated library callback can enqueue the next GET synchronously.
    // Hand control back to the song first. Never cancel or replay writes.
    if (f->state.authorized && f->request != NONE && !f->login &&
        !(background_read(f->request) && f->song[0] && f->state.pending))
        return request(f);
    return media(f);
}

static bool wake_media(struct firefox *f) {
    if (!f->song[0] || f->step < KIT || f->step >= STANDBY) return true;
    f->wake = true;
    return f->busy ? yield_writer(f) : tick(f);
}

static bool standby(struct firefox *f) {
    f->warming = false;
    f->state.pending = false;
    f->step = STANDBY;
    if (f->reorder.seq) {
        // REORDER_CLOCK owns the deadline until the pending edit finishes.
        if (f->timer) ring_unwatch(f->ring, CLOCK);
        f->timer = false;
    } else if (!timeout_ms(f, f->quick ? 120000 : 30000)) retire(f);
    return true;
}

// A missing SDK and an explicit unauthorized reply share the same visible
// button evidence. Neither allows work to continue on an old authorization.
static bool wait_session(struct firefox *f, bool ready) {
    int64_t now = millis();
    if (f->state.authorized) f->deadline = now + STARTUP_MS;
    f->state.authorized = false;
    if (f->login) {
        // Apple can dismiss the dialog before MusicKit finishes signing
        // in. Never click it again. Allow the full restore interval even
        // for a newly created profile before treating this as cancellation.
        if (f->login_dialog && ff_guest_confirmed(f->guest, false, f->button_since, now)) {
            fail(f, "Apple Music sign-in canceled");
            return true;
        }
        if (f->guest || !f->login_dialog) message(f, "Sign in on Apple's page in Firefox");
        return timeout_ms(f, ready ? 700 : 300);
    }
    f->state.account = FF_CHECKING;
    if (ff_guest_confirmed(f->guest, f->fresh, f->button_since, now)) {
        f->confirmed = f->state.account = FF_SIGNED_OUT;
        f->forget_pages = true;
        fail(f, "Sign in to Apple Music first");
        return true;
    }
    if (ready && !f->guest_since) f->guest_since = now;
    if (now >= f->deadline || (f->guest_since && now - f->guest_since >= 20000)) {
        fail(f, "Apple Music could not confirm your session. Try Refresh.");
        return true;
    }
    if (ready) return timeout_ms(f, 250);
    return timeout_ms(f, !f->guest && f->deadline - now > STARTUP_MS - 2000 ? 100 : 300);
}

static bool check_session(struct firefox *f, json_t *status) {
    if (!yes(status, "authorized")) return wait_session(f, true);
    int64_t now = millis();
    bool was = f->state.authorized;
    f->state.authorized = true;
    f->guest_since = f->button_since = 0;
    f->fresh = false;
    const char *store = text(status, "storefront");
    if (f->login) {
        // The first authorized read starts the asynchronous storefront
        // lookup. Give the hidden child a chance to start in that region.
        if (!f->store_by) f->store_by = now + 2500;
        if (!country(store) && now < f->store_by) {
            message(f, "Finishing Apple Music sign-in…");
            return timeout_ms(f, 120);
        }
        // A different account may have signed in. Don't attribute the old
        // account's storefront to it if the lookup timed out.
        f->region[0] = 0;
    }
    f->confirmed = f->state.account = FF_SIGNED_IN;
    if (country(store)) strcpy(f->region, store);
    if (f->login) {
        f->login = f->login_dialog = false;
        f->state.pending = false;
        f->login_complete = true;
        message(f, "Signed in to Apple Music");
        retire(f);
        return true;
    }
    if (!f->song[0]) {
        f->state.pending = false;
        if (!was) message(f, "Signed in to Apple Music");
        if (heart_waiting(f)) return send_heart(f);
        if (f->request != NONE) return request(f);
        if (has_reads(f) || f->heart_seq || f->reorder.seq) return standby(f);
        if (f->warming) {
            // MusicKit already started the authorized region lookup. Don't
            // hold a user request behind it or poll through the idle period.
            if (!f->store_by) f->store_by = now + 2500;
            if (!country(store) && now < f->store_by) return timeout_ms(f, 120);
            const char *page = text(status, "pageStore");
            if (!f->changed_store && country(store) && country(page) && strcmp(page, store)) {
                strcpy(f->market, store);
                f->changed_store = true;
                f->store_by = 0;
                return home(f);
            }
            return standby(f);
        }
        // A subsequent Play can reuse the hidden player after the queue
        // ends, just as it can after a library read. Stop still releases it.
        if (f->state.ended && !f->windowed && f->verified) return standby(f);
        retire(f);
        return true;
    }
    if (f->sent_serial != f->serial) return media(f);
    // The immediately preceding isolated media read already set volume and
    // speed for this serial. Start the queue without repeating that read.
    if (!was) return kit(f);
    if (f->video) {
        json_t *video = json_object_get(status, "video");
        f->audio = yes(video, "playing");
        f->end = yes(video, "ended");
        f->preview = yes(video, "preview");
        f->keyed = yes(video, "protectedAudio");
        f->position = json_number_value(json_object_get(video, "position"));
        f->sampled = json_number_value(json_object_get(video, "sampled"));
        f->duration = json_number_value(json_object_get(video, "duration"));
        if (!(f->position >= 0 && f->position < 1000000)) f->position = 0;
        if (yes(video, "speedUnsupported")) message(f, "Video speed unavailable");
    }
    json_int_t rate = json_integer_value(json_object_get(status, "bitrate"));
    f->state.bitrate = rate == 64 || rate == 256 ? (int)rate : 0;
    f->state.spatial = !f->video && json_is_true(json_object_get(status, "spatial"));
    // A queued item can briefly report the previous song's metadata.
    double lkfs = level_parse(text(json_object_get(status, "loudness"), "track"));
    bool current = f->station || !strcmp(f->song, text(status, "catalogId"));
    f->state.loudness = current && !f->video && isfinite(lkfs) ? lkfs : 0;
    if (f->motion_covers && !f->video) {
        const char *mv = text(status, "motionVideo");
        const char *mp = text(status, "motionPoster");
        if (mv && !strncmp(mv, "https://", 8)) COPY(f->state.motion_url, mv);
        else if (!mv || !*mv) f->state.motion_url[0] = 0;
        if (mp && !strncmp(mp, "https://", 8)) COPY(f->state.motion_poster, mp);
        else if (!mp || !*mp) f->state.motion_poster[0] = 0;
    } else {
        f->state.motion_url[0] = f->state.motion_poster[0] = 0;
    }
    if (f->station) {
        json_t *song = json_object_get(status, "radioSong");
        COPY(f->state.radio_title, text(song, "title"));
        COPY(f->state.radio_artist, text(song, "artist"));
        COPY(f->state.radio_art, text(song, "artwork"));
        COPY(f->state.radio_album, text(song, "album"));
        const char *id = text(song, "id");
        COPY(f->state.radio_id, numeric(id) ? id : "");
        f->state.seeded = yes(status, "seeded") && numeric(id) && !strcmp(id, text(status, "catalogId"));
    }
    if (f->blocked) {
        fail(f, "Apple Music blocked playback. Choose the song again.");
        return true;
    }
    if (f->state.pending) {
        const char *phase = json_integer_value(json_object_get(status, "serial")) == f->serial
                                ? text(status, "phase")
                                : "";
        if (!strcmp(phase, "storefront")) {
            const char *where = text(status, "storefront");
            if (!country(where) || f->changed_store) {
                fail(f, "Unable to match your subscription region");
                return true;
            }
            f->changed_store = true;
            strcpy(f->market, where);
            return home(f);
        }
        if (!strcmp(phase, "failed") || !strcmp(phase, "storeError") ||
            (f->play_by && now >= f->play_by)) {
            fail(f, "Apple Music could not play this selection. Check your subscription and region.");
            return true;
        }
        if (strcmp(phase, "started") || !f->audio) {
            if (f->wake) return tick(f);
            return timeout_ms(f, f->play_by && f->play_by - now > 28500 ? 60 : 150);
        }
        if (!f->station && strcmp(f->song, text(status, "catalogId"))) {
            fail(f, "Apple Music selected another song");
            return true;
        }
        f->end = false;
        f->state.pending = false;
        message(f, f->station ? "Apple Music Radio" : "Apple Music");
    }
    if (f->audio && !f->station && (f->preview || !f->keyed)) {
        fail(f, "Only a preview is available. Check your Apple Music subscription.");
        return true;
    }
    f->state.playing = f->audio;
    f->state.position = f->position;
    f->state.sampled = f->sampled;
    f->state.sampled_wall_ms = f->sampled_wall_ms;
    double len = f->duration;
    if (!len && f->keyed) len = json_number_value(json_object_get(status, "songDuration"));
    f->state.duration = len > 0 && len < 1000000 ? len : 0;
    if (f->end && !f->audio && !f->station) {
        f->state.ended = true;
        f->song[0] = 0;
        message(f, "Track ended");
    }
    if (heart_waiting(f) || f->request != NONE || f->action[0]) return tick(f);
    // Keep the same MusicKit session for the desktop queue's next item.
    // With no successor the next read sees no selection and releases Gecko.
    if (f->state.ended) return timeout_ms(f, 1500);
    if (f->wake) return tick(f);
    // Match the desktop fallback when an ended event is missed.
    double remaining = f->state.duration - f->state.position;
    if (f->audio && !f->station && f->state.duration > 0 && remaining >= 0 && remaining < 1.2)
        return timeout_ms(f, 80);
    return timeout_ms(f, f->audio ? (f->fast_poll ? 16 : 500) : 5000);
}

static bool evaluated(struct firefox *f, json_t *value) {
    if (f->cancelling) return tick(f);
    if (f->step == CANCEL) {
        if (!json_is_true(value)) return false;
        if (heart_waiting(f) || f->song[0] || f->request != NONE) return tick(f);
        return standby(f);
    }
    if (!value || json_is_null(value)) {
        // Login may reload the home page. Reattach only after the trusted
        // origin check above. Never reissue a write across a document change.
        if (f->step == REQUEST) {
            message(f, "The Apple Music request could not be confirmed");
            complete(f, NULL);
        }
        // A replacement document must earn its own authorization and
        // continuous guest interval, even if it has the same origin.
        if (f->state.authorized) f->deadline = millis() + STARTUP_MS;
        f->state.authorized = f->guest = false;
        f->guest_since = f->button_since = 0;
        if (!f->login) f->state.account = FF_CHECKING;
        if (millis() >= f->deadline && !f->login) return false;
        f->step = KIT;
        return timeout_ms(f, 300);
    }
    switch (f->step) {
    case KIT:
        return json_is_true(value) && eval(f, TRANSPORT, js_Transport, true);
    case TRANSPORT:
        return json_is_true(value) && observe(f);
    case MEDIA:
        if (!json_is_object(value)) return false;
        if (f->sent_serial != f->serial) return media(f);
        f->guest = !strcmp(text(value, "status"), "guest");
        if (!f->guest) f->button_since = 0;
        else if (!f->button_since) f->button_since = millis();
        if (f->login && !strcmp(text(value, "status"), "dialog")) {
            f->login_dialog = true;
            message(f, "Apple sign-in is open in Firefox");
        }
        f->audio = yes(value, "playing");
        f->end = yes(value, "ended");
        f->preview = yes(value, "preview");
        f->keyed = yes(value, "protectedAudio");
        f->blocked = yes(value, "blocked");
        f->duration = json_number_value(json_object_get(value, "duration"));
        f->position = json_number_value(json_object_get(value, "position"));
        f->sampled = json_number_value(json_object_get(value, "sampled"));
        double now_ms = sl_now_ms();
        double mid_ms = sl_midpoint_ms(f->media_sent_ms, now_ms);
        if (f->sampled > 0 && fabs(f->sampled - mid_ms) < 500.0)
            f->sampled_wall_ms = sl_clamp(f->sampled, f->media_sent_ms, now_ms);
        else
            f->sampled_wall_ms = mid_ms;
        if (!(f->position >= 0 && f->position < 1000000)) f->position = 0;
        // Publish fresh playback position immediately on the MEDIA reply without
        // waiting for a second BiDi round-trip through kit(f) -> STATUS.
        if (f->song[0] && f->state.authorized && !f->login && !f->state.pending && !f->blocked &&
            (!f->audio || f->station || (!f->preview && f->keyed))) {
            f->state.playing = f->audio;
            f->state.position = f->position;
            f->state.sampled = f->sampled;
            f->state.sampled_wall_ms = f->sampled_wall_ms;
            if (f->fast_poll && f->audio && !f->video && !f->end && !f->wake &&
                !heart_waiting(f) && f->request == NONE && !f->action[0]) {
                if (++f->fast_count % 30 != 0)
                    return timeout_ms(f, 16);
            }
        }
        return kit(f);
    case STATUS:
        if (json_is_false(value)) return wait_session(f, false);
        return json_is_object(value) && check_session(f, value);
    case ACTION:
        if (!json_is_true(value)) message(f, "Apple Music is not ready");
        return media(f);
    case REQUEST: {
        bool ok = yes(value, "ok");
        if (f->request == LYRICS || f->request == PAGE)
            ; // Many songs have no timed lyrics, many pages no notes: nothing to report.
        else if (!ok)
            message(f, "Apple Music could not complete this request");
        else if (f->request == SONGS)
            message(f, "Apple Music library");
        else if (f->request == SAVE)
            message(f, "Saved to Apple Music library");
        else if (f->request == FORMATS)
            message(f, "Apple Music catalog formats");
        json_t *page = ok ? json_object_get(value, "data") : NULL;
        if (f->batch.ids && playlist_next(f, page)) return tick(f);
        f->state.pending = f->state.pending && f->song[0];
        complete(f, page);
        if (f->busy || f->step == CLOSING) return true;
        if (heart_waiting(f) || f->heart_seq || f->request != NONE || f->song[0]) return tick(f);
        // Browsing library -> album -> track should reuse one already
        // authenticated, hidden process. Sleep on a single one-shot timer.
        if (ok && f->verified && f->state.authorized && !f->windowed && !f->login) return standby(f);
        retire(f);
        return true;
    }
    default:
        return false;
    }
}

static json_t *script_value(json_t *r) {
    json_t *result = json_object_get(r, "result");
    if (strcmp(text(r, "type"), "success") || strcmp(text(result, "type"), "string")) return NULL;
    return json_loads(text(result, "value"), JSON_DECODE_ANY | JSON_REJECT_DUPLICATES, NULL);
}
static bool media_event(struct firefox *f, json_t *params) {
    json_t *source = json_object_get(params, "source");
    json_t *data = json_object_get(params, "data");
    json_t *value = json_object_get(data, "value");
    if (!f->verified || !f->signals || !f->observer[0] ||
        strcmp(text(params, "channel"), MEDIA_CHANNEL) || strcmp(text(source, "context"), f->context) ||
        strcmp(text(source, "realm"), f->observer) || strcmp(text(data, "type"), "string") ||
        !json_is_string(value) || json_string_length(value))
        return true;
    return wake_media(f);
}

// A lost mutation reply can still mean Apple accepted the change. Send a
// single independent catalog read, without reissuing the original action.
static bool heart_timeout(struct firefox *f) {
    f->heart_seq = 0;
    if (!f->heart_recheck && f->heart_wanted >= 0 && f->verified && f->state.authorized && !f->login) {
        f->heart_recheck = true;
        message(f, "Checking Apple favorites…");
        return f->busy ? yield_writer(f) : tick(f);
    }
    heart_done(f, NULL);
    return true;
}
static bool reply(struct firefox *f, json_t *message_in) {
    if (!strcmp(text(message_in, "type"), "event") &&
        !strcmp(text(message_in, "method"), "script.message"))
        return media_event(f, json_object_get(message_in, "params"));
    json_t *r = json_object_get(message_in, "result");
    json_int_t id = json_integer_value(json_object_get(message_in, "id"));
    bool success = !strcmp(text(message_in, "type"), "success") && json_is_object(r);
    if (f->reorder.seq && id == f->reorder.seq) {
        json_t *value = success && f->state.authorized ? script_value(r) : NULL;
        reorder_done(f, value);
        json_decref(value);
        if (f->step == STANDBY && !f->busy) standby(f);
        return true;
    }
    if (f->heart_seq && id == f->heart_seq) {
        json_t *value = success && f->state.authorized ? script_value(r) : NULL;
        if (!value || json_integer_value(json_object_get(value, "status")) == 409 ||
            !strcmp(text(value, "reason"), "uncertain")) {
            ring_unwatch(f->ring, HEART_CLOCK);
            json_decref(value);
            return heart_timeout(f);
        }
        heart_done(f, value);
        json_decref(value);
        return true;
    }
    struct ff_read *read = read_by_id(f, id);
    if (read) {
        // A late, invalid or failed library response must never overwrite
        // the foreground command, song selection, playback timer or state.
        json_t *value = success && f->state.authorized ? script_value(r) : NULL;
        finish_read(f, read, yes(value, "ok") ? json_object_get(value, "data") : NULL);
        if (f->step == STANDBY && !f->busy) standby(f);
        json_decref(value);
        return true;
    }
    if (!f->busy || id != f->seq) return true;
    f->busy = false;
    if (!success && f->step != VIEWPORT && f->step != SUBSCRIBE && f->step != OBSERVE) return false;
    switch (f->step) {
    case SESSION: {
        json_t *caps = json_object_get(r, "capabilities");
        json_t *headless = json_object_get(caps, "moz:headless");
        if (strcmp(text(caps, "browserName"), "firefox") ||
            json_integer_value(json_object_get(caps, "moz:processID")) != f->child ||
            !f->profile_path[0] || strcmp(text(caps, "moz:profile"), f->profile_path) ||
            !json_is_boolean(headless) || json_is_true(headless) == f->windowed)
            return false;
        f->verified = true;
        return call(f, TREE, "browsingContext.getTree", json_pack("{s:i}", "maxDepth", 0));
    }
    case TREE: {
        json_t *tabs = json_object_get(r, "contexts");
        json_t *tab;
        size_t i;
        json_array_foreach(tabs, i, tab) {
            const char *ctx = text(tab, "context");
            if (strcmp(text(tab, "url"), "about:blank") || !ctx[0] || strlen(ctx) >= sizeof f->context ||
                !json_is_null(json_object_get(tab, "parent")) ||
                !json_is_null(json_object_get(tab, "originalOpener")))
                continue;
            strcpy(f->context, ctx);
            if (f->windowed) return subscribe(f);
            return call(
                f, VIEWPORT, "browsingContext.setViewport",
                json_pack("{s:s,s:{s:i,s:i}}", "context", ctx, "viewport", "width", 160, "height", 120));
        }
        return false;
    }
    case VIEWPORT:
        return call(
            f, GUARD, "script.addPreloadScript",
            json_pack("{s:[s],s:s}", "contexts", f->context, "functionDeclaration", js_HiddenMedia));
    case GUARD:
        // Apple's headphone mix of Dolby Atmos songs, swapped in before MusicKit loads.
        return call(
            f, SPATIAL, "script.addPreloadScript",
            json_pack("{s:[s],s:s}", "contexts", f->context, "functionDeclaration", js_Spatial));
    case SPATIAL:
        // Each song's stated loudness, copied as MusicKit loads it.
        return call(
            f, LOUDNESS, "script.addPreloadScript",
            json_pack("{s:[s],s:s}", "contexts", f->context, "functionDeclaration", js_Loudness));
    case LOUDNESS:
        return subscribe(f);
    case SUBSCRIBE:
        f->signals = success;
        return home(f);
    case HOME:
        if (!f->login) message(f, "Checking your Apple Music session…");
        return !strncmp(text(r, "url"), "https://music.apple.com/", 24) &&
               eval(f, KIT, js_MusicKit, false);
    case OBSERVE: {
        const char *realm = text(r, "realm");
        f->observer[0] = 0;
        if (success && !strcmp(text(r, "type"), "success") && *realm &&
            strlen(realm) < sizeof f->observer)
            strcpy(f->observer, realm);
        return media(f);
    }
    default: {
        json_t *value = script_value(r);
        bool ok = evaluated(f, value);
        json_decref(value);
        return ok;
    }
    }
}

static bool socket_event(struct firefox *f, int mask) {
    if (mask & (POLLNVAL | POLLERR)) return false;
    if (f->step == CONNECTING) {
        int flags = ((mask & POLLIN) ? CURL_CSELECT_IN : 0) | ((mask & POLLOUT) ? CURL_CSELECT_OUT : 0);
        return connect_step(f, f->fd, flags);
    }
    if (f->sent < f->len && (!flush(f) || !yield_writer(f))) return false;
    if (!(mask & POLLIN)) return !(mask & POLLHUP);
    while (f->ws) {
        size_t n = 0;
        const struct curl_ws_frame *frame;
        if (f->received >= sizeof f->rx) return false;
        CURLcode rc = curl_ws_recv(f->ws, f->rx + f->received, sizeof f->rx - f->received, &n, &frame);
        if (rc == CURLE_AGAIN) break;
        if (rc != CURLE_OK || !frame || (frame->flags & (CURLWS_CLOSE | CURLWS_BINARY))) return false;
        if (!(frame->flags & CURLWS_TEXT)) continue;
        f->received += n;
        if (frame->bytesleft || (frame->flags & CURLWS_CONT)) continue;
        json_t *json = json_loadb(f->rx, f->received, JSON_REJECT_DUPLICATES, NULL);
        f->received = 0;
        bool ok = json_is_object(json) && reply(f, json);
        json_decref(json);
        if (!ok) return false;
    }
    return !f->ws || f->watching || watch_io(f, POLLIN);
}

static void child_exit(struct firefox *f) {
    bool expected = f->step == CLOSING;
    bool signing_in = f->login && f->verified && f->step >= KIT;
    reap(f);
    finish_child(f);
    if (!expected)
        fail(f, signing_in ? "Apple Music sign-in closed" :
                             "Firefox closed. Check that no other Pear session is using this profile.");
    else if (f->restarting) {
        f->restarting = false;
        if (!spawn(f)) fail(f, "Could not restart the Apple Music player");
    }
}

void firefox_event(struct firefox *f, uint64_t tag, int res, bool more) {
    if (!f || tag < CHILD || tag >= LAST_TAG) return;
    if (tag == REORDER_CLOCK) {
        if (f->reorder.seq && res == -ETIME) {
            reorder_done(f, NULL);
            if (f->step == STANDBY && !f->busy) standby(f);
        }
        return;
    }
    if (tag == HEART_CLOCK) {
        if (f->heart_seq && !heart_timeout(f)) fail(f, "Could not verify Apple favorites.");
        return;
    }
    if (tag >= READ_CLOCK && tag < LAST_TAG) {
        struct ff_read *r = f->reads + (tag - READ_CLOCK);
        if (r->seq && res == -ETIME) {
            r->seq = 0;
            finish_read(f, r, NULL);
        }
        return;
    }
    if (tag == PREFS) {
        size_t expected = f->preparing;
        f->preparing = 0;
        if (expected && f->state.pending) {
            f->fresh = res == (int)expected;
            if (!f->fresh || !spawn(f)) {
                f->fresh = false;
                fail(f, "Could not initialize the private Firefox profile");
            }
        }
        return;
    }
    if (!f->child) return;
    if (tag == CHILD) {
        child_exit(f);
        return;
    }
    if (f->step == CLOSING) {
        if (tag == CLOCK) {
            f->timer = false;
            child_signal(f, SIGKILL);
        }
        return;
    }
    bool ok = false;
    if (tag == CLOCK) {
        f->timer = false;
        if (res == -ETIME && f->step == STANDBY) {
            retire(f);
            return;
        }
        ok = res == -ETIME && f->step >= KIT && !f->busy && tick(f);
    } else if (tag == LOG) {
        ok = parse_log(f, res);
        if (ok && !more) ok = ring_recv(f->ring, f->log, LOG);
    } else if (tag == IO) {
        f->watching = more;
        if (!more && !f->oneshot && res == -EINVAL && f->step != CONNECTING) {
            f->oneshot = true;
            ok = watch_io(f, POLLIN);
        } else ok = res >= 0 && socket_event(f, res);
    }
    if (!ok && f->login && f->verified && f->step >= KIT &&
        ((tag == LOG && !res) || (tag == IO && res >= 0 && (res & POLLHUP))))
        fail(f, "Apple Music sign-in closed");
    else if (!ok)
        fail(f, f->verified
                    ? "Apple Music did not respond. Please retry."
                    : "Could not start Firefox. Check the runtime and close any other Pear session.");
}

struct firefox *firefox_new(struct ring *ring, const char *data_root, const char *market) {
    if (!ring || !data_root || *data_root != '/' || strlen(data_root) >= PATH_MAX - 64) return NULL;
    struct area storage = area_new(sizeof(struct firefox), true);
    struct firefox *f = take(&storage, sizeof *f);
    if (!f) {
        area_free(&storage);
        return NULL;
    }
    f->storage = storage;
    f->ring = ring;
    f->pidfd = f->log = f->fd = f->runtime = -1;
    strcpy(f->data, data_root);
    strcpy(f->market, country(market) ? market : "us");
    f->volume = 1.0;
    return f;
}

static bool ensure(struct firefox *f, bool login) {
    if (f->warming) {
        f->warming = false;
        if (f->request != NONE && !f->song[0]) f->state.pending = true;
    }
    // Do not let a library refresh replace the visible sign-in process.
    // Authentication stays in Firefox until the user finishes or cancels.
    if (!login && f->request != NONE && f->login && f->state.pending) {
        message(f, "Finish signing in to Apple Music first");
        complete(f, NULL);
        return false;
    }
    bool windowed = login || (f->video && f->song[0]);
    bool replace = f->login != login || f->windowed != windowed;
    f->windowed = windowed;
    f->login = login;
    if (f->step == IDLE) {
        if (spawn(f)) return true;
        fail(f, "Firefox is unavailable or the profile directory is not private");
        return false;
    }
    if (replace || f->step == CLOSING) {
        f->state.pending = true;
        f->restarting = true;
        if (f->step != CLOSING) retire(f);
    } else if (f->step >= KIT) {
        if (f->step == STANDBY) f->deadline = millis() + 30000;
        if (!(f->busy ? yield_writer(f) : tick(f))) {
            fail(f, "Could not contact Apple Music");
            return false;
        }
    }
    return true;
}

const char *firefox_region(const struct firefox *f) { return f ? f->region : ""; }

bool firefox_prepare(struct firefox *f) {
    if (!f || !f->quick || f->step != IDLE || f->preparing || f->song[0] || f->request != NONE ||
        f->state.pending)
        return false;
    f->warming = true;
    f->changed_store = f->windowed = f->login = f->video = f->station = false;
    f->state = (struct ff_state){.favorite_seq = f->state.favorite_seq,
                                 .favorite_result = f->state.favorite_result};
    if (spawn(f)) return true;
    fail(f, "");
    return false;
}

void firefox_spatial(struct firefox *f, bool on) {
    if (f) f->no_spatial = !on;
}
void firefox_motion_covers(struct firefox *f, bool on) {
    if (f) f->motion_covers = on;
}
void firefox_fast_poll(struct firefox *f, bool active) {
    if (!f) return;
    if (f->fast_poll != active) {
        f->fast_poll = active;
        f->fast_count = 0;
    }
}
void firefox_idle_policy(struct firefox *f, bool quick) {
    if (!f) return;
    f->quick = quick;
    if (!quick && !f->heart_id[0] && !has_reads(f) && !f->reorder.seq &&
        (f->warming || f->step == STANDBY)) fail(f, "");
}

static bool play_kind(struct firefox *f, const char *id, double volume, bool video) {
    if (!f || !id || !isfinite(volume)) return false;
    bool station = !strncmp(id, "ra.", 3);
    if (station ? !station_id(id) : !numeric(id)) return false;
    if (f->login && f->state.pending) {
        message(f, "Finish signing in to Apple Music first");
        return false;
    }
    f->warming = false;
    f->state = (struct ff_state){.pending = true,
                                 .account = f->state.account,
                                 .favorite_seq = f->state.favorite_seq,
                                 .favorite_result = f->state.favorite_result,
                                 .authorized = f->state.authorized};
    message(f, station ? "Tuning in" : "Loading song");
    f->station = station;
    f->video = video;
    if (f->speed == 0) f->speed = 1;
    f->serial++;
    f->play_by = 0;
    f->changed_store = false;
    f->guest_since = f->button_since = 0;
    f->volume = fmin(1, fmax(0, volume));
    f->action[0] = 0;
    strcpy(f->song, id);
    return ensure(f, false);
}

bool firefox_video(struct firefox *f, const char *id, double volume) {
    return numeric(id) && play_kind(f, id, volume, true);
}
bool firefox_play(struct firefox *f, const char *id, double volume) {
    return play_kind(f, id, volume, false);
}
bool firefox_login(struct firefox *f) {
    if (!f || f->draining || f->heart_id[0] || f->reorder.seq ||
        (f->request != NONE && !background_read(f->request))) return false;
    if (f->login && f->state.pending) return true;
    // Explicit sign-in takes precedence over background GETs. Never
    // interrupt an account mutation or resend it on the new connection.
    cancel_reads(f, true);
    f->login_complete = f->login_dialog = false;
    f->video = f->station = false;
    f->song[0] = f->action[0] = 0;
    f->state = (struct ff_state){.pending = true,
                                 .account = FF_SIGNING_IN,
                                 .favorite_seq = f->state.favorite_seq,
                                 .favorite_result = f->state.favorite_result};
    f->serial++;
    if (!ensure(f, true)) return false;
    f->forget_pages = true;
    return true;
}

void firefox_control(struct firefox *f, const char *command, double value) {
    if (!f || !command || !isfinite(value)) return;
    bool cancel =
        f->state.pending && f->song[0] && (!strcmp(command, "pause") || !strcmp(command, "toggle"));
    // Pause during buffering used to destroy the authenticated player,
    // forcing a full Firefox relaunch on the next click. Keep the verified
    // audio session only if we can positively confirm cancellation.
    if (cancel && f->verified && f->state.authorized && !f->windowed && !f->station &&
        (f->step == MEDIA || f->step == STATUS || f->step == ACTION)) {
        f->cancelling = true;
        f->song[0] = f->action[0] = 0;
        f->state.pending = false;
        f->serial++;
        message(f, "Paused");
        if (!f->busy && !tick(f)) fail(f, "");
        return;
    }
    if (!strcmp(command, "stop") || cancel) {
        fail(f, "");
        return;
    }
    if (!strcmp(command, "speed") && value >= .5 && value <= 2)
        f->speed = value;
    else if (!strcmp(command, "volume"))
        f->volume = fmax(0, fmin(value, 1));
    else if (!strcmp(command, "next") || !strcmp(command, "previous")) {
        if (!f->station || !f->state.seeded || !f->song[0] || f->state.pending) return;
        strcpy(f->action, command);
    } else if (!strcmp(command, "seek")) {
        if (!f->song[0] || f->station || value < 0 || value >= 1000000) return;
        f->seek = value;
        strcpy(f->action, "seek");
    } else if (!strcmp(command, "toggle") || !strcmp(command, "pause")) {
        if (!f->song[0] || (f->state.playing == false && !strcmp(command, "pause"))) return;
        f->seek = 0;
        strcpy(f->action, command);
    } else
        return;
    if (!wake_media(f)) fail(f, "Apple Music disconnected");
}

bool firefox_library(struct firefox *f, unsigned offset, void (*done)(void *, json_t *), void *opaque) {
    return firefox_collection(f, "songs", offset, done, opaque);
}

static bool enqueue_read(struct firefox *f, enum request kind, const char *route, const char *id,
                         unsigned offset, void (*done)(void *, json_t *), void *opaque) {
    if (!f || !done || f->draining || (f->login && f->state.pending && kind != SONGS && kind != FORMATS) ||
        (f->request != NONE && !background_read(f->request))) return false;
    struct ff_read *slot = NULL;
    for (unsigned i = 0; i < MAX_READS; i++) {
        struct ff_read *r = &f->reads[i];
        if (!r->kind && !slot) slot = r;
        // These consumers each have a single target. Hubs and collection
        // pages provide independent contexts and may complete out of order.
        if (r->kind == kind && kind != EDITORIAL && kind != SONGS) return false;
    }
    if (!slot || strlen(route) >= sizeof slot->route || strlen(id) >= sizeof slot->id) return false;
    *slot = (struct ff_read){.kind = kind, .offset = offset, .done = done, .opaque = opaque};
    strcpy(slot->route, route);
    strcpy(slot->id, id);
    stage_read(f);
    return ensure(f, false);
}

bool firefox_collection(struct firefox *f, const char *route, unsigned offset,
                        void (*done)(void *, json_t *), void *opaque) {
    return offset <= INT_MAX && collection_route(route) &&
           enqueue_read(f, SONGS, route, "", offset, done, opaque);
}
bool firefox_song_details(struct firefox *f, const char *id, void (*done)(void *, json_t *), void *opaque) {
    return numeric(id) && enqueue_read(f, SONG_INFO, "", id, 0, done, opaque);
}
bool firefox_variants(struct firefox *f, const char *id, void (*done)(void *, json_t *), void *opaque) {
    return numeric(id) && enqueue_read(f, FORMATS, "", id, 0, done, opaque);
}
bool firefox_lyrics(struct firefox *f, const char *id, bool words, void (*done)(void *, json_t *),
                    void *opaque) {
    return numeric(id) && enqueue_read(f, LYRICS, words ? "syllable-lyrics" : "lyrics", id, 0, done, opaque);
}
bool firefox_editorial(struct firefox *f, const char *hub, void (*done)(void *, json_t *), void *opaque) {
    if (!hub || (strcmp(hub, "home") && strcmp(hub, "new") && strcmp(hub, "radio") &&
                 strcmp(hub, "concerts"))) return false;
    return enqueue_read(f, EDITORIAL, hub, "", 0, done, opaque);
}
bool firefox_page(struct firefox *f, const char *kind, const char *id, void (*done)(void *, json_t *),
                  void *opaque) {
    return kind && (!strcmp(kind, "artist") || !strcmp(kind, "album") || !strcmp(kind, "credit")) && numeric(id) &&
           enqueue_read(f, PAGE, kind, id, 0, done, opaque);
}
static bool can_write(const struct firefox *f) {
    return f && f->request == NONE && !f->reorder.seq;
}
bool firefox_save(struct firefox *f, const char *id, bool video) {
    if (!can_write(f) || !numeric(id)) return false;
    strcpy(f->route, video ? "music-videos" : "songs");
    strcpy(f->favorite, id);
    f->request = SAVE;
    return ensure(f, false);
}
// Encode only the next block, keeping the caller's exact order and repeats.
static bool playlist_chunk(struct firefox *f, const char *name) {
    const struct playlist_batch *b = &f->batch;
    json_t *rows = json_array();
    if (!rows) return false;
    for (unsigned i = b->confirmed; i < b->count && i - b->confirmed < PLAYLIST_BLOCK; i++) {
        if (json_array_append_new(rows, json_pack("{s:s,s:s}", "type", "songs", "id", b->ids[i]))) {
            json_decref(rows);
            return false;
        }
    }
    json_t *body = !name ? json_pack("{s:o}", "data", rows)
                         : json_pack("{s:{s:s,s:b},s:{s:{s:o}}}", "attributes", "name", name,
                                     "isPublic", 0, "relationships", "tracks", "data", rows);
    if (!body) return false;
    char *raw = json_dumps(body, JSON_COMPACT);
    json_decref(body);
    if (!raw) return false;
    json_t *str = json_string(raw);
    free(raw);
    if (!str) return false;
    size_t n = json_dumpb(str, f->body, sizeof f->body, JSON_ENCODE_ANY | JSON_ENSURE_ASCII);
    json_decref(str);
    if (!n || n >= sizeof f->body) return false;
    f->body[n] = 0;
    return true;
}

static bool playlist_write(struct firefox *f, const char *name, const char *playlist_id, json_t *songs) {
    size_t count = json_array_size(songs);
    if (!can_write(f) || !count || count > LIST_MAX) return false;
    // Validate and snapshot the whole sequence before making the first POST.
    char (*ids)[21] = calloc(count, sizeof *ids);
    if (!ids) return false;
    for (size_t i = 0; i < count; i++) {
        json_t *item = json_array_get(songs, i);
        const char *id = json_string_value(item);
        if (!numeric(id) || strlen(id) != json_string_length(item)) {
            free(ids);
            return false;
        }
        strcpy(ids[i], id);
    }
    f->batch = (struct playlist_batch){.ids = ids, .count = count, .creating = name != NULL};
    if (!playlist_chunk(f, name)) {
        free(ids);
        f->batch = (struct playlist_batch){0};
        return false;
    }
    COPY(f->route, playlist_id ? playlist_id : "");
    f->request = playlist_id ? APPEND : PLAYLIST;
    f->submitted = false;
    return ensure(f, false);
}
bool firefox_playlist(struct firefox *f, const char *name, json_t *songs) {
    return name && *name && strlen(name) <= 120 && playlist_write(f, name, NULL, songs);
}
static bool valid_private_playlist_id(const char *id) {
    return id && !strncmp(id, "p.", 2) && id[2] && strlen(id) <= 128 &&
           !id[2 + strspn(id + 2, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")];
}

static bool valid_library_song_id(const char *id) {
    if (!id || !*id || strlen(id) > 128) return false;
    if (numeric(id)) return true;
    return !strncmp(id, "i.", 2) && id[2] &&
           !id[2 + strspn(id + 2, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")];
}

bool firefox_playlist_add(struct firefox *f, const char *id, json_t *songs) {
    // Never accept catalog playlist IDs, URLs or query strings.
    if (!valid_private_playlist_id(id)) return false;
    return playlist_write(f, NULL, id, songs);
}

bool firefox_playlist_rename(struct firefox *f, const char *playlist_id, const char *new_name) {
    if (!can_write(f) || !valid_private_playlist_id(playlist_id) || !new_name || !*new_name ||
        strlen(new_name) > 120)
        return false;
    for (const unsigned char *p = (const unsigned char *)new_name; *p; p++)
        if (*p < 32 || *p == 127) return false;
    json_t *body = json_pack("{s:{s:s}}", "attributes", "name", new_name);
    if (!body) return false;
    char *raw = json_dumps(body, JSON_COMPACT);
    json_decref(body);
    if (!raw) return false;
    json_t *str = json_string(raw);
    free(raw);
    if (!str) return false;
    size_t n = json_dumpb(str, f->body, sizeof f->body, JSON_ENCODE_ANY | JSON_ENSURE_ASCII);
    json_decref(str);
    if (!n || n >= sizeof f->body) return false;
    f->body[n] = 0;
    strcpy(f->route, playlist_id);
    COPY(f->rename_to, new_name);
    f->request = PLAYLIST_RENAME;
    f->submitted = false;
    return ensure(f, false);
}

bool firefox_playlist_remove(struct firefox *f, const char *playlist_id, const char *track_id) {
    if (!can_write(f) || !valid_private_playlist_id(playlist_id) ||
        !valid_library_song_id(track_id) || strlen(track_id) >= sizeof f->favorite)
        return false;
    strcpy(f->route, playlist_id);
    strcpy(f->favorite, track_id);
    f->request = PLAYLIST_REMOVE;
    f->submitted = false;
    return ensure(f, false);
}

// Consume each original ID exactly once. Equal lengths alone would permit a
// deletion and an insertion to masquerade as an order change.
static bool playlist_permutation(json_t *original, json_t *desired) {
    json_t *remaining = json_object(), *id;
    if (!remaining) return false;
    bool valid = false;
    size_t i;
    json_array_foreach(original, i, id) {
        const char *s = json_string_value(id);
        if (json_string_length(id) > 128 || !valid_library_song_id(s) || strlen(s) != json_string_length(id) ||
            json_object_get(remaining, s) || json_object_set(remaining, s, json_true())) goto done;
    }
    json_array_foreach(desired, i, id) {
        const char *s = json_string_value(id);
        if (!s || json_string_length(id) > 128 || strlen(s) != json_string_length(id) ||
            json_object_del(remaining, s)) goto done;
    }
    valid = !json_object_size(remaining);
done:
    json_decref(remaining);
    return valid;
}

bool firefox_playlist_reorder(struct firefox *f, const char *playlist_id, json_t *original, json_t *desired) {
    size_t count = json_array_size(original);
    if (!can_write(f) || !valid_private_playlist_id(playlist_id) || count < 2 || count > LIST_MAX ||
        json_array_size(desired) != count || !playlist_permutation(original, desired)) return false;
    json_t *rows = json_array(), *id;
    if (!rows) return false;
    size_t i;
    json_array_foreach(desired, i, id) {
        const char *type = json_string_value(id)[0] == 'i' ? "library-songs" : "songs";
        if (json_array_append_new(rows, json_pack("{s:s,s:O}", "type", type, "id", id))) {
            json_decref(rows);
            return false;
        }
    }
    json_t *body = json_pack("{s:o,s:O}", "data", rows, "expected", original);
    if (!body) return false;
    char *raw = json_dumps(body, JSON_COMPACT);
    json_decref(body);
    if (!raw) return false;
    f->reorder.body = json_string_nocheck(raw);
    free(raw);
    if (!f->reorder.body) return false;
    strcpy(f->reorder.id, playlist_id);
    // Two 100-track GET passes plus a single PUT, independent of playback.
    f->reorder.timeout = 60000 + 4000 * ((count + 99) / 100);
    f->request = PLAYLIST_REORDER;
    f->submitted = false;
    return ensure(f, false);
}

static bool heart_submit(struct firefox *f, const char *id, int desired, bool artist) {
    if (!f || !numeric(id) || f->heart_id[0] || (f->login && f->state.pending)) return false;
    strcpy(f->heart_id, id);
    f->heart_artist = artist;
    f->heart_wanted = desired;
    f->heart_recheck = false;
    if (ensure(f, false)) return true;
    heart_done(f, NULL);
    return false;
}
static bool heart_start(struct firefox *f, const char *id, int desired) {
    return heart_submit(f, id, desired, false);
}
bool firefox_artist_favorite(struct firefox *f, const char *id, bool on) {
    return f && f->state.authorized && heart_submit(f, id, on ? 1 : 0, true);
}
bool firefox_favorite(struct firefox *f, const char *id, bool on) { return heart_start(f, id, on ? 1 : 0); }
bool firefox_rate(struct firefox *f, const char *id, int rating) {
    if (rating == 1) return heart_start(f, id, 1);
    if (rating == -1) return heart_start(f, id, -2);
    if (rating == 0) return heart_start(f, id, -3);
    return false;
}
bool firefox_check_favorite(struct firefox *f, const char *id) { return heart_start(f, id, -1); }
const struct ff_state *firefox_state(struct firefox *f) { return f ? &f->state : NULL; }

void firefox_free(struct firefox *f) {
    if (!f) return;
    // App-owned callback targets may already be destroyed on shutdown.
    for (unsigned i = 0; i < MAX_READS; i++) f->reads[i].done = NULL;
    cancel_reads(f, true);
    if (f->child) {
        if (f->step != CLOSING) retire(f);
        // A separate shutdown ring never consumes unrelated UI completions.
        struct ring *r = ring_open(false);
        uint64_t tag = 0;
        int result;
        bool more;
        if (!r || !ring_watch(r, f->pidfd, POLLIN, CHILD, false) ||
            !ring_timeout(r, 3000, CLOCK, false) || ring_next(r, &tag, &result, &more, true) != 1 ||
            tag != CHILD || result < 0)
            child_signal(f, SIGKILL);
        ring_close(r);
        reap(f);
        finish_child(f);
    }
    free(f->batch.ids);
    json_decref(f->reorder.body);
    free(f->large_tx);
    struct area storage = f->storage;
    area_free(&storage);
}

pid_t firefox_pid(struct firefox *f) { return f ? f->child : 0; }
