// SPDX-License-Identifier: GPL-3.0-only
// Opt-in, privacy-respecting OTA update checker and SHA-256 verified staged
// downloader against GitHub Releases. Never contacts the network unless
// explicitly triggered by the user.
#include "updater.h"
#include "app.h"
#include "controls.h"
#include <ctype.h>
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <jansson.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef PEAR_APP_VERSION
#define PEAR_APP_VERSION "0.1.0"
#endif

enum {
    UPDATER_MAX_JSON = 1024 * 1024,
    UPDATER_MAX_SUMS = 65536,
    UPDATER_MAX_ASSET = 128 * 1024 * 1024
};

enum updater_msg_kind {
    UMSG_PROGRESS = 1,
    UMSG_CHECK_OK = 2,
    UMSG_STAGED_OK = 3,
    UMSG_ERROR = 4
};

struct updater_msg {
    enum updater_msg_kind kind;
    struct updater_release rel;
    char message[192];
    char staged_path[PATH_MAX];
};

struct updater {
    int fd, pidfd;
    pid_t pid;
    bool busy, available;
    enum updater_channel channel;
    struct updater_release latest;
    char status[192];
    char staged_path[PATH_MAX];
};

const char *updater_current_version(void) {
    return PEAR_APP_VERSION;
}

static bool safe_asset_name(const char *name) {
    if (!name || !*name) return false;
    size_t n = strlen(name);
    if (n > 120 || *name == '.' || strstr(name, "..") || strchr(name, '/') || strchr(name, '\\'))
        return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 33 || c >= 127) return false;
    }
    return true;
}

bool updater_url_allowed(const char *url) {
    if (!url || !*url || strlen(url) >= 512) return false;
    for (const unsigned char *p = (const unsigned char *)url; *p; p++)
        if (*p < 33 || *p >= 127) return false;
    static const char *const prefixes[] = {
        "https://github.com/novesce/pear-music/",
        "https://objects.githubusercontent.com/",
        "https://release-assets.githubusercontent.com/",
        "https://api.github.com/repos/novesce/pear-music/"
    };
    for (size_t i = 0; i < LEN(prefixes); i++)
        if (!strncmp(url, prefixes[i], strlen(prefixes[i]))) return true;
    return false;
}

struct parsed_ver {
    long major, minor, patch;
    long rev; // git-rev or nightly date YYYYMMDD
    bool has_prerelease;
    char pre[48];
};

static void parse_version(const char *raw, struct parsed_ver *v) {
    memset(v, 0, sizeof *v);
    if (!raw) return;
    const char *s = raw;
    if (*s == 'v' || *s == 'V') s++;
    if (!strncasecmp(s, "nightly-", 8)) {
        v->has_prerelease = true;
        COPY(v->pre, "nightly");
        const char *p = s + 8;
        char digits[16];
        size_t di = 0;
        while (*p && di + 1 < sizeof digits) {
            if (isdigit((unsigned char)*p)) digits[di++] = *p;
            p++;
        }
        digits[di] = 0;
        if (di > 0) v->rev = strtol(digits, NULL, 10);
        return;
    }
    char *end = NULL;
    v->major = strtol(s, &end, 10);
    if (end && *end == '.') {
        s = end + 1;
        v->minor = strtol(s, &end, 10);
        if (end && *end == '.') {
            s = end + 1;
            v->patch = strtol(s, &end, 10);
        }
    }
    if (end && (*end == '-' || *end == '+')) {
        bool is_pre = (*end == '-');
        const char *rest = end + 1;
        // Extract optional git revision like r45.g1234abc or nightly.20261219
        const char *rpos = rest;
        if ((*rpos == 'r' || *rpos == 'R') && isdigit((unsigned char)rpos[1])) {
            v->rev = strtol(rpos + 1, NULL, 10);
        }
        if (is_pre) {
            v->has_prerelease = true;
            size_t len = strcspn(rest, "+");
            if (len >= sizeof v->pre) len = sizeof v->pre - 1;
            memcpy(v->pre, rest, len);
            v->pre[len] = 0;
        }
    }
}

