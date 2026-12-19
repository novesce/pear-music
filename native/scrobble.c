// SPDX-License-Identifier: GPL-3.0-only
#include "scrobble.h"
#include "controls.h"
#include "sys.h"
#include <curl/curl.h>
#include <errno.h>
#include <jansson.h>
#include <linux/sched.h>
#include <math.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <time.h>
#include <unistd.h>

enum { DATA, CHILD, TIMEOUT, SC_TIMER, WATCH, STRIDE = 10 };
enum phase { OFF, UNLOCK, READY, SENDING };
struct service {
    struct ring *ring;
    struct listening_clock clock;
    const char *status;
    int index;
    enum phase phase;
    bool history, live, eof, exited, timer, imported;
    pid_t pid;
    int fd, pidfd;
    char key[33], secret[33], session[513], url[550], origin[550];
    char body[8192], reply[65536];
    size_t used;
    enum report_kind kind;
    CURL *easy;
    CURLM *multi;
    struct curl_slist *headers;
    struct watch {
        int fd, mask;
        bool armed;
    } watch[STRIDE - WATCH];
};
struct scrobble {
    struct area arena;
    struct service accounts[SC_SERVICES];
    int oauth_listen, oauth_client, oauth_service;
    uint16_t oauth_port;
    char oauth_nonce[33];
    char oauth_status[160];
    bool oauth_timer;
};

static const char *const names[] = {"Last.fm", "Libre.fm", "Maloja", "ListenBrainz"};
static const char *const scopes[] = {"lastfm", "librefm", "maloja", "listenbrainz"};
static struct service *account(const struct app *a, int i) {
    return a->scrobble && i >= 0 && i < SC_SERVICES ? a->scrobble->accounts + i : NULL;
}
const char *scrobble_name(int i) { return i >= 0 && i < SC_SERVICES ? names[i] : ""; }
const char *scrobble_status(const struct app *a, int i) {
    struct service *s = account(a, i);
    return s && s->status ? s->status : "Off · Use saved desktop sharing settings";
}
bool scrobble_enabled(const struct app *a, int i) {
    struct service *s = account(a, i);
    return s && s->phase != OFF;
}
bool scrobble_ready(const struct app *a, int i) {
    struct service *s = account(a, i);
    return s && (s->phase == READY || s->phase == SENDING);
}
bool scrobble_history(const struct app *a, int i) {
    return scrobble_ready(a, i) && account(a, i)->history;
}
bool scrobble_live(const struct app *a, int i) { return scrobble_ready(a, i) && account(a, i)->live; }
const char *scrobble_destination(const struct app *a, int i) {
    return scrobble_ready(a, i) ? account(a, i)->origin : "";
}
static void sharing_status(struct service *s) {
    s->status = s->history ? (s->live ? "On · History and Now Playing" : "On · History")
                           : (s->live ? "On · Now Playing" : "Connected · Sharing off");
}
static uint64_t tag(const struct service *s, int part) { return SC_START + s->index * STRIDE + part; }

// Matches LastFmListen.Observe. A jump in position, idle interval or
// suspended laptop must never count as forward listening time.
enum report_kind scrobble_observe(struct listening_clock *c, const struct app *a, int64_t tick,
                                  int64_t unix_time, bool history, bool live) {
    const struct song *song = &a->current;
    double seconds = a->duration, pos = a->position, speed = a->speed;
    if (!a->have_song || !a->remote || a->offline || a->guest || song->video || song->path ||
        *song->collection || !*song->id || *song->id == '0' || !*song->artist || !*song->name ||
        song->id[strspn(song->id, "0123456789")] || !(seconds > 30 && seconds <= 86400)) {
        *c = (struct listening_clock){0};
        return REPORT_NONE;
    }
    if (strcmp(song->id, c->id) || (c->start && c->position >= seconds - 2 && pos < 1.5)) {
        *c = (struct listening_clock){0};
        COPY(c->id, song->id);
    }
    if (a->pending || !a->playing || !(pos >= 0 && pos <= seconds) || !(speed > 0 && speed <= 4)) {
        c->advancing = false;
        return REPORT_NONE;
    }
    if (!c->start) c->start = unix_time;
    double elapsed = (tick - c->last) / 1000.0, delta = pos - c->position;
    if (c->advancing && delta == 0) return REPORT_NONE;
    bool continuous =
        c->advancing && elapsed > 0 && elapsed <= 4 && delta > 0 && delta <= elapsed * speed + .85;
    c->position = pos;
    c->last = tick;
    c->advancing = true;
    if (!continuous) return REPORT_NONE;
    if (history) c->heard += fmin(delta, elapsed * speed + .1);
    if (live && !c->announced) {
        c->announced = true;
        return REPORT_LIVE;
    }
    if (history && !c->submitted && c->heard >= fmin(240, seconds / 2)) {
        c->submitted = true;
        return REPORT_LISTEN;
    }
    return REPORT_NONE;
}

