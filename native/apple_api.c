// SPDX-License-Identifier: GPL-3.0-only
#include "apple_api.h"
#include "firefox.h"
#include "sys.h"
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <openssl/pem.h>
#include <openssl/ecdsa.h>
#include <time.h>
#include <linux/sched.h>
#include <openssl/crypto.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>

enum { DATA = APPLE_START, CHILD, TIMEOUT, MAX_TOKEN = 16384 };
enum phase { OFF, UNLOCK, IMPORT, VALIDATE, STORE, READY };
struct source {
    char developer[PATH_MAX], user[PATH_MAX], team[11], kid[11];
    bool sign;
};
struct apple_api {
    struct area arena;
    struct ring *ring;
    const char *status;
    enum phase phase;
    bool eof, exited, personal, rejected;
    unsigned pending;
    pid_t pid;
    int fd, pidfd;
    int marker_dir;
    char temporary[80], market[3];
    size_t used;
    char reply[12 * MAX_TOKEN + 16];
    char developer[MAX_TOKEN + 32], user[MAX_TOKEN + 32];
    struct curl_slist catalog, library, token;
    char fallback[2][1280], route[176];
    unsigned offset;
    void (*done)(void *, json_t *);
    void *opaque;
    struct area response;
};
const char *apple_api_status(const struct app *a) {
    return a->api && a->api->status ? a->api->status : "Off · Public catalog and Firefox";
}
bool apple_api_enabled(const struct app *a) {
    return a->api && a->api->phase != OFF && !a->api->rejected;
}