int updater_compare_versions(const char *a, const char *b) {
    struct parsed_ver va, vb;
    parse_version(a, &va);
    parse_version(b, &vb);
    if (va.major != vb.major) return va.major < vb.major ? -1 : 1;
    if (va.minor != vb.minor) return va.minor < vb.minor ? -1 : 1;
    if (va.patch != vb.patch) return va.patch < vb.patch ? -1 : 1;
    // Same core version: stable > prerelease.
    if (va.has_prerelease != vb.has_prerelease) return va.has_prerelease ? -1 : 1;
    if (va.rev != vb.rev) return va.rev < vb.rev ? -1 : 1;
    int cmp = strcmp(va.pre, vb.pre);
    return cmp < 0 ? -1 : cmp > 0 ? 1 : 0;
}

static bool arch_matches(const char *asset_name, const char *arch) {
    if (!arch || !*arch) return true;
    if (!strcmp(arch, "x86_64") || !strcmp(arch, "amd64"))
        return strcasestr(asset_name, "x86_64") != NULL || strcasestr(asset_name, "amd64") != NULL;
    if (!strcmp(arch, "aarch64") || !strcmp(arch, "arm64"))
        return strcasestr(asset_name, "aarch64") != NULL || strcasestr(asset_name, "arm64") != NULL;
    return strcasestr(asset_name, arch) != NULL;
}

static bool is_checksum_asset(const char *name) {
    return !strcasecmp(name, "SHA256SUMS") || !strcasecmp(name, "SHA256SUMS.txt") ||
           strcasestr(name, "sha256") != NULL;
}

static bool is_signature_asset(const char *name) {
    size_t n = strlen(name);
    return (n > 4 && !strcasecmp(name + n - 4, ".sig")) ||
           (n > 4 && !strcasecmp(name + n - 4, ".asc"));
}

bool updater_parse_releases_json(const char *json, size_t len, enum updater_channel channel,
                                 const char *arch, struct updater_release *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    if (!json || !len || len > UPDATER_MAX_JSON) return false;
    json_t *root = json_loadb(json, len, 0, NULL);
    if (!json_is_array(root)) {
        json_decref(root);
        return false;
    }

    struct updater_release best = {0};
    size_t count = json_array_size(root);
    for (size_t i = 0; i < count; i++) {
        json_t *rel = json_array_get(root, i);
        if (!json_is_object(rel)) continue;
        if (json_is_true(json_object_get(rel, "draft"))) continue;
        bool pre = json_is_true(json_object_get(rel, "prerelease"));
        if (channel == UPDATER_STABLE && pre) continue;

        const char *tag = json_string_value(json_object_get(rel, "tag_name"));
        const char *pub = json_string_value(json_object_get(rel, "published_at"));
        json_t *assets = json_object_get(rel, "assets");
        if (!tag || !*tag || strlen(tag) >= sizeof best.tag || !json_is_array(assets)) continue;

        struct updater_release cand = {0};
        COPY(cand.tag, tag);
        const char *ver = (*tag == 'v' || *tag == 'V') ? tag + 1 : tag;
        COPY(cand.version, ver);
        if (pub) COPY(cand.published, pub);
        cand.prerelease = pre;

        size_t acount = json_array_size(assets);
        for (size_t j = 0; j < acount; j++) {
            json_t *a = json_array_get(assets, j);
            const char *aname = json_string_value(json_object_get(a, "name"));
            const char *aurl = json_string_value(json_object_get(a, "browser_download_url"));
            if (!safe_asset_name(aname) || !updater_url_allowed(aurl)) continue;
            if (is_checksum_asset(aname)) {
                if (!cand.sums_url[0]) COPY(cand.sums_url, aurl);
            } else if (!is_signature_asset(aname) && arch_matches(aname, arch)) {
                if (!cand.asset_url[0]) {
                    COPY(cand.asset_name, aname);
                    COPY(cand.asset_url, aurl);
                }
            }
        }
        if (!cand.asset_url[0] || !cand.sums_url[0]) continue;
        cand.valid = true;

        if (!best.valid) {
            best = cand;
        } else {
            int cmp = updater_compare_versions(cand.version, best.version);
            if (cmp > 0 || (cmp == 0 && strcmp(cand.published, best.published) > 0))
                best = cand;
        }
    }
    json_decref(root);
    if (!best.valid) return false;
    *out = best;
    return true;
}