static const char *field(json_t *obj, const char *key) {
    const char *s = json_string_value(json_object_get(obj, key));
    return s ? s : "";
}
static bool valid_key(const char *key) {
    return strlen(key) == 32 &&
           strspn(key, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789") == 32;
}
static bool endpoint(struct service *s, const char *raw) {
    size_t n = strlen(raw);
    if (!n || n > 512 || strpbrk(raw, "?#@\\") || strpbrk(raw, " \t\n\r")) return false;
    for (const unsigned char *p = (const unsigned char *)raw; *p; ++p)
        if (*p < 32 || *p == 127) return false;
    CURLU *url = curl_url();
    char *host = NULL, *scheme = NULL, *port = NULL;
    bool ok = url && !curl_url_set(url, CURLUPART_URL, raw, CURLU_DISALLOW_USER) &&
              !curl_url_get(url, CURLUPART_HOST, &host, 0) &&
              !curl_url_get(url, CURLUPART_SCHEME, &scheme, 0) &&
              !curl_url_get(url, CURLUPART_PORT, &port, CURLU_DEFAULT_PORT) && atoi(port) &&
              (!strcmp(scheme, "https") ||
               (!strcmp(scheme, "http") &&
                (!strcmp(host, "localhost") || !strcmp(host, "[::1]") || !strcmp(host, "127.0.0.1"))));
    if (ok) {
        int length = snprintf(s->origin, sizeof s->origin, "%s://%s:%s", scheme, host, port);
        ok = length > 0 && (size_t)length < sizeof s->origin;
    }
    curl_free(host);
    curl_free(scheme);
    curl_free(port);
    curl_url_cleanup(url);
    if (!ok) return false;
    while (n && raw[n - 1] == '/') --n;
    snprintf(s->url, sizeof s->url, "%.*s/apis/mlj_1/newscrobble", (int)n, raw);
    return true;
}
static bool parse_account(struct service *s, json_t *data) {
    if (!json_is_object(data)) return false;
    json_t *history = json_object_get(data, "Scrobble"), *live = json_object_get(data, "NowPlaying");
    if ((history && !json_is_boolean(history)) || (live && !json_is_boolean(live)) ||
        (s->index == SC_MALOJA && json_is_true(live)))
        return false;
    // A user-selected file is a source of credentials, never consent to
    // share listening activity, even if the file has both flags turned on.
    s->history = !s->imported && json_is_true(history);
    s->live = !s->imported && json_is_true(live);
    const char *token = field(data, "Token");
    if ((s->index != SC_LASTFM || json_object_get(data, "Service")) &&
        strcmp(field(data, "Service"), names[s->index]))
        return false;
    if (s->index == SC_MALOJA) {
        if (!*token || strlen(token) > 512 || !endpoint(s, field(data, "Destination"))) return false;
        for (const unsigned char *c = (const unsigned char *)token; *c; ++c)
            if (*c <= 32 || *c == 127) return false;
    } else if (s->index == SC_LISTENBRAINZ) {
        if (!*token || strlen(token) > 128) return false;
        for (const unsigned char *c = (const unsigned char *)token; *c; ++c)
            if (*c <= 32 || *c == 127) return false;
        COPY(s->url, "https://api.listenbrainz.org/1/submit-listens");
        COPY(s->origin, "https://api.listenbrainz.org");
    } else {
        // GNU FM uses the desktop client's public application ID as its
        // signature suffix. No Last.fm account fields are used for Libre.fm.
        const char *public_id = "6769726c69652d6d757369632d617070";
        bool libre = s->index == SC_LIBREFM;
        const char *key = libre ? public_id : field(data, "Key");
        const char *secret = libre ? public_id : field(data, "Secret");
        if (!libre) token = field(data, "Session");
        if (!valid_key(key) || !valid_key(secret) || !valid_key(token)) return false;
        COPY(s->key, key);
        COPY(s->secret, secret);
        COPY(s->url, libre ? "https://libre.fm/2.0/" : "https://ws.audioscrobbler.com/2.0/");
        COPY(s->origin, libre ? "https://libre.fm" : "https://ws.audioscrobbler.com");
    }
    COPY(s->session, token);
    return true;
}
static bool form(struct service *s, const struct app *a) {
    const struct song *track = &a->current;
    if (s->index == SC_LISTENBRAINZ) {
        bool live = s->kind == REPORT_LIVE;
        json_t *meta = json_pack("{s:s,s:s}", "artist_name", track->artist, "track_name", track->name);
        if (!meta) return false;
        if (*track->album) json_object_set_new(meta, "release_name", json_string(track->album));
        json_object_set_new(meta, "additional_info",
                            json_pack("{s:i,s:s}", "duration_ms", (int)lround(a->duration * 1000.0),
                                      "media_player", "Pear Music"));
        json_t *item = json_pack("{s:o}", "track_metadata", meta);
        if (!live) json_object_set_new(item, "listened_at", json_integer((json_int_t)s->clock.start));
        json_t *data = json_pack("{s:s,s:[o]}", "listen_type", live ? "playing_now" : "single",
                                 "payload", item);
        if (!data) return false;
        size_t n = json_dumpb(data, s->body, sizeof s->body, JSON_COMPACT);
        json_decref(data);
        if (!n || n >= sizeof s->body) return false;
        s->body[n] = 0;
        return true;
    }
    if (s->index == SC_MALOJA) {
        json_t *data = json_pack("{s:s,s:[s],s:s,s:i,s:I}", "key", s->session, "artists", track->artist,
                                 "title", track->name, "length", (int)lround(a->duration), "time",
                                 (json_int_t)s->clock.start);
        if (!data) return false;
        if (*track->album) json_object_set_new(data, "album", json_string(track->album));
        size_t n = json_dumpb(data, s->body, sizeof s->body, JSON_COMPACT);
        json_decref(data);
        if (!n || n >= sizeof s->body) return false;
        s->body[n] = 0;
        return true;
    }
    char length[24], start[24];
    snprintf(length, sizeof length, "%d", (int)lround(a->duration));
    snprintf(start, sizeof start, "%lld", (long long)s->clock.start);
    // Last.fm signs the ordinally sorted UTF-8 key-value sequence with
    // MD5. format and api_sig are excluded from the signed sequence.
    struct {
        const char *key, *value;
    } fields[] = {{"album", track->album},
                  {"api_key", s->key},
                  {"artist", track->artist},
                  {"duration", length},
                  {"method", s->kind == REPORT_LIVE ? "track.updateNowPlaying" : "track.scrobble"},
                  {"sk", s->session},
                  {"timestamp", s->kind == REPORT_LIVE ? "" : start},
                  {"track", track->name}};
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    bool ok = md && EVP_DigestInit_ex(md, EVP_md5(), NULL);
    size_t n = 0;
    for (size_t i = 0; ok && i < LEN(fields); ++i) {
        const char *key = fields[i].key, *value = fields[i].value;
        if (!*value) continue;
        char *escaped = curl_easy_escape(NULL, value, 0);
        if (!escaped) {
            ok = false;
            break;
        }
        int add = snprintf(s->body + n, sizeof s->body - n, "%s=%s&", key, escaped);
        OPENSSL_cleanse(escaped, strlen(escaped));
        curl_free(escaped);
        ok = add > 0 && (size_t)add < sizeof s->body - n && EVP_DigestUpdate(md, key, strlen(key)) &&
             EVP_DigestUpdate(md, value, strlen(value));
        if (ok) n += (size_t)add;
    }
    unsigned char hash[EVP_MAX_MD_SIZE];
    unsigned size = 0;
    ok = ok && EVP_DigestUpdate(md, s->secret, strlen(s->secret)) &&
         EVP_DigestFinal_ex(md, hash, &size) && size == 16;
    EVP_MD_CTX_free(md);
    if (!ok || n + 60 >= sizeof s->body) return false;
    char *out = s->body + n;
    strcpy(out, "format=json&api_sig=");
    out += strlen(out);
    for (unsigned i = 0; i < size; ++i) snprintf(out + i * 2, 3, "%02x", hash[i]);
    OPENSSL_cleanse(hash, sizeof hash);
    return true;
}
static bool accepted(struct service *s, json_t *data) {
    if (s->index == SC_MALOJA || s->index == SC_LISTENBRAINZ)
        return !strcmp(field(data, "status"), "ok") || !strcmp(field(data, "status"), "success");
    bool history = s->kind == REPORT_LISTEN;
    json_t *node = json_object_get(data, history ? "scrobbles" : "nowplaying");
    node = json_object_get(node, history ? "@attr" : "ignoredMessage");
    json_t *result = json_object_get(node, history ? "accepted" : "code");
    return json_is_integer(result)
               ? json_integer_value(result) == history
               : json_is_string(result) && !strcmp(json_string_value(result), history ? "1" : "0");
}

static void drop(struct service *s, int *fd) {
    if (*fd >= 0 && !ring_close_fd(s->ring, *fd)) close(*fd);
    *fd = -1;
}
static void stop_unlock(struct service *s) {
    if (s->pid > 0) {
        ring_unwatch(s->ring, tag(s, DATA));
        ring_unwatch(s->ring, tag(s, CHILD));
        ring_unwatch(s->ring, tag(s, TIMEOUT));
        if (!s->exited) {
            kill(s->pid, SIGKILL);
            if (!ring_reap(s->ring, s->pid))
                while (waitpid(s->pid, NULL, 0) < 0 && errno == EINTR) {
                }
        }
    }
    s->pid = 0;
    drop(s, &s->pidfd);
    drop(s, &s->fd);
}
static void stop_send(struct service *s) {
    if (s->phase != SENDING) return;
    s->phase = READY;
    if (s->multi && s->easy) curl_multi_remove_handle(s->multi, s->easy);
    if (s->multi) curl_multi_cleanup(s->multi);
    if (s->easy) curl_easy_cleanup(s->easy);
    curl_slist_free_all(s->headers);
    s->easy = NULL;
    s->multi = NULL;
    s->headers = NULL;
    if (s->timer) ring_unwatch(s->ring, tag(s, SC_TIMER));
    s->timer = false;
    for (int i = 0; i < STRIDE - WATCH; ++i) {
        if (s->watch[i].armed) ring_unwatch(s->ring, tag(s, WATCH + i));
        s->watch[i] = (struct watch){.fd = -1};
    }
    OPENSSL_cleanse(s->body, sizeof s->body);
    OPENSSL_cleanse(s->reply, sizeof s->reply);
}
bool scrobble_set(struct app *a, int i, bool history, bool live) {
    if (!scrobble_ready(a, i) || (i == SC_MALOJA && live) ||
        ((a->offline || a->guest) && (history || live)))
        return false;
    struct service *s = account(a, i);
    if (s->phase == SENDING &&
        ((s->kind == REPORT_LIVE && !live) || (s->kind == REPORT_LISTEN && !history)))
        stop_send(s);
    if (history != s->history) {
        // Never count progress heard before opting in or after revocation.
        // Keep the sent flags so toggling cannot duplicate a submission.
        s->clock.heard = 0;
        s->clock.start = 0;
        s->clock.advancing = false;
    }
    s->history = history;
    s->live = live;
    sharing_status(s);
    a->dirty = true;
    return true;
}
static void disable(struct service *s, const char *status) {
    if (s->phase == UNLOCK) stop_unlock(s);
    stop_send(s);
    int index = s->index;
    struct ring *ring = s->ring;
    struct listening_clock clock = s->clock;
    OPENSSL_cleanse(s, sizeof *s);
    s->ring = ring;
    s->index = index;
    s->status = status;
    s->pidfd = s->fd = -1;
    COPY(s->clock.id, clock.id);
    s->clock.announced = clock.announced;
    s->clock.submitted = clock.submitted;
}

// Read only the requested Pear account, and only after a click. A
// missing, paused or linked desktop marker cannot cause keyring access.
static const char *scope(int index) {
    const char *config = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    if (!config || *config != '/') config = NULL;
    if (!config && (!home || *home != '/')) return NULL;
    char path[PATH_MAX];
    int n = snprintf(path, sizeof path, "%s%s/pear-music", config ? config : home,
                     config ? "" : "/.config");
    struct stat st;
    if (n < 1 || n >= PATH_MAX - 48 || lstat(path, &st) || !S_ISDIR(st.st_mode) ||
        st.st_uid != getuid() || (st.st_mode & 0022))
        return NULL;
    snprintf(path + n, sizeof path - n, "/%s-keyring.v2", scopes[index]);
    const char *app = "pear-music";
    if (lstat(path, &st)) {
        if (errno != ENOENT) return NULL;
        path[strlen(path) - 3] = 0;
        if (lstat(path, &st)) return NULL;
        app = "girlie-music";
    }
    return S_ISREG(st.st_mode) && st.st_uid == getuid() && !st.st_size ? app : NULL;
}
// Confine file access to the helper. Names never go on a command line.
// openat2 rejects symlinks anywhere along the path. Validate the actual
// descriptor, including mode, before reading the first credential byte.
static int result_of(struct ring *r) {
    int result;
    uint64_t id;
    bool more;
    return ring_next(r, &id, &result, &more, true) == 1 && id == 1 && !more ? result : -1;
}
static bool read_private(const char *path) {
    if (prctl(PR_SET_DUMPABLE, 0, 0, 0, 0)) return false;
    struct ring *r = ring_open(false);
    if (!r) return false;
    int fd = ring_open_local(r, path, false, 1) ? result_of(r) : -1;
    struct stat st;
    char data[8193];
    bool ok = fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == getuid() &&
              st.st_nlink == 1 && ((st.st_mode & 07777) == 0600 || (st.st_mode & 07777) == 0400) &&
              st.st_size > 0 && st.st_size < (off_t)sizeof data;
    size_t used = 0;
    while (ok) {
        int n = ring_read_fd(r, fd, data + used, (unsigned)(sizeof data - used), 1) ? result_of(r) : -1;
        if (!n) break;
        if (n < 0 || (size_t)n >= sizeof data - used) {
            ok = false;
            break;
        }
        used += (size_t)n;
    }
    if (fd >= 0) close(fd);
    ring_close(r);
    ok = ok && used == (size_t)st.st_size && send(1, data, used, MSG_NOSIGNAL) == (ssize_t)used;
    OPENSSL_cleanse(data, sizeof data);
    return ok;
}
static bool unlock(struct service *s, const char *app, const char *source) {
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair)) return false;
    s->imported = source != NULL;
    // Arguments contain only public names. The helper's stdout goes over
    // the private socket and stderr cannot reach the journal.
    char *args[] = {
        "secret-tool", "lookup", "application", (char *)app, "service", (char *)scopes[s->index], NULL};
    struct ring *ring = s->ring;
    pid_t parent = getpid();
    struct clone_args opts = {
        .flags = CLONE_PIDFD, .pidfd = (uintptr_t)&s->pidfd, .exit_signal = SIGCHLD};
    long child = pear_syscall6(SYS_clone3, (long)&opts, sizeof opts, 0, 0, 0, 0);
    if (!child) {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != parent || dup2(pair[1], 1) < 0 ||
            pear_syscall6(SYS_close_range, 2, UINT_MAX, 0, 0, 0, 0) < 0)
            _exit(125);
        close(0);
        ring_pin_worker(ring);
        if (source) _exit(read_private(source) ? 0 : 1);
        execv("/usr/bin/secret-tool", args);
        _exit(127);
    }
    close(pair[1]);
    s->fd = pair[0];
    s->phase = UNLOCK;
    if (child < 0) return false;
    s->pid = (pid_t)child;
    s->status = source ? "Reading private account file…" : "Unlocking desktop account…";
    return ring_recv(ring, s->fd, tag(s, DATA)) &&
           ring_watch(ring, s->pidfd, POLLIN, tag(s, CHILD), false) &&
           ring_timeout(ring, 25000, tag(s, TIMEOUT), false);
}
static bool ensure(struct app *a, int i) {
    if (i < 0 || i >= SC_SERVICES || !a->ring || a->guest || a->offline) return false;
    if (!a->scrobble) {
        struct area arena = area_new(sizeof(struct scrobble), true);
        if (!arena.base) return false;
        a->scrobble = arena.base;
        a->scrobble->arena = arena;
        a->scrobble->oauth_listen = a->scrobble->oauth_client = -1;
        for (int j = 0; j < SC_SERVICES; ++j) {
            struct service *s = account(a, j);
            s->ring = a->ring;
            s->index = j;
            s->pidfd = s->fd = -1;
        }
    }
    a->dirty = true;
    return true;
}
bool scrobble_import(struct app *a, int i, const char *path) {
    if (!ensure(a, i)) return false;
    struct service *s = account(a, i);
    if (s->phase != OFF) return false;
    if (!path || *path != '/' || strnlen(path, PATH_MAX) >= PATH_MAX) {
        s->status = "Off · Choose an absolute path";
        return false;
    }
    char source[PATH_MAX];
    COPY(source, path);
    if (!unlock(s, NULL, source)) {
        disable(s, "Off · Cannot read the private account file");
        return false;
    }
    return true;
}
bool scrobble_toggle(struct app *a, int i) {
    if (!ensure(a, i)) return false;
    struct service *s = account(a, i);
    if (s->phase != OFF) {
        disable(s, NULL);
        return true;
    }
    const char *app = scope(i);
    if (!app) {
        s->status = "Off · Connect a saved account or import a private file";
        return false;
    }
    if (!unlock(s, app, NULL)) {
        disable(s, "Off · Desktop keyring unavailable");
        return false;
    }
    return true;
}
static bool unlocked(struct service *s, int kind, int result, bool more) {
    if (kind == DATA) {
        if (result < 0) goto failure;
        if (!result)
            s->eof = true;
        else {
            void *chunk = (void *)ring_data(s->ring);
            if (!chunk) goto failure;
            bool fits = (size_t)result <= 8192 - s->used;
            if (fits) memcpy(s->reply + s->used, chunk, (size_t)result);
            OPENSSL_cleanse(chunk, (size_t)result);
            if (!fits || (!more && !ring_recv(s->ring, s->fd, tag(s, DATA)))) goto failure;
            s->used += (size_t)result;
        }
    } else if (kind == CHILD) {
        int status = 0;
        pid_t pid;
        do pid = waitpid(s->pid, &status, WNOHANG);
        while (pid < 0 && errno == EINTR);
        s->exited = pid != 0;
        if (pid != s->pid || !WIFEXITED(status) || WEXITSTATUS(status)) goto failure;
    } else if (kind == TIMEOUT)
        goto failure;
    if (!(s->exited && s->eof)) return false;
    stop_unlock(s);
    json_t *obj = json_loadb(s->reply, s->used, JSON_REJECT_DUPLICATES, NULL);
    bool ok = parse_account(s, obj);
    json_decref(obj);
    OPENSSL_cleanse(s->reply, sizeof s->reply);
    if (!ok) {
        disable(s, "Off · Check account fields and selected service");
        return true;
    }
    s->phase = READY;
    sharing_status(s);
    return true;
failure:
    disable(s, s->imported ? "Off · Use your own private JSON file (0600 or 0400)"
                           : "Off · Could not unlock the desktop account");
    return true;
}