// DesktopSecret saves exactly [developer, user]. Decode its JSON strings
// directly in the non-dumpable arena so even escaped credentials don't leave
// a second copy on the general-purpose heap. Only visible ASCII is legal in
// AppleApi's header values.
static bool eat(const char **p, char symbol) {
    *p += strspn(*p, " \t\r\n");
    if (**p != symbol) return false;
    ++*p;
    return true;
}
static bool token(const char **p, char *dest) {
    if (!eat(p, '"')) return false;
    size_t len = 0;
    while (**p != '"') {
        unsigned c = (unsigned char)*(*p)++;
        if (c == '\\') {
            c = (unsigned char)*(*p)++;
            if (c == 'u') {
                c = 0;
                for (int i = 0; i < 4; i++) {
                    unsigned d = (unsigned char)*(*p)++;
                    if (d >= '0' && d <= '9')
                        c = c * 16 + (d - '0');
                    else if ((d | 32) >= 'a' && (d | 32) <= 'f')
                        c = c * 16 + ((d | 32) - 'a' + 10);
                    else
                        return false;
                }
            } else if (c != '/' && c != '\\' && c != '"')
                return false;
        }
        if (c < '!' || c > '~' || len >= MAX_TOKEN) return false;
        dest[len++] = (char)c;
    }
    ++*p;
    dest[len] = 0;
    return true;
}
static bool parse_account(struct apple_api *s) {
    static const char auth[] = "Authorization: Bearer ", user[] = "Music-User-Token: ";
    memcpy(s->developer, auth, sizeof auth);
    memcpy(s->user, user, sizeof user);
    const char *p = s->reply;
    if (s->used >= sizeof s->reply || memchr(p, 0, s->used)) return false;
    s->reply[s->used] = 0;
    if (!eat(&p, '[') || !token(&p, s->developer + sizeof auth - 1) || !s->developer[sizeof auth - 1] ||
        !eat(&p, ',') || !token(&p, s->user + sizeof user - 1) || !eat(&p, ']') ||
        p[strspn(p, " \t\r\n")])
        return false;
    s->personal = s->user[sizeof user - 1] != 0;
    // libcurl borrows these lists. Never attach the Music User Token to a
    // catalog search or any public URL, even if both run concurrently.
    s->catalog = (struct curl_slist){s->developer, NULL};
    s->token = (struct curl_slist){s->user, NULL};
    s->library = (struct curl_slist){s->developer, s->personal ? &s->token : NULL};
    return true;
}
static void drop(struct apple_api *s, int *fd) {
    if (*fd >= 0 && !ring_close_fd(s->ring, *fd)) close(*fd);
    *fd = -1;
}
static void stop_unlock(struct apple_api *s) {
    if (s->pid > 0) {
        ring_unwatch(s->ring, DATA);
        ring_unwatch(s->ring, CHILD);
        ring_unwatch(s->ring, TIMEOUT);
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
// Read and sign only in a short-lived, non-dumpable helper. The parent
// receives the resulting tokens, never the signing key. No shell, command
// line, environment variable, or temporary file transports a credential.
static bool id_ok(const char *value) {
    return value && strlen(value) == 10 && strspn(value, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") == 10;
}
static int file_result(struct ring *ring) {
    int result;
    uint64_t tag;
    bool more;
    return ring_next(ring, &tag, &result, &more, true) == 1 && tag == 1 && !more ? result : -1;
}
static bool read_source(struct ring *ring, const char *path, char *dst, size_t cap) {
    if (!ring_open_local(ring, path, false, 1)) return false;
    int fd = file_result(ring);
    if (fd < 0) return false;
    struct stat st;
    size_t n = 0;
    bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == getuid() && !(st.st_mode & 0022) &&
              st.st_size > 0 && (uintmax_t)st.st_size < cap;
    // Read through EOF and reject even a single byte of growth or truncation.
    while (ok) {
        if (!ring_read_fd(ring, fd, dst + n, (unsigned)(cap - n), 1)) {
            ok = false;
            break;
        }
        int count = file_result(ring);
        if (!count) break;
        if (count < 0 || (size_t)count >= cap - n) {
            ok = false;
            break;
        }
        n += (size_t)count;
    }
    close(fd);
    if (!ok || n != (size_t)st.st_size || memchr(dst, 0, n)) return false;
    if (n && dst[n - 1] == '\n') --n;
    if (n && dst[n - 1] == '\r') --n;
    dst[n] = 0;
    return n > 0;
}
static bool token_file(struct ring *r, const char *path, char *dst) {
    if (!read_source(r, path, dst, MAX_TOKEN + 3) || strlen(dst) > MAX_TOKEN) return false;
    for (const unsigned char *p = (const unsigned char *)dst; *p; p++)
        if (*p < '!' || *p > '~') return false;
    return true;
}
// All inputs to this encoder are fixed-size fields or a 64-byte signature.
static size_t encode64(char *dest, const unsigned char *src, int n) {
    size_t len = (size_t)EVP_EncodeBlock((unsigned char *)dest, src, n);
    while (len && dest[len - 1] == '=') --len;
    for (size_t i = 0; i < len; i++) {
        if (dest[i] == '+')
            dest[i] = '-';
        else if (dest[i] == '/')
            dest[i] = '_';
    }
    dest[len] = 0;
    return len;
}
static int no_password(char *buffer, int size, int rw, void *data) {
    (void)buffer;
    (void)size;
    (void)rw;
    (void)data;
    return -1;
}
static bool sign_token(struct ring *r, const struct source *in, char *dest) {
    char pem[8193];
    if (!read_source(r, in->developer, pem, sizeof pem)) return false;
    BIO *bio = BIO_new_mem_buf(pem, -1);
    EVP_PKEY *key = bio ? PEM_read_bio_PrivateKey(bio, NULL, no_password, NULL) : NULL;
    BIO_free(bio);
    OPENSSL_cleanse(pem, sizeof pem);
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    ECDSA_SIG *parsed = NULL;
    bool ok = false;
    char group[64];
    long long now = (long long)time(NULL);
    if (now <= 0 || !ctx || !key || !EVP_PKEY_is_a(key, "EC") ||
        !EVP_PKEY_get_group_name(key, group, sizeof group, NULL) ||
        (strcmp(group, "prime256v1") && strcmp(group, "P-256")))
        goto out;
    unsigned char header[64], payload[128];
    int h = snprintf((char *)header, sizeof header, "{\"alg\":\"ES256\",\"kid\":\"%s\"}", in->kid);
    int p = snprintf((char *)payload, sizeof payload, "{\"iss\":\"%s\",\"iat\":%lld,\"exp\":%lld}",
                     in->team, now, now + 30 * 86400);
    if (h < 1 || h >= (int)sizeof header || p < 1 || p >= (int)sizeof payload) goto out;
    size_t n = encode64(dest, header, h);
    dest[n++] = '.';
    n += encode64(dest + n, payload, p);
    unsigned char signature[128], raw[64];
    size_t length = sizeof signature;
    if (EVP_DigestSignInit(ctx, NULL, EVP_sha256(), NULL, key) != 1 ||
        EVP_DigestSign(ctx, signature, &length, (const unsigned char *)dest, n) != 1)
        goto out;
    // OpenSSL emits DER. JWT ES256 expects the fixed-width r || s form.
    const unsigned char *cursor = signature;
    parsed = d2i_ECDSA_SIG(NULL, &cursor, (long)length);
    if (!parsed || cursor != signature + length ||
        BN_bn2binpad(ECDSA_SIG_get0_r(parsed), raw, 32) != 32 ||
        BN_bn2binpad(ECDSA_SIG_get0_s(parsed), raw + 32, 32) != 32)
        goto out;
    dest[n++] = '.';
    encode64(dest + n, raw, sizeof raw);
    ok = true;
out:
    ECDSA_SIG_free(parsed);
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(key);
    return ok;
}
static bool prepare_import(const struct source *in) {
    struct ring *r = ring_open(false);
    if (!r) return false;
    char dev[MAX_TOKEN + 3], user[MAX_TOKEN + 3] = {0};
    bool ok = in->sign ? sign_token(r, in, dev) : token_file(r, in->developer, dev);
    if (ok && *in->user) ok = token_file(r, in->user, user);
    ring_close(r);
    // Refuse accidental selection of another plaintext file as a developer
    // token. Authentication itself is checked by Apple's storefront API.
    if (!ok) return false;
    const char *p = dev;
    for (int i = 0; i < 3; i++) {
        size_t n = strspn(p, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_");
        if (!n || n % 4 == 1 || p[n] != (i < 2 ? '.' : '\0')) return false;
        p += n + (i < 2);
    }
    json_t *pair = json_pack("[s,s]", dev, user);
    OPENSSL_cleanse(dev, sizeof dev);
    OPENSSL_cleanse(user, sizeof user);
    if (!pair) return false;
    char *json = json_dumps(pair, JSON_COMPACT);
    json_decref(pair);
    if (!json) return false;
    size_t n = strlen(json);
    ok = send(1, json, n, MSG_NOSIGNAL) == (ssize_t)n;
    OPENSSL_cleanse(json, n);
    free(json);
    return ok;
}
// The marker is empty and carries no credentials. Stage it exclusively
// before the first save and publish only when secret-tool succeeds. Existing
// markers (including migrated Girlie entries) are never rewritten.
static void clear_marker(struct apple_api *s) {
    if (s->marker_dir >= 0) {
        if (*s->temporary) unlinkat(s->marker_dir, s->temporary, 0);
        close(s->marker_dir);
        s->marker_dir = -1;
    }
    s->temporary[0] = 0;
}
static const char *scope(struct apple_api *s, bool save) {
    const char *config = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    if (!config || *config != '/') config = NULL;
    if (!config && (!home || *home != '/')) return NULL;
    char path[PATH_MAX];
    int n = snprintf(path, sizeof path, "%s%s", config ? config : home, config ? "" : "/.config");
    if (n < 1 || n >= PATH_MAX - 16) return NULL;
    if (save && mkdir(path, 0700) && errno != EEXIST) return NULL;
    memcpy(path + n, "/pear-music", sizeof "/pear-music");
    if (save && mkdir(path, 0700) && errno != EEXIST) return NULL;
    int dir = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY);
    if (dir < 0) return NULL;
    struct stat st;
    const char *app = NULL;
    if (fstat(dir, &st) || st.st_uid != getuid() || (st.st_mode & 0022)) goto out;
    const char *markers[] = {"api-keyring.v2", "api-keyring"};
    for (unsigned i = 0; i < LEN(markers); i++) {
        if (!fstatat(dir, markers[i], &st, AT_SYMLINK_NOFOLLOW)) {
            if (S_ISREG(st.st_mode) && st.st_uid == getuid() && !st.st_size)
                app = i ? "girlie-music" : "pear-music";
            goto out;
        }
        if (errno != ENOENT) goto out;
    }
    if (save) {
        snprintf(s->temporary, sizeof s->temporary, ".api-keyring.v2.%ld", (long)getpid());
        int temp =
            openat(dir, s->temporary, O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (temp >= 0) {
            close(temp);
            s->marker_dir = dir;
            return "pear-music";
        }
    }
out:
    close(dir);
    return app;
}
static bool helper(struct apple_api *s, enum phase phase, const char *app, const struct source *in) {
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair)) return false;
    // Queue the complete JSON before spawning a writer. A partial send
    // must never replace the existing item with a truncated credential.
    bool store = phase == STORE;
    if (store && (send(pair[0], s->reply, s->used, MSG_DONTWAIT | MSG_NOSIGNAL) != (ssize_t)s->used ||
                  shutdown(pair[0], SHUT_WR))) {
        close(pair[0]);
        close(pair[1]);
        return false;
    }
    char *args[] = {"secret-tool",
                    store ? "store" : "lookup",
                    "--label=Pear Music · Apple Music API",
                    "application",
                    (char *)app,
                    "service",
                    "apple-music-api",
                    NULL};
    if (!store) memmove(args + 2, args + 3, 5 * sizeof(*args));
    struct ring *ring = s->ring;
    s->phase = phase;
    s->eof = s->exited = false;
    pid_t parent = getpid();
    struct clone_args opts = {
        .flags = CLONE_PIDFD, .pidfd = (uintptr_t)&s->pidfd, .exit_signal = SIGCHLD};
    long child = pear_syscall6(SYS_clone3, (long)&opts, sizeof opts, 0, 0, 0, 0);
    if (!child) {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != parent ||
            dup2(pair[1], store ? 0 : 1) < 0 ||
            pear_syscall6(SYS_close_range, 2, UINT_MAX, 0, 0, 0, 0) < 0)
            _exit(125);
        close(store ? 1 : 0);
        ring_pin_worker(ring);
        if (phase == IMPORT) {
            if (prctl(PR_SET_DUMPABLE, 0, 0, 0, 0)) _exit(126);
            _exit(prepare_import(in) ? 0 : 1);
        }
        execv("/usr/bin/secret-tool", args);
        _exit(127);
    }
    close(pair[1]);
    s->fd = pair[0];
    if (child < 0) return false;
    s->pid = (pid_t)child;
    s->status = store             ? "Saving verified connection to keyring…"
                : phase == IMPORT ? "Reading Apple API files…"
                                  : "Unlocking Apple Music API…";
    return ring_recv(ring, s->fd, DATA) && ring_watch(ring, s->pidfd, POLLIN, CHILD, false) &&
           ring_timeout(ring, 25000, TIMEOUT, false);
}
static void disable(struct app *a, const char *status) {
    struct apple_api *s = a->api;
    if (s->phase == UNLOCK || s->phase == STORE || s->phase == IMPORT) stop_unlock(s);
    clear_marker(s);
    if (s->phase == OFF) ring_unwatch(s->ring, TIMEOUT);
    if (s->phase == READY || s->phase == VALIDATE) net_apple_cancel(a);
    void (*done)(void *, json_t *) = s->done;
    void *opaque = s->opaque;
    struct area arena = s->arena;
    area_free(&s->response);
    OPENSSL_cleanse(s, sizeof *s);
    s->arena = arena;
    s->ring = a->ring;
    s->marker_dir = s->fd = s->pidfd = -1;
    s->status = status;
    a->dirty = true;
    if (done && a->ff) done(opaque, NULL);
}
void apple_api_close(struct app *a) {
    if (!a->api) return;
    disable(a, NULL);
    struct area arena = a->api->arena;
    a->api = NULL;
    area_free(&arena);
}
static bool ensure_api(struct app *a) {
    if (!a->ring || a->guest || a->offline) return false;
    if (!a->api) {
        struct area arena = area_new(sizeof(struct apple_api), true);
        if (!arena.base) return false;
        a->api = arena.base;
        a->api->arena = arena;
        a->api->marker_dir = -1;
        a->api->ring = a->ring;
    }
    return true;
}
bool apple_api_toggle(struct app *a) {
    if (!ensure_api(a)) return false;
    bool on = apple_api_enabled(a);
    disable(a, NULL);
    if (on) return true;
    const char *app = scope(a->api, false);
    if (!app) {
        a->api->status = "Off · Import an API connection first";
        return false;
    }
    if (!helper(a->api, UNLOCK, app, NULL)) {
        disable(a, "Off · Desktop keyring unavailable");
        return false;
    }
    return true;
}
#define BASE "https://api.music.apple.com/v1/"
bool apple_api_import(struct app *a, const char *developer_path, const char *team_id,
                      const char *key_id, const char *user_path) {
    if (!ensure_api(a)) return false;
    struct apple_api *s = a->api;
    if (s->phase == STORE || s->phase == VALIDATE || s->phase == IMPORT) return false;
    disable(a, NULL);
    if (!developer_path || *developer_path != '/' || strlen(developer_path) >= PATH_MAX ||
        (user_path && *user_path &&
         (*user_path != '/' || strlen(user_path) >= PATH_MAX || !strcmp(developer_path, user_path)))) {
        s->status = "Off · Choose separate files using absolute paths";
        return false;
    }
    struct source input = {0};
    COPY(input.developer, developer_path);
    COPY(input.user, user_path);
    const char *ext = strrchr(developer_path, '.');
    input.sign = ext && !strcasecmp(ext, ".p8");
    if (input.sign) {
        if (!id_ok(team_id) || !id_ok(key_id)) {
            s->status = "Off · Enter 10-character Team and Key IDs";
            return false;
        }
        COPY(input.team, team_id);
        COPY(input.kid, key_id);
    }
    if (!helper(s, IMPORT, NULL, &input)) {
        disable(a, "Off · Could not start API setup");
        return false;
    }
    return true;
}
// Defense in depth at the transport boundary. Only private calls may
// carry a Music User Token. Never follow an authenticated redirect.
bool apple_api_safe_get(const char *url, int request, bool personal) {
    if (!url || request < APPLE_LIBRARY || request >= 0 || strncmp(url, BASE, sizeof BASE - 1))
        return false;
    const char *route = url + sizeof BASE - 1;
    size_t pathlen = strcspn(route, "?");
    if (strpbrk(route, "\\\r\n#") || memchr(route, '%', pathlen) ||
        (strstr(route, "..") && strstr(route, "..") < route + pathlen))
        return false;
    if (request != APPLE_LIBRARY) return !personal && !strncmp(route, "catalog/", 8);
    if (personal) return !strncmp(route, "me/library/", 11) || !strcmp(route, "me/storefront");
    // Only a new catalog-only connection can use the private response
    // buffer without a Music User Token.
    return !strncmp(route, "storefronts/", 12) && strlen(route + 12) == 2 &&
           strspn(route + 12, "abcdefghijklmnopqrstuvwxyz") == 2;
}
static bool validate(struct app *a) {
    struct apple_api *s = a->api;
    if (a->offline || a->guest || strlen(a->market) != 2 ||
        strspn(a->market, "abcdefghijklmnopqrstuvwxyz") != 2)
        return false;
    s->phase = VALIDATE;
    COPY(s->market, a->market);
    s->status = "Checking Apple Music connection…";
    char url[96];
    if (s->personal)
        COPY(url, BASE "me/storefront");
    else
        snprintf(url, sizeof url, BASE "storefronts/%s", s->market);
    s->response = area_new(APPLE_MAX, true);
    return s->response.base && net_apple_get(a, url, APPLE_LIBRARY, 0, &s->library, s->response.base);
}
static void validated(struct app *a, json_t *obj) {
    struct apple_api *s = a->api;
    area_free(&s->response);
    json_t *data = json_object_get(obj, "data");
    const char *market = json_string_value(json_object_get(json_array_get(data, 0), "id"));
    const char *error = "Off · Apple could not verify the connection";
    if (!a->offline && !a->guest && json_array_size(data) == 1 && market && strlen(market) == 2 &&
        strspn(market, "abcdefghijklmnopqrstuvwxyz") == 2 &&
        (s->personal || !strcmp(market, s->market))) {
        const char *app = scope(s, true);
        if (app && helper(s, STORE, app, NULL)) {
            OPENSSL_cleanse(s->reply, sizeof s->reply);
            s->used = 0;
            return;
        }
        error = "Off · Check desktop keyring and configuration";
    }
    disable(a, error);
    ring_timeout(a->ring, 1, TIMEOUT, false);
}
bool apple_api_event(struct app *a, uint64_t tag, int result, bool more) {
    struct apple_api *s = a->api;
    if (!s) return false;
    if (s->phase == OFF) return tag == TIMEOUT;
    if (s->phase != UNLOCK && s->phase != IMPORT && s->phase != STORE) return false;
    if (tag == DATA) {
        if (result < 0) goto failure;
        if (!result)
            s->eof = true;
        else {
            void *chunk = (void *)ring_data(s->ring);
            if (!chunk) goto failure;
            bool fits = (size_t)result < sizeof s->reply - s->used;
            if (fits) memcpy(s->reply + s->used, chunk, (size_t)result);
            OPENSSL_cleanse(chunk, (size_t)result);
            if (!fits || (!more && !ring_recv(s->ring, s->fd, DATA))) goto failure;
            s->used += (size_t)result;
        }
    } else if (tag == CHILD) {
        int status = 0;
        pid_t pid;
        do pid = waitpid(s->pid, &status, WNOHANG);
        while (pid < 0 && errno == EINTR);
        s->exited = pid != 0;
        if (pid != s->pid || !WIFEXITED(status) || WEXITSTATUS(status)) goto failure;
    } else if (tag == TIMEOUT)
        goto failure;
    if (!(s->exited && s->eof)) return false;
    stop_unlock(s);
    if (s->phase == STORE) {
        if (s->used || (s->marker_dir >= 0 &&
                        linkat(s->marker_dir, s->temporary, s->marker_dir, "api-keyring.v2", 0)))
            goto failure;
        clear_marker(s);
    } else if (!parse_account(s))
        goto failure;
    if (s->phase == IMPORT) {
        if (!validate(a)) goto failure;
        return true;
    }
    OPENSSL_cleanse(s->reply, sizeof s->reply);
    s->phase = READY;
    s->status =
        s->personal ? "Direct · Catalog and library" : "Direct · Catalog only, Firefox for library";
    a->dirty = true;
    return true;
failure:
    disable(a, s->phase == IMPORT     ? "Off · Check token files, permissions and .p8 key"
               : s->phase == VALIDATE ? "Off · Could not verify with Apple"
               : s->phase == STORE    ? "Off · Keyring save did not complete"
                                      : "Off · Check the saved Apple API connection");
    return true;
}

// The only authenticated URLs are built here, from the same allowlist as
// Session.js. Never attach a credential to the public fallback URL.

static bool route_ok(const char *route) {
    if (!route) return false;
    static const char *const roots[] = {"songs",     "albums",   "artists",
                                        "playlists", "editable", "favorite-playlists",
                                        "recently-added"};
    for (size_t i = 0; i < LEN(roots); ++i)
        if (!strcmp(route, roots[i])) return true;
    const char *tail = "/tracks";
    if (!strncmp(route, "albums/l.", 9))
        route += 9;
    else if (!strncmp(route, "playlists/p.", 12))
        route += 12;
    else if (!strncmp(route, "catalog/playlists/pl.", 21))
        route += 21;
    else if (!strncmp(route, "artists/r.", 10)) {
        route += 10;
        tail = "/albums";
    } else
        return false;
    size_t n = strspn(route, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-");
    return n && n <= 126 && !strcmp(route + n, tail);
}
static bool ready(const struct app *a) {
    return !a->offline && !a->guest && apple_api_enabled(a) && a->api->phase == READY;
}
bool apple_api_collection(struct app *a, const char *route, unsigned offset,
                          void (*done)(void *, json_t *), void *opaque) {
    if (a->offline || a->guest || !done || offset > INT_MAX || !route_ok(route)) return false;
    struct apple_api *s = a->api;
    // Resolve writable destinations in precisely the account that will
    // perform the append. A saved REST user can be a different account.
    if (ready(a) && s->personal && strcmp(route, "editable") && strncmp(route, "catalog/", 8)) {
        if (s->done) return false;
        char url[384];
        if (!strcmp(route, "favorite-playlists"))
            snprintf(url, sizeof url, BASE "me/library/playlists?limit=100&offset=%u&l=en-US", offset);
        else
            snprintf(url, sizeof url,
                     BASE "me/library/%s?limit=%u&offset=%u&include=catalog&extend=inFavorites", route,
                     !strcmp(route, "recently-added") ? 25u : 50u, offset);
        // Anonymous private mapping, committed only for bytes actually
        // received and released on every completion or cancellation.
        s->response = area_new(APPLE_MAX, true);
        if (s->response.base &&
            net_apple_get(a, url, APPLE_LIBRARY, 0, &s->library, s->response.base)) {
            s->done = done;
            s->opaque = opaque;
            s->offset = offset;
            COPY(s->route, route);
            return true;
        }
        area_free(&s->response);
    }
    return firefox_collection(a->ff, route, offset, done, opaque);
}
bool apple_api_fetch(struct app *a, const char *public_url, int request, unsigned version) {
    if (a->offline || !public_url || request < -3 || request >= 0 || a->market[0] < 'a' ||
        a->market[0] > 'z' || a->market[1] < 'a' || a->market[1] > 'z' || a->market[2])
        return false;
    struct apple_api *s = a->api;
    unsigned slot = request == -1 ? 0 : 1;
    if (ready(a) && strlen(public_url) < sizeof s->fallback[slot]) {
        char url[1024];
        if (request == -1) {
            snprintf(url, sizeof url, BASE "catalog/%s/charts?types=songs&chart=most-played&limit=50",
                     a->market);
        } else {
            char *term = curl_easy_escape(NULL, a->query, 0);
            if (!term) return false;
            snprintf(url, sizeof url, BASE "catalog/%s/search?types=%s&limit=25&term=%s", a->market,
                     request == -3 ? "music-videos" : "songs", term);
            curl_free(term);
        }
        if (net_apple_get(a, url, request, version, &s->catalog, NULL)) {
            COPY(s->fallback[slot], public_url);
            s->pending |= 1u << slot;
            return true;
        }
    }
    if (s) s->pending &= ~(1u << slot);
    bool started = fetch(a, public_url, request, version);
    if (s && s->rejected && !s->done && !s->pending)
        disable(a, "Off · Apple rejected API access, using fallback");
    return started;
}

static const char *str(json_t *obj, const char *field) {
    const char *s = json_string_value(json_object_get(obj, field));
    return s ? s : "";
}
// Consume only the offset. A next URL is never fetched, even on Apple hosts.
static bool library_page(json_t *page, unsigned start, unsigned limit) {
    json_t *items = json_object_get(page, "data"), *next = json_object_get(page, "next");
    if (!json_is_array(items) || json_array_size(items) > limit) return false;
    if (!next || json_is_null(next)) return true;
    const char *raw = json_string_value(next);
    if (!raw || strlen(raw) > 4096) return false;
    const char *p = strchr(raw, '?');
    unsigned offset = 0;
    while (p && *p && *p != '#') {
        ++p;
        size_t n = strcspn(p, "&#");
        if (n >= 7 && !strncmp(p, "offset=", 7)) {
            if (offset || n < 8 || n > 17 || strspn(p + 7, "0123456789") != n - 7) return false;
            unsigned long value = strtoul(p + 7, NULL, 10);
            if (value <= start || value > INT_MAX) return false;
            offset = (unsigned)value;
        }
        p += n;
    }
    char value[32];
    snprintf(value, sizeof value, "?offset=%u", offset);
    return offset && !json_object_set_new(page, "next", json_string(value));
}
// Feed the existing catalog reader. No private response or API headers ever
// reach the public chart cache. Missing search groups are valid empty results.
static char *catalog_page(json_t *data, int request) {
    const char *type = request == -3 ? "music-videos" : "songs";
    json_t *results = json_object_get(data, "results");
    if (!json_is_object(results)) return NULL;
    json_t *group = json_object_get(results, type);
    bool chart = request == -1;
    if (chart) group = json_array_get(group, 0);
    json_t *rows = json_object_get(group, "data");
    if ((chart || group) && !json_is_array(rows)) return NULL;
    json_t *list = json_array();
    if (!list) return NULL;
    json_t *item;
    size_t i;
    json_array_foreach(rows, i, item) {
        if (i >= 50) break;
        const char *id = str(item, "id");
        json_t *attr = json_object_get(item, "attributes");
        if (strcmp(str(item, "type"), type) || !*str(attr, "name") || !*id || *id == '0' ||
            strlen(id) > 20 || id[strspn(id, "0123456789")])
            continue;
        errno = 0;
        long long n = strtoll(id, NULL, 10);
        if (errno && !chart) continue;
        json_t *track =
            json_pack("{s:s,s:s,s:s,s:s,s:I}", chart ? "name" : "trackName", str(attr, "name"),
                      "artistName", str(attr, "artistName"), "collectionName", str(attr, "albumName"),
                      "artworkUrl100", str(json_object_get(attr, "artwork"), "url"), "trackTimeMillis",
                      json_integer_value(json_object_get(attr, "durationInMillis")));
        if (!track || json_object_set_new(track, chart ? "id" : "trackId",
                                          chart ? json_string(id) : json_integer(n))) {
            json_decref(track);
            json_decref(list);
            return NULL;
        }
        if (json_array_append_new(list, track)) {
            json_decref(list);
            return NULL;
        }
    }
    json_t *mapped =
        chart ? json_pack("{s:{s:o}}", "feed", "results", list) : json_pack("{s:o}", "results", list);
    char *out = mapped ? json_dumps(mapped, JSON_COMPACT) : NULL;
    json_decref(mapped);
    return out;
}
void apple_api_received(struct app *a, int request, unsigned version, long status, unsigned char *data,
                        size_t len) {
    struct apple_api *s = a->api;
    if (!s || request < APPLE_LIBRARY || request >= 0) return;
    if (s->phase != READY && !(s->phase == VALIDATE && request == APPLE_LIBRARY)) return;
    if (status == 401 || status == 403) s->rejected = true;
    json_t *obj =
        len && status == 200 ? json_loadb((const char *)data, len, JSON_REJECT_DUPLICATES, NULL) : NULL;
    json_t *errors = json_object_get(obj, "errors");
    bool valid = json_is_object(obj) && (!errors || json_is_null(errors) ||
                                         (json_is_array(errors) && !json_array_size(errors)));
    if (s->phase == VALIDATE) {
        validated(a, valid ? obj : NULL);
        json_decref(obj);
        return;
    }
    if (request == APPLE_LIBRARY) {
        area_free(&s->response);
        void (*done)(void *, json_t *) = s->done;
        void *opaque = s->opaque;
        s->done = NULL;
        s->opaque = NULL;
        if (done) {
            if (valid &&
                library_page(obj, s->offset, !strcmp(s->route, "favorite-playlists") ? 100 : 50))
                done(opaque, obj);
            else if (!firefox_collection(a->ff, s->route, s->offset, done, opaque))
                done(opaque, NULL);
        }
    } else {
        unsigned slot = request == -1 ? 0 : 1;
        s->pending &= ~(1u << slot);
        char *result = valid ? catalog_page(obj, request) : NULL;
        if (result || !fetch(a, s->fallback[slot], request, version))
            received(a, request, version, (const unsigned char *)result, result ? strlen(result) : 0);
        free(result);
    }
    json_decref(obj);
    if (a->api == s && s->rejected && !s->done && !s->pending)
        disable(a, "Off · Apple rejected API access, using fallback");
}

static bool valid_catalog_song(const char *id) {
    if (!id || id[0] < '1' || id[0] > '9') return false;
    size_t n = strlen(id);
    return n >= 1 && n <= 20 && strspn(id, "0123456789") == n;
}

static bool valid_private_playlist(const char *id) {
    if (!id || strncmp(id, "p.", 2) || !id[2]) return false;
    size_t n = strlen(id);
    return n <= 128 &&
           !id[2 + strspn(id + 2, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")];
}

static bool valid_playlist_track(const char *id) {
    if (!id || !*id || strlen(id) > 128) return false;
    if (valid_catalog_song(id)) return true;
    return !strncmp(id, "i.", 2) && id[2] &&
           !id[2 + strspn(id + 2, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")];
}

bool apple_api_rating_request(const char *song_id, int rating, char *url_out, size_t url_cap,
                              char *method_out, size_t method_cap, char *body_out, size_t body_cap) {
    if (!valid_catalog_song(song_id) || (rating != -1 && rating != 0 && rating != 1) || !url_out ||
        !url_cap || !method_out || !method_cap || !body_out || !body_cap)
        return false;
    int u = snprintf(url_out, url_cap, BASE "me/ratings/songs/%s", song_id);
    if (u <= 0 || (size_t)u >= url_cap) return false;
    if (rating == 0) {
        int m = snprintf(method_out, method_cap, "DELETE");
        if (m <= 0 || (size_t)m >= method_cap) return false;
        body_out[0] = 0;
        return true;
    }
    int m = snprintf(method_out, method_cap, "PUT");
    int b = snprintf(body_out, body_cap, "{\"type\":\"rating\",\"attributes\":{\"value\":%d}}", rating);
    return m > 0 && (size_t)m < method_cap && b > 0 && (size_t)b < body_cap;
}

bool apple_api_playlist_rename_request(const char *playlist_id, const char *new_name, char *url_out,
                                       size_t url_cap, char *body_out, size_t body_cap) {
    if (!valid_private_playlist(playlist_id) || !new_name || !*new_name || !url_out || !url_cap ||
        !body_out || !body_cap)
        return false;
    size_t len = strlen(new_name);
    if (len > 120) return false;
    bool has_non_space = false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)new_name[i];
        if (c < 32 || c == 127) return false;
        if (c != ' ') has_non_space = true;
    }
    if (!has_non_space) return false;
    int u = snprintf(url_out, url_cap, BASE "me/library/playlists/%s", playlist_id);
    if (u <= 0 || (size_t)u >= url_cap) return false;
    json_t *obj = json_pack("{s:{s:s}}", "attributes", "name", new_name);
    if (!obj) return false;
    size_t n = json_dumpb(obj, body_out, body_cap - 1, JSON_COMPACT);
    json_decref(obj);
    if (!n || n >= body_cap) return false;
    body_out[n] = 0;
    return true;
}

bool apple_api_playlist_remove_request(const char *playlist_id, const char *track_id, char *url_out,
                                       size_t url_cap) {
    if (!valid_private_playlist(playlist_id) || !valid_playlist_track(track_id) || !url_out || !url_cap)
        return false;
    const char *type = track_id[0] == 'i' ? "library-songs" : "songs";
    int u = snprintf(url_out, url_cap, BASE "me/library/playlists/%s/tracks?ids%%5B%s%%5D=%s", playlist_id,
                     type, track_id);
    return u > 0 && (size_t)u < url_cap;
}

bool apple_api_playlist_reorder_request(const char *playlist_id, const char *const *track_ids, size_t count,
                                        char *url_out, size_t url_cap, char *body_out, size_t body_cap) {
    if (!valid_private_playlist(playlist_id) || !track_ids || count < 2 || count > LIST_MAX || !url_out ||
        !url_cap || !body_out || !body_cap)
        return false;
    int u = snprintf(url_out, url_cap, BASE "me/library/playlists/%s/tracks", playlist_id);
    if (u <= 0 || (size_t)u >= url_cap) return false;
    json_t *arr = json_array(), *seen = json_object();
    if (!arr || !seen) goto failed;
    for (size_t i = 0; i < count; i++) {
        const char *id = track_ids[i];
        if (!valid_playlist_track(id) || json_object_get(seen, id) || json_object_set(seen, id, json_true()))
            goto failed;
        const char *type = id[0] == 'i' ? "library-songs" : "songs";
        if (json_array_append_new(arr, json_pack("{s:s,s:s}", "type", type, "id", id))) goto failed;
    }
    json_decref(seen);
    json_t *obj = json_pack("{s:o}", "data", arr);
    if (!obj) return false;
    size_t n = json_dumpb(obj, body_out, body_cap - 1, JSON_COMPACT);
    json_decref(obj);
    if (!n || n >= body_cap) {
        body_out[0] = 0; // Never leave a partial replacement in a short buffer.
        return false;
    }
    body_out[n] = 0;
    return true;
failed:
    json_decref(seen);
    json_decref(arr);
    return false;
}