bool updater_parse_sha256sums(const char *sums_text, const char *asset_name, char hex_out[65]) {
    if (!hex_out) return false;
    hex_out[0] = 0;
    if (!sums_text || !safe_asset_name(asset_name)) return false;

    bool found = false;
    char matched[65] = {0};
    const char *p = sums_text;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        while (len && (p[len - 1] == '\r' || p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
        if (len >= 66) {
            bool hex_ok = true;
            char h[65];
            for (int i = 0; i < 64; i++) {
                unsigned char c = (unsigned char)p[i];
                if (!isxdigit(c)) {
                    hex_ok = false;
                    break;
                }
                h[i] = (char)tolower(c);
            }
            h[64] = 0;
            if (hex_ok && (p[64] == ' ' || p[64] == '\t')) {
                size_t off = 64;
                while (off < len && (p[off] == ' ' || p[off] == '\t')) off++;
                if (off < len && p[off] == '*') off++;
                if (off + 2 <= len && p[off] == '.' && p[off + 1] == '/') off += 2;
                size_t nlen = len - off;
                if (nlen == strlen(asset_name) && !memcmp(p + off, asset_name, nlen)) {
                    if (found && CRYPTO_memcmp(matched, h, 64) != 0)
                        return false; // conflicting duplicate checksum entry
                    memcpy(matched, h, 65);
                    found = true;
                }
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
    if (!found) return false;
    memcpy(hex_out, matched, 65);
    return true;
}

static void digest_to_hex(const unsigned char digest[32], char hex_out[65]) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        hex_out[i * 2] = hex[digest[i] >> 4];
        hex_out[i * 2 + 1] = hex[digest[i] & 0x0f];
    }
    hex_out[64] = 0;
}

bool updater_sha256_bytes(const unsigned char *data, size_t len, char hex_out[65]) {
    if (!hex_out) return false;
    hex_out[0] = 0;
    if (!data && len) return false;
    unsigned char digest[32];
    unsigned dlen = 0;
    if (!EVP_Digest(data ? data : (const unsigned char *)"", len, digest, &dlen, EVP_sha256(), NULL) ||
        dlen != 32)
        return false;
    digest_to_hex(digest, hex_out);
    return true;
}

bool updater_sha256_file(const char *path, char hex_out[65]) {
    if (!hex_out) return false;
    hex_out[0] = 0;
    if (!path || *path != '/') return false;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        close(fd);
        return false;
    }
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx) {
        close(fd);
        return false;
    }
    bool ok = EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1;
    unsigned char buf[16384];
    while (ok) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            ok = false;
            break;
        }
        if (n == 0) break;
        if (EVP_DigestUpdate(ctx, buf, (size_t)n) != 1) ok = false;
    }
    unsigned char digest[32];
    unsigned dlen = 0;
    if (ok && (EVP_DigestFinal_ex(ctx, digest, &dlen) != 1 || dlen != 32)) ok = false;
    EVP_MD_CTX_free(ctx);
    close(fd);
    if (!ok) return false;
    digest_to_hex(digest, hex_out);
    return true;
}

static bool valid_sha256_hex(const char *s, char lower[65]) {
    if (!s || strlen(s) != 64) return false;
    for (int i = 0; i < 64; i++) {
        if (!isxdigit((unsigned char)s[i])) return false;
        lower[i] = (char)tolower((unsigned char)s[i]);
    }
    lower[64] = 0;
    return true;
}

bool updater_verify_staged(const char *staged_path, const char *expected_hex,
                           const char *current_ver, const char *candidate_ver) {
    if (!staged_path || !expected_hex || !current_ver || !candidate_ver) return false;
    // Anti-downgrade check: candidate MUST be strictly newer than current.
    if (updater_compare_versions(candidate_ver, current_ver) <= 0) return false;
    char exp_lower[65], actual[65];
    if (!valid_sha256_hex(expected_hex, exp_lower)) return false;
    if (!updater_sha256_file(staged_path, actual)) return false;
    return CRYPTO_memcmp(actual, exp_lower, 64) == 0;
}