// Each service has its own isolated transfer and can be cancelled without
// affecting the public catalog, other services, or the player.
static int timer(CURLM *multi, long ms, void *arg) {
    (void)multi;
    struct service *s = arg;
    if (s->timer) ring_unwatch(s->ring, tag(s, SC_TIMER));
    s->timer = false;
    if (ms < 0 || s->phase != SENDING) return 0;
    s->timer = ring_timeout(s->ring, ms > 12000 ? 12000 : ms ? (unsigned)ms : 1, tag(s, SC_TIMER), false);
    return s->timer ? 0 : -1;
}
static int sock(CURL *easy, curl_socket_t fd, int what, void *arg, void *cookie) {
    (void)easy;
    (void)cookie;
    struct service *s = arg;
    int slot = -1;
    for (int i = 0; i < STRIDE - WATCH; ++i) {
        if (s->watch[i].fd == fd) {
            slot = i;
            break;
        }
        if (s->watch[i].fd < 0) slot = i;
    }
    if (slot < 0) return -1;
    struct watch *w = s->watch + slot;
    if (w->armed) ring_unwatch(s->ring, tag(s, WATCH + slot));
    *w = (struct watch){.fd = -1};
    if (s->phase != SENDING || what == CURL_POLL_REMOVE || what == CURL_POLL_NONE) return 0;
    w->fd = fd;
    w->mask = (what & CURL_POLL_IN ? POLLIN : 0) | (what & CURL_POLL_OUT ? POLLOUT : 0);
    w->armed = ring_watch(s->ring, fd, w->mask, tag(s, WATCH + slot), false);
    return w->armed ? 0 : -1;
}
static size_t collect(char *ptr, size_t size, size_t n, void *arg) {
    struct service *s = arg;
    if (!size || n > (sizeof s->reply - s->used) / size) return 0;
    memcpy(s->reply + s->used, ptr, size * n);
    s->used += size * n;
    return size * n;
}
static bool start_send(struct service *s, const struct app *a, enum report_kind kind) {
    s->phase = SENDING;
    s->kind = kind;
    s->used = 0;
    for (int i = 0; i < STRIDE - WATCH; ++i) s->watch[i].fd = -1;
    if (!form(s, a) || !(s->multi = curl_multi_init()) || !(s->easy = curl_easy_init())) return false;
    if (s->index == SC_MALOJA) {
        s->headers = curl_slist_append(NULL, "Content-Type: application/json");
        if (!s->headers || curl_easy_setopt(s->easy, CURLOPT_HTTPHEADER, s->headers)) return false;
    } else if (s->index == SC_LISTENBRAINZ) {
        char auth[200];
        snprintf(auth, sizeof auth, "Authorization: Token %s", s->session);
        s->headers = curl_slist_append(NULL, "Content-Type: application/json");
        s->headers = curl_slist_append(s->headers, auth);
        OPENSSL_cleanse(auth, sizeof auth);
        if (!s->headers || curl_easy_setopt(s->easy, CURLOPT_HTTPHEADER, s->headers)) return false;
    }
    const char *proxy = "";
    if (a->controls && a->controls->view.proxy_url[0] &&
        !strstr(s->url, "://127.0.0.1") && !strstr(s->url, "://localhost"))
        proxy = a->controls->view.proxy_url;
    if (curl_multi_setopt(s->multi, CURLMOPT_SOCKETFUNCTION, sock) ||
        curl_multi_setopt(s->multi, CURLMOPT_SOCKETDATA, s) ||
        curl_multi_setopt(s->multi, CURLMOPT_TIMERFUNCTION, timer) ||
        curl_multi_setopt(s->multi, CURLMOPT_TIMERDATA, s) ||
        curl_easy_setopt(s->easy, CURLOPT_URL, s->url) ||
        curl_easy_setopt(s->easy, CURLOPT_PROTOCOLS_STR,
                         s->index == SC_MALOJA ? "https,http" : "https") ||
        curl_easy_setopt(s->easy, CURLOPT_FOLLOWLOCATION, 0L) ||
        curl_easy_setopt(s->easy, CURLOPT_PROXY, proxy) ||
        curl_easy_setopt(s->easy, CURLOPT_USERAGENT, "PearMusic/1.0") ||
        curl_easy_setopt(s->easy, CURLOPT_NOSIGNAL, 1L) ||
        curl_easy_setopt(s->easy, CURLOPT_TIMEOUT_MS, 12000L) ||
        curl_easy_setopt(s->easy, CURLOPT_WRITEFUNCTION, collect) ||
        curl_easy_setopt(s->easy, CURLOPT_WRITEDATA, s) ||
        curl_easy_setopt(s->easy, CURLOPT_POSTFIELDS, s->body) ||
        curl_multi_add_handle(s->multi, s->easy))
        return false;
    return true;
}
static bool sent(struct service *s, int part, int result) {
    int mask = 0, fd = CURL_SOCKET_TIMEOUT, running;
    struct watch *w = NULL;
    if (part == SC_TIMER)
        s->timer = false;
    else if (part >= WATCH && part < STRIDE) {
        w = s->watch + part - WATCH;
        w->armed = false;
        fd = w->fd;
        if (result < 0 || (result & (POLLHUP | POLLERR))) mask |= CURL_CSELECT_ERR;
        if (result & POLLIN) mask |= CURL_CSELECT_IN;
        if (result & POLLOUT) mask |= CURL_CSELECT_OUT;
    } else
        return false;
    if (curl_multi_socket_action(s->multi, fd, mask, &running) != CURLM_OK) goto failure;
    if (w && w->fd == fd && !w->armed) {
        w->armed = ring_watch(s->ring, fd, w->mask, tag(s, part), false);
        if (!w->armed) goto failure;
    }
    if (running) return false;
    int queued;
    CURLMsg *msg = curl_multi_info_read(s->multi, &queued);
    long status = 0;
    if (!msg || msg->msg != CURLMSG_DONE || msg->data.result != CURLE_OK ||
        curl_easy_getinfo(s->easy, CURLINFO_RESPONSE_CODE, &status) || status < 200 || status >= 300)
        goto failure;
    json_t *data = json_loadb(s->reply, s->used, JSON_REJECT_DUPLICATES, NULL);
    bool ok = accepted(s, data);
    json_decref(data);
    if (!ok) goto failure;
    stop_send(s);
    s->status = s->kind == REPORT_LIVE ? "On · Now Playing updated" : "On · Scrobble accepted";
    return true;
failure:
    stop_send(s);
    s->status = "On · Last submission failed. No automatic retry";
    return true;
}
static void oauth_stop(struct app *a) {
    struct scrobble *sc = a->scrobble;
    if (!sc) return;
    if (sc->oauth_client >= 0) {
        ring_unwatch(a->ring, SC_OAUTH_START + 1);
        close(sc->oauth_client);
        sc->oauth_client = -1;
    }
    if (sc->oauth_listen >= 0) {
        ring_unwatch(a->ring, SC_OAUTH_START);
        close(sc->oauth_listen);
        sc->oauth_listen = -1;
    }
    if (sc->oauth_timer) {
        ring_unwatch(a->ring, SC_OAUTH_START + 2);
        sc->oauth_timer = false;
    }
    OPENSSL_cleanse(sc->oauth_nonce, sizeof sc->oauth_nonce);
}