bool updater_stage_atomic(const char *stage_dir, const char *asset_name,
                          const unsigned char *data, size_t len,
                          const char *expected_hex, const char *current_ver,
                          const char *candidate_ver, char *final_path, size_t cap) {
    if (final_path && cap) final_path[0] = 0;
    if (!stage_dir || *stage_dir != '/' || !safe_asset_name(asset_name) || !data || !len)
        return false;
    if (updater_compare_versions(candidate_ver, current_ver) <= 0) return false;
    char exp_lower[65], actual[65];
    if (!valid_sha256_hex(expected_hex, exp_lower)) return false;
    if (!updater_sha256_bytes(data, len, actual)) return false;
    if (CRYPTO_memcmp(actual, exp_lower, 64) != 0) return false;

    if (mkdir(stage_dir, 0700) < 0 && errno != EEXIST) return false;
    static unsigned seq;
    char tmp[PATH_MAX], dst[PATH_MAX];
    if (snprintf(tmp, sizeof tmp, "%s/.stage.tmp.%ld.%u", stage_dir, (long)getpid(), ++seq) >=
            (int)sizeof tmp ||
        snprintf(dst, sizeof dst, "%s/%s", stage_dir, asset_name) >= (int)sizeof dst)
        return false;

    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    (void)fchmod(fd, 0600);
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) {
            close(fd);
            unlink(tmp);
            return false;
        }
        off += (size_t)w;
    }
    bool ok = fsync(fd) == 0;
    if (close(fd) != 0 || !ok) {
        unlink(tmp);
        return false;
    }
    // Re-verify from disk before atomic rename.
    if (!updater_verify_staged(tmp, exp_lower, current_ver, candidate_ver) || rename(tmp, dst) != 0) {
        unlink(tmp);
        return false;
    }
    if (final_path && cap) copy_text(final_path, cap, dst);
    return true;
}

// --- Async libcurl worker (forked child, isolated io_uring IPC) ---

struct curl_buf {
    unsigned char *data;
    size_t len, cap, limit;
};

static size_t curl_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    struct curl_buf *b = userdata;
    if (size && nmemb > SIZE_MAX / size) return 0;
    size_t n = size * nmemb;
    if (b->len + n > b->limit) return 0;
    if (b->len + n + 1 > b->cap) {
        size_t next = b->cap ? b->cap * 2 : 16384;
        while (next < b->len + n + 1) next *= 2;
        if (next > b->limit + 1) next = b->limit + 1;
        unsigned char *p = realloc(b->data, next);
        if (!p) return 0;
        b->data = p;
        b->cap = next;
    }
    memcpy(b->data + b->len, ptr, n);
    b->len += n;
    b->data[b->len] = 0;
    return n;
}

static bool curl_fetch_https(const char *url, const char *proxy_url, size_t limit, struct curl_buf *out) {
    memset(out, 0, sizeof *out);
    out->limit = limit;
    if (!updater_url_allowed(url)) return false;
    CURL *c = curl_easy_init();
    if (!c) return false;
    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, "Accept: application/vnd.github+json");
    char ua[64];
    snprintf(ua, sizeof ua, "pear-music/%s", updater_current_version());
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_USERAGENT, ua);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 60L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
    if (proxy_url && *proxy_url) curl_easy_setopt(c, CURLOPT_PROXY, proxy_url);
    else curl_easy_setopt(c, CURLOPT_PROXY, "");
    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);
    if (rc != CURLE_OK || code < 200 || code >= 300 || !out->data) {
        free(out->data);
        out->data = NULL;
        out->len = 0;
        return false;
    }
    return true;
}

static void send_msg(int fd, const struct updater_msg *m) {
    const unsigned char *p = (const unsigned char *)m;
    size_t left = sizeof *m;
    while (left) {
        ssize_t w = write(fd, p, left);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        p += w;
        left -= (size_t)w;
    }
}

static void child_check(int fd, enum updater_channel ch, const char *proxy) {
    struct updater_msg m = {0};
    struct curl_buf buf;
    if (!curl_fetch_https(UPDATER_RELEASES_URL, proxy, UPDATER_MAX_JSON, &buf)) {
        m.kind = UMSG_ERROR;
        COPY(m.message, "Could not fetch GitHub Releases");
        send_msg(fd, &m);
        _exit(0);
    }
    struct utsname u;
    const char *arch = uname(&u) == 0 ? u.machine : "x86_64";
    if (!updater_parse_releases_json((const char *)buf.data, buf.len, ch, arch, &m.rel)) {
        free(buf.data);
        m.kind = UMSG_ERROR;
        COPY(m.message, "No matching verified release found");
        send_msg(fd, &m);
        _exit(0);
    }
    free(buf.data);
    m.kind = UMSG_CHECK_OK;
    if (updater_compare_versions(m.rel.version, updater_current_version()) > 0)
        snprintf(m.message, sizeof m.message, "Update available: %s (%s)",
                 m.rel.version, ch == UPDATER_NIGHTLY ? "nightly" : "stable");
    else
        snprintf(m.message, sizeof m.message, "Up to date (%s)", updater_current_version());
    send_msg(fd, &m);
    _exit(0);
}