static bool oauth_handle(struct app *a, uint64_t token, int res) {
    struct scrobble *sc = a->scrobble;
    if (!sc) return false;
    if (token == SC_OAUTH_START + 2) {
        sc->oauth_timer = false;
        oauth_stop(a);
        COPY(sc->oauth_status, "Browser login timed out.");
        return true;
    }
    if (token == SC_OAUTH_START) {
        if (res >= 0 && sc->oauth_listen >= 0 && sc->oauth_client < 0) {
            int cfd = accept4(sc->oauth_listen, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (cfd >= 0) {
                sc->oauth_client = cfd;
                ring_recv(a->ring, cfd, SC_OAUTH_START + 1);
            }
        }
        return true;
    }
    if (token == SC_OAUTH_START + 1 && sc->oauth_client >= 0) {
        if (res > 0 && ring_data(a->ring)) {
            char req[2048];
            size_t n = (size_t)res < sizeof req - 1 ? (size_t)res : sizeof req - 1;
            memcpy(req, ring_data(a->ring), n);
            req[n] = 0;
            bool ok_mode = !strcasestr(req, "sec-fetch-mode:") ||
                           strcasestr(req, "sec-fetch-mode: navigate");
            char expected[96];
            snprintf(expected, sizeof expected, "GET /callback/%s/%s",
                     scopes[sc->oauth_service], sc->oauth_nonce);
            const char *tok = strstr(req, "token=");
            if (ok_mode && strlen(req) >= strlen(expected) &&
                CRYPTO_memcmp(req, expected, strlen(expected)) == 0 && tok) {
                tok += 6;
                char value[129] = {0};
                size_t k = 0;
                while (tok[k] && tok[k] != '&' && tok[k] != ' ' && tok[k] != '\r' && k < 128)
                    value[k] = tok[k], k++;
                if (k > 0) {
                    struct service *s = &sc->accounts[sc->oauth_service];
                    COPY(s->session, value);
                    if (sc->oauth_service == SC_LISTENBRAINZ) {
                        COPY(s->url, "https://api.listenbrainz.org/1/submit-listens");
                        COPY(s->origin, "https://api.listenbrainz.org");
                    }
                    s->phase = READY;
                    s->history = true;
                    s->live = true;
                    sharing_status(s);
                    COPY(sc->oauth_status, "Browser login connected.");
                    static const char html[] =
                        "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nConnection: close\r\n\r\n"
                        "<html><body><h3>Pear Music connected. You may close this tab.</h3></body></html>";
                    (void)send(sc->oauth_client, html, sizeof html - 1, MSG_NOSIGNAL);
                    OPENSSL_cleanse(value, sizeof value);
                    oauth_stop(a);
                    return true;
                }
            }
            static const char bad[] = "HTTP/1.1 403 Forbidden\r\nConnection: close\r\n\r\nNot waiting for auth";
            (void)send(sc->oauth_client, bad, sizeof bad - 1, MSG_NOSIGNAL);
        }
        oauth_stop(a);
        COPY(sc->oauth_status, "Invalid browser callback.");
        return true;
    }
    return false;
}

const char *scrobble_oauth_status(const struct app *a) {
    return a->scrobble && a->scrobble->oauth_status[0] ? a->scrobble->oauth_status : "";
}

bool scrobble_oauth_start(struct app *a, int i) {
    if (!ensure(a, i) || i == SC_MALOJA) return false;
    struct scrobble *sc = a->scrobble;
    oauth_stop(a);
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t alen = sizeof addr;
    if (bind(fd, (const struct sockaddr *)&addr, sizeof addr) || listen(fd, 2) ||
        getsockname(fd, (struct sockaddr *)&addr, &alen)) {
        close(fd);
        return false;
    }
    unsigned char raw[16];
    if (getrandom(raw, sizeof raw, 0) != sizeof raw) {
        close(fd);
        return false;
    }
    for (int k = 0; k < 16; k++) snprintf(sc->oauth_nonce + k * 2, 3, "%02x", raw[k]);
    sc->oauth_listen = fd;
    sc->oauth_client = -1;
    sc->oauth_service = i;
    sc->oauth_port = ntohs(addr.sin_port);
    if (!ring_watch(a->ring, fd, POLLIN, SC_OAUTH_START, false) ||
        !(sc->oauth_timer = ring_timeout(a->ring, 300000, SC_OAUTH_START + 2, false))) {
        oauth_stop(a);
        return false;
    }
    char url[256];
    if (i == SC_LISTENBRAINZ)
        snprintf(url, sizeof url, "https://listenbrainz.org/settings/");
    else if (i == SC_LIBREFM)
        snprintf(url, sizeof url, "https://libre.fm/api/auth/?cb=http://127.0.0.1:%u/callback/librefm/%s",
                 sc->oauth_port, sc->oauth_nonce);
    else
        snprintf(url, sizeof url, "https://www.last.fm/api/auth/?cb=http://127.0.0.1:%u/callback/lastfm/%s",
                 sc->oauth_port, sc->oauth_nonce);
    snprintf(sc->oauth_status, sizeof sc->oauth_status, "Waiting for browser callback on 127.0.0.1:%u",
             sc->oauth_port);
    pid_t pid = fork();
    if (!pid) {
        char *const argv[] = {"/usr/bin/xdg-open", url, NULL};
        execv(argv[0], argv);
        _exit(127);
    }
    if (pid > 0) (void)ring_reap(a->ring, pid);
    return true;
}

bool scrobble_event(struct app *a, uint64_t token, int result, bool more) {
    (void)more;
    if (token >= SC_OAUTH_START && token < SC_OAUTH_END) return oauth_handle(a, token, result);
    if (token < SC_START || token >= SC_END) return false;
    unsigned part = (unsigned)(token - SC_START);
    struct service *s = account(a, part / STRIDE);
    if (!s) return false;
    bool changed = s->phase == UNLOCK ? unlocked(s, part % STRIDE, result, more)
                                      : s->phase == SENDING && sent(s, part % STRIDE, result);
    if (changed) a->dirty = true;
    return changed;
}
void scrobble_update(struct app *a) {
    if (!a->scrobble) return;
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return;
    for (int i = 0; i < SC_SERVICES; ++i) {
        struct service *s = account(a, i);
        if ((s->phase != READY && s->phase != SENDING) || (!s->live && !s->history)) continue;
        if (s->phase == SENDING) {
            if (!a->playing) s->clock.advancing = false;
            continue;
        }
        enum report_kind kind = scrobble_observe(
            &s->clock, a, now.tv_sec * 1000 + now.tv_nsec / 1000000, time(NULL), s->history, s->live);
        if (kind != REPORT_NONE && !start_send(s, a, kind)) {
            stop_send(s);
            s->status = "On · Could not submit this play";
            a->dirty = true;
        }
    }
}
void scrobble_close(struct app *a) {
    if (!a->scrobble) return;
    for (int i = 0; i < SC_SERVICES; ++i) disable(account(a, i), NULL);
    oauth_stop(a);
    struct area arena = a->scrobble->arena;
    OPENSSL_cleanse(arena.base, arena.size);
    area_free(&arena);
    a->scrobble = NULL;
}

// Deterministic compatibility checks, linked only by tests/scrobble.c.
// Never load an account or contact a service in this path.
bool scrobble_check(void) {
    static struct app a;
    struct service s = {.index = SC_LASTFM, .kind = REPORT_LISTEN, .clock.start = 711};
    a.duration = 300;
    COPY(a.current.album, "Alpha");
    COPY(a.current.name, "Test Song");
    COPY(a.current.artist, "A&B");
    char key[33] = {0}, token[33] = {0}, secret[33] = {0};
    memset(key, 'K', 32);
    memset(token, 'S', 32);
    memset(secret, 'X', 32);
    json_t *record =
        json_pack("{s:s,s:s,s:s,s:b}", "Key", key, "Session", token, "Secret", secret, "Scrobble", 1);
    bool ok = parse_account(&s, record) && form(&s, &a) &&
              strstr(s.body, "api_sig=3305f1ed7e14634dcec8253cc0bb9575") &&
              strstr(s.body, "artist=A%26B&") && !strstr(s.body, secret);
    json_decref(record);
    json_t *reply = json_loads("{\"scrobbles\":{\"@attr\":{\"accepted\":1}}}", 0, NULL);
    ok = ok && accepted(&s, reply);
    json_decref(reply);
    s.index = SC_MALOJA;
    record = json_pack("{s:s,s:s,s:s,s:b}", "Token", "fake", "Service", "Maloja", "Destination",
                       "http://127.0.0.1:42010/base/", "Scrobble", 1);
    ok = ok && parse_account(&s, record) && form(&s, &a) &&
         !strcmp(s.url, "http://127.0.0.1:42010/base/apis/mlj_1/newscrobble") &&
         !endpoint(&s, "http://example.org") && !endpoint(&s, "https://user@example.org") &&
         !endpoint(&s, "https://localhost/?target=x");
    json_decref(record);
    record = json_loads(s.body, 0, NULL);
    ok = ok && !strcmp(field(record, "title"), a.current.name) &&
         json_integer_value(json_object_get(record, "time")) == 711;
    json_decref(record);
    record = json_pack("{s:s,s:s,s:b}", "Token", token, "Service", "Libre.fm", "NowPlaying", 1);
    s.index = SC_LIBREFM;
    s.kind = REPORT_LIVE;
    ok = ok && parse_account(&s, record) && !s.history && s.live && form(&s, &a) &&
         !strcmp(s.url, "https://libre.fm/2.0/") && !strstr(s.body, "timestamp=") &&
         !strstr(s.body, key);
    json_decref(record);
    s.index = SC_LISTENBRAINZ;
    s.kind = REPORT_LISTEN;
    record = json_pack("{s:s,s:s,s:b,s:b}", "Token", "lb-test-token", "Service", "ListenBrainz",
                       "Scrobble", 1, "NowPlaying", 1);
    ok = ok && parse_account(&s, record) && form(&s, &a) &&
         !strcmp(s.url, "https://api.listenbrainz.org/1/submit-listens") &&
         strstr(s.body, "\"listen_type\":\"single\"") && strstr(s.body, "Test Song");
    json_decref(record);
    reply = json_loads("{\"status\":\"ok\"}", 0, NULL);
    ok = ok && accepted(&s, reply);
    json_decref(reply);
    s.kind = REPORT_LIVE;
    ok = ok && form(&s, &a) && strstr(s.body, "\"listen_type\":\"playing_now\"");
    return ok;
}