static void child_download(int fd, const struct updater_release *rel, const char *root, const char *proxy) {
    struct updater_msg m = {.rel = *rel};
    struct curl_buf sums = {0}, asset = {0};
    if (!curl_fetch_https(rel->sums_url, proxy, UPDATER_MAX_SUMS, &sums)) {
        m.kind = UMSG_ERROR;
        COPY(m.message, "Could not download SHA256SUMS");
        send_msg(fd, &m);
        _exit(0);
    }
    char expected[65];
    if (!updater_parse_sha256sums((const char *)sums.data, rel->asset_name, expected)) {
        free(sums.data);
        m.kind = UMSG_ERROR;
        COPY(m.message, "Release asset missing from SHA256SUMS");
        send_msg(fd, &m);
        _exit(0);
    }
    free(sums.data);

    if (!curl_fetch_https(rel->asset_url, proxy, UPDATER_MAX_ASSET, &asset)) {
        m.kind = UMSG_ERROR;
        COPY(m.message, "Could not download update archive");
        send_msg(fd, &m);
        _exit(0);
    }

    char base[PATH_MAX], stage_dir[PATH_MAX];
    if (snprintf(base, sizeof base, "%s/updates", root) >= (int)sizeof base ||
        (mkdir(base, 0700) < 0 && errno != EEXIST) ||
        snprintf(stage_dir, sizeof stage_dir, "%s/%s", base, rel->version) >= (int)sizeof stage_dir ||
        !updater_stage_atomic(stage_dir, rel->asset_name, asset.data, asset.len,
                              expected, updater_current_version(), rel->version,
                              m.staged_path, sizeof m.staged_path)) {
        free(asset.data);
        m.kind = UMSG_ERROR;
        COPY(m.message, "SHA-256 checksum verification or staging failed");
        send_msg(fd, &m);
        _exit(0);
    }
    free(asset.data);
    m.kind = UMSG_STAGED_OK;
    snprintf(m.message, sizeof m.message, "Verified %s staged (SHA-256 ok)", rel->version);
    send_msg(fd, &m);
    _exit(0);
}

static struct updater *ensure_updater(struct app *a) {
    if (!a) return NULL;
    if (!a->updater) {
        struct updater *u = mmap(NULL, sizeof *u, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (u == MAP_FAILED) return NULL;
        u->fd = u->pidfd = -1;
        snprintf(u->status, sizeof u->status, "Current v%s (opt-in check)", updater_current_version());
        a->updater = u;
    }
    return a->updater;
}

static void stop_worker(struct app *a) {
    if (!a || !a->updater) return;
    struct updater *u = a->updater;
    if (a->ring) {
        ring_unwatch(a->ring, UPDATER_START);
        ring_unwatch(a->ring, UPDATER_PID);
        ring_unwatch(a->ring, UPDATER_LIMIT);
    }
    if (u->fd >= 0) { close(u->fd); u->fd = -1; }
    if (u->pidfd >= 0) { close(u->pidfd); u->pidfd = -1; }
    if (u->pid > 0) {
        kill(u->pid, SIGKILL);
        if (!a->ring || !ring_reap(a->ring, u->pid))
            while (waitpid(u->pid, NULL, 0) < 0 && errno == EINTR) {}
        u->pid = 0;
    }
    u->busy = false;
}

static bool launch_worker(struct app *a, bool download) {
    struct updater *u = ensure_updater(a);
    if (!u || !a->ring || u->busy || a->offline || a->guest) return false;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair)) return false;
    char proxy[256] = {0};
    if (a->controls && a->controls->view.proxy_url[0]) COPY(proxy, a->controls->view.proxy_url);
    char root[PATH_MAX] = {0};
    COPY(root, a->root);
    struct updater_release rel = u->latest;
    enum updater_channel ch = u->channel;
    pid_t parent = getpid();
    pid_t pid = fork();
    if (pid == 0) {
        close(pair[0]);
        if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) ||
            parent != getppid())
            _exit(1);
        if (download) child_download(pair[1], &rel, root, proxy);
        else child_check(pair[1], ch, proxy);
        _exit(0);
    }
    close(pair[1]);
    if (pid < 0) {
        close(pair[0]);
        return false;
    }
    u->fd = pair[0];
    u->pid = pid;
    u->pidfd = (int)syscall(SYS_pidfd_open, pid, 0);
    if (u->pidfd < 0 || fcntl(u->fd, F_SETFL, O_NONBLOCK) < 0 ||
        !ring_recv(a->ring, u->fd, UPDATER_START) ||
        !ring_watch(a->ring, u->pidfd, POLLIN, UPDATER_PID, false) ||
        !ring_timeout(a->ring, 65000, UPDATER_LIMIT, false)) {
        stop_worker(a);
        return false;
    }
    u->busy = true;
    return true;
}

bool updater_check(struct app *a, enum updater_channel channel) {
    struct updater *u = ensure_updater(a);
    if (!u || u->busy) return false;
    u->channel = channel;
    COPY(u->status, "Checking GitHub Releases…");
    if (!launch_worker(a, false)) {
        COPY(u->status, a->offline ? "Offline mode · update check disabled" : "Could not start update check");
        return false;
    }
    COPY(a->status, u->status);
    a->dirty = true;
    return true;
}

bool updater_download(struct app *a) {
    struct updater *u = ensure_updater(a);
    if (!u || u->busy || !u->available || !u->latest.valid || !a->root[0]) return false;
    COPY(u->status, "Downloading and verifying SHA-256…");
    if (!launch_worker(a, true)) {
        COPY(u->status, "Could not start verified download");
        return false;
    }
    COPY(a->status, u->status);
    a->dirty = true;
    return true;
}

void updater_cancel(struct app *a) {
    if (!a || !a->updater || !a->updater->busy) return;
    stop_worker(a);
    COPY(a->updater->status, "Update check canceled");
    COPY(a->status, a->updater->status);
    a->dirty = true;
}

bool updater_event(struct app *a, uint64_t tag, int res, bool more) {
    (void)more;
    if (!a || !a->updater || tag < UPDATER_START || tag >= UPDATER_END) return false;
    struct updater *u = a->updater;
    if (tag == UPDATER_START && res == (int)sizeof(struct updater_msg)) {
        struct updater_msg m;
        memcpy(&m, ring_data(a->ring), sizeof m);
        if (m.kind == UMSG_CHECK_OK) {
            u->latest = m.rel;
            u->available = m.rel.valid &&
                           updater_compare_versions(m.rel.version, updater_current_version()) > 0;
            COPY(u->status, m.message);
        } else if (m.kind == UMSG_STAGED_OK) {
            COPY(u->staged_path, m.staged_path);
            COPY(u->status, m.message);
        } else {
            COPY(u->status, m.message[0] ? m.message : "Update failed");
        }
        COPY(a->status, u->status);
        a->dirty = true;
        stop_worker(a);
        return true;
    }
    if (tag == UPDATER_LIMIT) {
        COPY(u->status, "Update check timed out");
        COPY(a->status, u->status);
        a->dirty = true;
        stop_worker(a);
        return true;
    }
    if (tag == UPDATER_PID || res <= 0) {
        if (u->busy) {
            stop_worker(a);
            a->dirty = true;
            return true;
        }
    }
    return false;
}

void updater_close(struct app *a) {
    if (!a || !a->updater) return;
    stop_worker(a);
    munmap(a->updater, sizeof *a->updater);
    a->updater = NULL;
}

bool updater_busy(const struct app *a) { return a && a->updater && a->updater->busy; }
bool updater_available(const struct app *a) { return a && a->updater && a->updater->available; }
const char *updater_status(const struct app *a) {
    return a && a->updater ? a->updater->status : "Not checked (opt-in)";
}
const char *updater_latest_version(const struct app *a) {
    return a && a->updater && a->updater->latest.valid ? a->updater->latest.version : "";
}
const char *updater_staged_path(const struct app *a) {
    return a && a->updater ? a->updater->staged_path : "";
}
