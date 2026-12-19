// SPDX-License-Identifier: GPL-3.0-only
// Opt-in, direct unprotected audio only. Browser sessions, cookies, playlist
// requests and media keys never participate in this pipeline.
#include "app.h"
#include "app.h"
#include "controls.h"
#include "download.h"
#include "sys.h"
#include <curl/curl.h>
#include <dirent.h>
#include <fcntl.h>
#include <jansson.h>
#include <linux/openat2.h>
#include <linux/sched.h>
#include <locale.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <wchar.h>
#include <wctype.h>

enum { CHILD = 660, CONFIG, PROGRESS, TIME_LIMIT, STREAM_READY };
enum stage { MATCH, FETCH, VERIFY, ENCODE, RENDER, STREAM };
struct overrides {
    bool has_folder, has_manifest;
    char folder[PATH_MAX], manifest[PATH_MAX];
};
struct download {
    pid_t pid;
    int pidfd, input, dest, tmp, config;
    enum download_kind kind;
    enum stage stage;
    bool cancelled, timeout, handed_off, superseded;
    struct overrides *sources;
    flac_player play;
    struct song song;
    char folder[PATH_MAX], stage_dir[48], stem[152], ext[16], message[190];
    const char *format;
};

static bool atmosphere(enum download_kind k) {
    return k == DOWNLOAD_ATMOS_HEADPHONES || k == DOWNLOAD_ATMOS_SPEAKERS;
}
static bool helper(char path[PATH_MAX]) {
    const char *home = getenv("HOME");
    if (home && *home == '/' &&
        snprintf(path, PATH_MAX, "%s/.local/lib/pear-music/current/pear-atmos", home) < PATH_MAX &&
        !access(path, X_OK))
        return true;
    strcpy(path, "/usr/lib/pear-music/pear-atmos");
    return !access(path, X_OK);
}
bool download_atmos_available(void) {
    char path[PATH_MAX];
    return helper(path);
}
bool download_active(const struct app *a) { return a->download && a->download->pid > 0; }
const char *download_status(const struct app *a) { return a->download ? a->download->message : ""; }
static bool status(struct app *a, const char *s) {
    if (a->download) COPY(a->download->message, s);
    COPY(a->status, s);
    a->dirty = true;
    return false;
}

// Direct entries need an audio suffix. Manifest endpoints can have a signed
// query and no suffix, in which case header_format identifies the audio.
static bool remote_name(const char *url, char *path) {
    if (!url || strncasecmp(url, "https://", 8) || !url[8] || url[8] == '/' || strlen(url) > 3000 ||
        strpbrk(url, "\\\"#"))
        return false;
    for (const unsigned char *p = (const unsigned char *)url; *p; ++p)
        if (*p <= 32 || *p == 127) return false;
    CURLU *uri = curl_url();
    if (!uri) return false;
    char *name = NULL, *host = NULL;
    bool ok = !curl_url_set(uri, CURLUPART_URL, url, CURLU_DISALLOW_USER) &&
              !curl_url_get(uri, CURLUPART_HOST, &host, 0);
    if (ok) {
        size_t n = strlen(host);
        while (n && host[n - 1] == '.')
            host[--n] = 0;
        ok = n > 0;
        for (char *s = host; ok && s;) {
            if (!strcasecmp(s, "music.apple.com") || !strcasecmp(s, "itunes.apple.com") ||
                !strcasecmp(s, "mzstatic.com"))
                ok = false;
            s = strchr(s, '.');
            if (s) ++s;
        }
    }
    if (ok && path) {
        ok = !curl_url_get(uri, CURLUPART_PATH, &name, CURLU_URLDECODE) && strlen(name) < PATH_MAX &&
             local_supported(name);
        if (ok) strcpy(path, name);
    }
    curl_free(host);
    curl_free(name);
    curl_url_cleanup(uri);
    return ok;
}
bool download_url_supported(const char *url) {
    char path[PATH_MAX];
    return remote_name(url, path);
}
static bool filename(struct download *d, const char *path) {
    const char *name = strrchr(path, '/');
    if (!name || !name[1]) return false;
    name++;
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name || !dot[1] || strlen(dot) >= sizeof d->ext) return false;
    if (atmosphere(d->kind)) {
        const char *ext[] = {".thd", ".truehd", ".mlp", ".ec3", ".eac3", ".mkv",
                             ".mka", ".mp4",    ".m4v", ".m4a", ".mov"};
        size_t i = 0;
        while (i < LEN(ext) && strcasecmp(dot, ext[i]))
            ++i;
        if (i == LEN(ext)) return false;
        COPY(d->ext, ".wav");
    } else {
        d->format = local_demuxer(path);
        if (!d->format) return false;
        COPY(d->ext, d->kind == DOWNLOAD_FLAC ? ".flac" : dot);
    }
    while (name < dot && (*name == '.' || *name == ' '))
        name++;
    size_t len = (size_t)(dot - name);
    if (!len) return false;
    if (len >= sizeof d->stem) {
        len = sizeof d->stem - 1;
        while (len && ((unsigned char)name[len] & 192) == 128)
            --len;
    }
    if (!len) return false;
    memcpy(d->stem, name, len);
    d->stem[len] = 0;
    for (unsigned char *s = (unsigned char *)d->stem; *s; s++)
        if (*s < 32 || *s == 127 || strchr("\\:*?\"<>|", *s)) *s = '_';
    return true;
}

static int open_checked(const char *path, int flags) {
    struct open_how how = {.flags = (unsigned)flags | O_CLOEXEC | O_NOFOLLOW,
                           .resolve = RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS};
    long rc = pear_syscall6(SYS_openat2, AT_FDCWD, (long)path, (long)&how, sizeof how, 0, 0);
    if (rc < 0) {
        errno = (int)-rc;
        return -1;
    }
    return (int)rc;
}
static int subdir(int dir, const char *name) {
    if (mkdirat(dir, name, 0700) && errno != EEXIST) return -1;
    int fd = openat(dir, name, O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY);
    struct stat st;
    if (fd >= 0 && (fstat(fd, &st) || st.st_uid != getuid() || (st.st_mode & 0002))) {
        close(fd);
        return -1;
    }
    return fd;
}
static bool stage(struct download *d) {
    const char *home = getenv("HOME");
    if (!home || home[0] != '/' ||
        snprintf(d->folder, sizeof d->folder, "%s/Music/Pear Music", home) >= PATH_MAX - 256)
        return false;
    int base = open_checked(home, O_DIRECTORY | O_RDONLY);
    if (base < 0) return false;
    int music = subdir(base, "Music");
    close(base);
    if (music < 0) return false;
    d->dest = subdir(music, "Pear Music");
    close(music);
    if (d->dest < 0) return false;
    uint64_t nonce;
    if (getrandom(&nonce, sizeof nonce, GRND_NONBLOCK) != sizeof nonce) return false;
    char name[48];
    snprintf(name, sizeof name, ".pear-%016llx", (unsigned long long)nonce);
    if (mkdirat(d->dest, name, 0700)) return false;
    COPY(d->stage_dir, name);
    d->tmp = openat(d->dest, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    return d->tmp >= 0;
}

// The renderer can leave a private scratch directory if it is cancelled.
// Restrict cleanup to this job's directory and never follow links.
static void clear_stage(int fd, unsigned depth) {
    DIR *dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        const char *n = entry->d_name;
        if (!strcmp(n, ".") || !strcmp(n, "..")) continue;
        if (unlinkat(fd, n, 0) == 0 || errno != EISDIR || !depth) continue;
        int sub = openat(fd, n, O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY);
        if (sub >= 0) {
            clear_stage(sub, depth - 1);
            unlinkat(fd, n, AT_REMOVEDIR);
        }
    }
    closedir(dir);
}
static void closefd(int *f) {
    if (*f >= 0) close(*f);
    *f = -1;
}
static void cleanup(struct download *d) {
    closefd(&d->config);
    closefd(&d->input);
    closefd(&d->pidfd);
    if (d->tmp >= 0) {
        clear_stage(d->tmp, 2);
        d->tmp = -1;
    }
    if (d->dest >= 0 && *d->stage_dir) unlinkat(d->dest, d->stage_dir, AT_REMOVEDIR);
    closefd(&d->dest);
    d->stage_dir[0] = 0;
}
static void signal_job(struct download *d) {
    if (d->pid <= 0) return;
    // Only the unreaped worker, together with its own decoder descendants.
    if (kill(-d->pid, SIGKILL) < 0) pear_syscall6(SYS_pidfd_send_signal, d->pidfd, SIGKILL, 0, 0, 0, 0);
}
static bool reap(struct app *a) {
    struct download *d = a->download;
    int code = 0;
    pid_t pid;
    do
        pid = waitpid(d->pid, &code, 0);
    while (pid < 0 && errno == EINTR);
    d->pid = 0;
    closefd(&d->pidfd);
    closefd(&d->config);
    ring_unwatch(a->ring, CHILD);
    ring_unwatch(a->ring, STREAM_READY);
    ring_unwatch(a->ring, CONFIG);
    ring_unwatch(a->ring, PROGRESS);
    ring_unwatch(a->ring, TIME_LIMIT);
    return pid > 0 && WIFEXITED(code) && WEXITSTATUS(code) == 0;
}
static void finish(struct app *a, bool ok) {
    struct download *d = a->download;
    const char *file = d->stage == RENDER ? "render.wav" : d->stage == ENCODE ? "render.flac" : "input";
    struct stat st;
    ok = ok && !fstatat(d->tmp, file, &st, AT_SYMLINK_NOFOLLOW) && S_ISREG(st.st_mode) &&
         st.st_size > 0 && st.st_size <= 1024LL * 1024 * 1024;
    bool saved = false;
    for (int i = 1; ok && i <= 999; i++) {
        char name[192], path[PATH_MAX];
        if (i == 1)
            snprintf(name, sizeof name, "%s%s", d->stem, d->ext);
        else
            snprintf(name, sizeof name, "%s (%d)%s", d->stem, i, d->ext);
        if (snprintf(path, sizeof path, "%s/%s", d->folder, name) >= PATH_MAX) break;
        // Hard-link publication is atomic and fails if the target exists.
        if (linkat(d->tmp, file, d->dest, name, 0)) {
            if (errno == EEXIST) continue;
            break;
        }
        add_local(a, path);
        saved = true;
        break;
    }
    cleanup(d);
    status(a, d->timeout          ? "Audio job timed out"
              : d->cancelled      ? "Cancelled"
              : saved             ? "Saved to ~/Music/Pear Music"
              : d->stage == FETCH ? "Download failed. Check the direct HTTPS link."
              : d->stage == RENDER
                  ? "Could not render Atmos. Choose unprotected TrueHD or E-AC-3 JOC."
                  : "Could not save audio. Check the source file and available disk space.");
}
static const char *label(enum stage s) {
    switch (s) {
    case STREAM:
        return "Streaming FLAC";
    case MATCH:
        return "Checking your music sources";
    case FETCH:
        return "Downloading";
    case VERIFY:
        return "Checking audio";
    case ENCODE:
        return "Saving FLAC";
    case RENDER:
        return "Rendering Atmos";
    }
    return "";
}
static bool launch(struct app *a, enum stage action, const char *url) {
    struct download *d = a->download;
    d->stage = action;
    bool fetch = action == FETCH;
    char decoder[PATH_MAX], config[3100];
    int pipefd[2] = {-1, -1};
    if (action == RENDER && !helper(decoder)) return false;
    if (fetch) {
        int length = snprintf(config, sizeof config, "url = \"%s\"\n", url);
        if (length <= 0 || length >= (int)sizeof config || pipe2(pipefd, O_CLOEXEC)) return false;
        d->config = pipefd[1];
    }
    // Curl reads its URL from a private pipe, avoiding argv, logs and saved
    // headers. FFmpeg receives only local files with a pinned input format.
    char *const curl_args[] = {"/usr/bin/curl",
                               "-q",
                               "--globoff",
                               "--silent",
                               "--fail",
                               "--location",
                               "--max-redirs",
                               "3",
                               "--proto",
                               "=https",
                               "--proto-redir",
                               "=https",
                               "--max-filesize",
                               "536870912",
                               "--connect-timeout",
                               "10",
                               "--max-time",
                               "600",
                               "--output",
                               "input",
                               "--config",
                               "-",
                               NULL};
    char *const render_args[] = {decoder, d->kind == DOWNLOAD_ATMOS_HEADPHONES ? "binaural" : "stereo",
                                 "/proc/self/fd/3", "render.wav", NULL};
    char *const ff_args[] = {"/usr/bin/ffmpeg",
                             "-nostdin",
                             "-loglevel",
                             "quiet",
                             "-xerror",
                             "-abort_on",
                             "empty_output",
                             "-threads",
                             "1",
                             "-filter_threads",
                             "1",
                             "-protocol_whitelist",
                             "file",
                             "-max_streams",
                             "12",
                             "-max_alloc",
                             "67108864",
                             "-err_detect",
                             "explode",
                             "-f",
                             (char *)d->format,
                             "-i",
                             "/proc/self/fd/3",
                             "-map",
                             "0:a:0",
                             "-vn",
                             "-sn",
                             "-dn",
                             "-map_metadata",
                             d->format && !strcmp(d->format, "ogg") ? "0:s:a:0" : "0",
                             "-map_chapters",
                             "-1",
                             "-f",
                             action == VERIFY ? "null" : "flac",
                             action == VERIFY ? "-" : "render.flac",
                             NULL};
    char *const *argv = fetch ? curl_args : action == RENDER ? render_args : ff_args;
    char *const env[] = {"PATH=/usr/bin:/bin", "LANG=C.UTF-8", "TMPDIR=.", NULL};
    struct clone_args spec = {
        .flags = CLONE_PIDFD, .pidfd = (uintptr_t)&d->pidfd, .exit_signal = SIGCHLD};
    pid_t parent = getpid();
    long child = pear_syscall6(SYS_clone3, (long)&spec, sizeof spec, 0, 0, 0, 0);
    if (!child) {
        sigset_t mask;
        sigemptyset(&mask);
        struct rlimit limit = {1024ULL * 1024 * 1024, 1024ULL * 1024 * 1024};
        int nil = open("/dev/null", O_RDWR);
        umask(0077);
        if (nil < 0 || setpgid(0, 0) || prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) ||
            getppid() != parent || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
            setrlimit(RLIMIT_FSIZE, &limit) || sigprocmask(SIG_SETMASK, &mask, NULL) || fchdir(d->tmp) ||
            dup2(fetch ? pipefd[0] : nil, 0) < 0 || dup2(nil, 1) < 0 || dup2(nil, 2) < 0 ||
            (!fetch && (dup2(d->input, 3) < 0 || fcntl(3, F_SETFD, 0) < 0)))
            _exit(125);
        ring_pin_worker(a->ring);
        if (pear_syscall6(SYS_close_range, fetch ? 3 : 4, UINT_MAX, 0, 0, 0, 0) < 0 ||
            (!fetch && !child_allow_only_music()))
            _exit(126);
        execve(argv[0], argv, env);
        _exit(127);
    }
    if (fetch) close(pipefd[0]);
    if (child < 0) return false;
    d->pid = (pid_t)child;
    if (!ring_watch(a->ring, d->pidfd, POLLIN, CHILD, false) ||
        !ring_timeout(a->ring, 500, PROGRESS, true) ||
        !ring_timeout(a->ring, 610000, TIME_LIMIT, false) ||
        (fetch && !ring_write_fd(a->ring, d->config, config, (unsigned)strlen(config), CONFIG))) {
        signal_job(d);
        reap(a);
        return false;
    }
    status(a, label(action));
    return true;
}

// Require STREAMINFO and the first real FLAC frame header. A suffix, media
// type or fLaC marker alone cannot establish the codec. Later frames are
// checked by the pinned FLAC decoder; this is not a provenance claim.
enum { FLAC_PREFIX = 8 * MIB, STREAM_LIMIT = 512 * MIB };
struct flac_info {
    unsigned rate, channels, bits;
};
static unsigned be24(const unsigned char *p) {
    return (unsigned)p[0] << 16 | (unsigned)p[1] << 8 | p[2];
}
static bool frame(const unsigned char *p, size_t n) {
    if (n < 8 || p[0] != 255 || (p[1] & 254) != 248 || !(p[2] >> 4) || (p[2] & 15) == 15 ||
        (p[3] >> 4) > 10 || (p[3] & 1) || (p[3] & 14) == 6)
        return false;
    // The first frame number (or sample offset) is zero, encoded in one byte.
    if (p[4] != 0) return false;
    unsigned block = p[2] >> 4, rate = p[2] & 15;
    unsigned len = 5 + (block == 6 ? 1 : block == 7 ? 2 : 0) + (rate == 12 ? 1 : rate >= 13 ? 2 : 0);
    if (n <= len + 2) return false;
    unsigned char crc = 0;
    for (unsigned i = 0; i < len; ++i) {
        crc ^= p[i];
        for (int j = 0; j < 8; ++j)
            crc = (unsigned char)((crc << 1) ^ ((crc & 128) ? 7 : 0));
    }
    return crc == p[len];
}
struct prefix {
    unsigned char *data;
    size_t used, pos;
    bool last;
    struct flac_info info;
};
// Return 0 until enough data arrives, 1 on a valid first frame and -1 on error.
static int inspect(struct prefix *s, bool final) {
    const unsigned char *b = s->data;
    if (!s->pos) {
        if (s->used < 42) return final ? -1 : 0;
        if (memcmp(b, "fLaC", 4) || (b[4] & 127) || be24(b + 5) != 34) return -1;
        unsigned min = b[8] * 256 + b[9], max = b[10] * 256 + b[11];
        unsigned rate = be24(b + 18) >> 4;
        unsigned bits = ((b[20] & 1) << 4 | (b[21] >> 4)) + 1;
        if (min < 16 || max < min || !rate || rate > 655350 || bits < 4) return -1;
        s->info = (struct flac_info){rate, ((b[20] >> 1) & 7) + 1u, bits};
        s->last = b[4] & 128;
        s->pos = 42;
    }
    while (!s->last && s->used >= s->pos + 4) {
        unsigned kind = b[s->pos] & 127;
        if (!kind || kind > 6) return -1;
        s->last = b[s->pos] & 128;
        s->pos += 4 + be24(b + s->pos + 1);
        if (s->pos > FLAC_PREFIX - 16) return -1;
    }
    if (!s->last || s->used < s->pos + (final ? 8 : 16)) return final ? -1 : 0;
    return frame(b + s->pos, s->used - s->pos) ? 1 : -1;
}
static bool local_info(int fd, struct flac_info *info) {
    struct area scratch = area_new(FLAC_PREFIX, true);
    struct prefix s = {.data = scratch.base};
    int result = 0;
    while (s.data && !result && s.used < FLAC_PREFIX) {
        size_t left = FLAC_PREFIX - s.used;
        ssize_t n = pread(fd, s.data + s.used, left < 65536 ? left : 65536, (off_t)s.used);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) break;
        s.used += (size_t)n;
        result = inspect(&s, !n);
    }
    *info = s.info;
    area_free(&scratch);
    return result == 1;
}
struct stream {
    struct prefix prefix;
    size_t bytes;
    bool ready;
    CURL *curl;
};
static bool emit(const void *p, size_t n) {
    const unsigned char *data = p;
    while (n) {
        ssize_t used = write(3, data, n);
        if (used < 0 && errno == EINTR) continue;
        if (used <= 0) return false;
        n -= (size_t)used;
        data += used;
    }
    return true;
}
static bool publish(struct stream *s, bool final) {
    int state = inspect(&s->prefix, final);
    if (!state) return true;
    if (state < 0 || !emit(&s->prefix.info, sizeof s->prefix.info)) return false;
    s->ready = true;
    return emit(s->prefix.data, s->prefix.used);
}
static size_t receive_flac(char *data, size_t size, size_t count, void *opaque) {
    struct stream *s = opaque;
    if (!size || count > (STREAM_LIMIT - s->bytes) / size) return 0;
    size_t bytes = count * size;
    s->bytes += bytes;
    if (s->ready) return emit(data, bytes) ? bytes : 0;
    long status = 0;
    if (curl_easy_getinfo(s->curl, CURLINFO_RESPONSE_CODE, &status) || status != 200 ||
        bytes > FLAC_PREFIX - s->prefix.used)
        return 0;
    memcpy(s->prefix.data + s->prefix.used, data, bytes);
    s->prefix.used += bytes;
    return publish(s, false) ? bytes : 0;
}
// This short-lived worker has no browser context, configuration files,
// inherited sockets, proxy environment, shell, or command-line URL.
static char download_proxy[256];
static bool pump_https(const char *url) {
    struct area scratch = area_new(FLAC_PREFIX, true);
    CURL *curl = curl_easy_init();
    struct stream s = {.prefix.data = scratch.base, .curl = curl};
    const char *proxy = (download_proxy[0] && !strstr(url, "://127.0.0.1") && !strstr(url, "://localhost"))
                            ? download_proxy
                            : "";
    if (!scratch.base || !curl || curl_easy_setopt(curl, CURLOPT_URL, url) ||
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https") ||
        curl_easy_setopt(curl, CURLOPT_PROXY, proxy) ||
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L) ||
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L) ||
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L) ||
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 32L) ||
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L) ||
        curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, (curl_off_t)STREAM_LIMIT) ||
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive_flac) ||
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &s))
        return false;
    return curl_easy_perform(curl) == CURLE_OK && (s.ready || publish(&s, true));
}
// DownloadSources.cs resolves explicit song IDs before artist/title matches.
// Scan only on request in a short-lived worker. Do not index or persist URLs.
enum source_result { NOT_FOUND, FOUND, AMBIGUOUS, BAD_MANIFEST, BAD_FOLDER, BAD_FLAC };
struct source {
    enum source_result result;
    char path[PATH_MAX];
    struct stat file;
    struct flac_info info;
};
struct scan {
    const struct song *song;
    struct source *source;
    unsigned examined, rank;
    bool lossless;
};
static bool normal(const char *name, wchar_t out[NAME_MAX + 1]) {
    mbstate_t state = {0};
    size_t used = 0;
    bool gap = false;
    while (*name) {
        wchar_t ch;
        size_t n = mbrtowc(&ch, name, MB_CUR_MAX, &state);
        if (!n || n > MB_CUR_MAX) return false;
        name += n;
        if ((ch >= 0x300 && ch <= 0x36f) || ch == '\'' || ch == 0x2019) continue;
        ch = towupper(ch);
        // Fold common precomposed Latin accents. Retain Japanese voicing
        // and Thai marks, even when the C library labels them punctuation.
        if (ch >= 0xc0 && ch <= 0xdd) ch = L"AAAAAAÆCEEEEIIIIÐNOOOOO×ØUUUUY"[ch - 0xc0];
        if (!iswalnum(ch) && ch != 0x3099 && ch != 0x309a && !(ch >= 0xe31 && ch <= 0xe4e)) {
            gap = used != 0;
            continue;
        }
        if (used + gap >= NAME_MAX) return false;
        if (gap) out[used++] = ' ';
        gap = false;
        out[used++] = ch;
    }
    out[used] = 0;
    return used > 0;
}
static bool equivalent(const char *a, const char *b) {
    wchar_t left[NAME_MAX + 1], right[NAME_MAX + 1];
    return normal(a, left) && normal(b, right) && !wcscmp(left, right);
}
static size_t dash(const char *s) {
    return *s == '-' ? 1 : (!strncmp(s, "–", 3) || !strncmp(s, "—", 3)) ? 3 : 0;
}
static unsigned rank_file(const struct song *song, const char *name, const char *artist,
                          const char *album) {
    static const char *const audio[] = {".flac", ".wav", ".aif",  ".aiff", ".m4a", ".alac",
                                        ".mp3",  ".aac", ".opus", ".ogg",  ".oga"};
    const char *ext = strrchr(name, '.');
    if (!ext) return 0;
    size_t index = 0;
    while (index < LEN(audio) && strcasecmp(ext, audio[index]))
        ++index;
    if (index == LEN(audio)) return 0;
    char stem[NAME_MAX + 1];
    size_t n = (size_t)(ext - name);
    if (!n || n > NAME_MAX) return 0;
    memcpy(stem, name, n);
    stem[n] = 0;
    if (song_id(stem)) return !strcmp(song->id, stem) ? 2 : 0;
    if (artist && album) {
        char *num = stem + strspn(stem, " \t");
        size_t digits = strspn(num, "0123456789");
        if (digits && digits <= 3) {
            char *after = num + digits;
            size_t gap = strspn(after, " \t");
            char *title = after + gap;
            size_t separator = *title == '.' || *title == '_' ? 1 : dash(title);
            if (gap || separator) {
                title += separator;
                title += strspn(title, " \t");
                return equivalent(title, song->name) && equivalent(artist, song->artist) &&
                       equivalent(album, song->album);
            }
        }
    }
    for (char *p = stem + 1; *p; ++p) {
        size_t size = dash(p);
        if (size && (p[-1] == ' ' || p[-1] == '\t') && (p[size] == ' ' || p[size] == '\t')) {
            *p = 0;
            return equivalent(stem, song->artist) && equivalent(p + size, song->name);
        }
    }
    return 0;
}
static bool excluded(const char *s) {
    return s[0] == '.' || !strcasecmp(s, "Pear Music") || !strcasecmp(s, "Girlie Music");
}
static bool safe_folder(char *path, const char *home) {
    size_t n = strlen(path);
    while (n && path[n - 1] == '/')
        path[--n] = 0;
    if (path[0] != '/' || (!strncmp(home, path, n) && (!home[n] || home[n] == '/'))) return false;
    for (char *s = path + 1; *s;) {
        char *sep = strchr(s, '/');
        if (sep) *sep = 0;
        bool bad = !*s || excluded(s);
        if (sep) *sep = '/';
        if (bad) return false;
        if (!sep) break;
        s = sep + 1;
    }
    return true;
}
static bool scan_dir(struct scan *scan, int fd, char *path, size_t base, unsigned depth,
                     const char *artist, const char *album) {
    DIR *dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        return false;
    }
    bool ok = true;
    while (ok) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            ok = !errno;
            break;
        }
        const char *name = entry->d_name;
        if (excluded(name)) continue;
        size_t len = strlen(name);
        if (++scan->examined > 250000 || base + len + 2 > PATH_MAX || len > NAME_MAX) {
            ok = false;
            break;
        }
        struct stat st;
        if (fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW)) continue;
        path[base] = '/';
        memcpy(path + base + 1, name, len + 1);
        if (S_ISDIR(st.st_mode)) {
            if (depth >= 32) {
                ok = false;
                break;
            }
            int sub = openat(fd, name, O_RDONLY | O_NOFOLLOW | O_DIRECTORY | O_CLOEXEC);
            if (sub >= 0)
                ok = scan_dir(scan, sub, path, base + 1 + len, depth + 1, album, name);
            else if (errno != EACCES && errno != ENOENT)
                ok = false;
        } else if (S_ISREG(st.st_mode) && (st.st_mode & 0444) && st.st_size > 0 &&
                   st.st_size <= 1024LL * MIB) {
            if (scan->lossless && (len < 6 || strcasecmp(name + len - 5, ".flac"))) continue;
            unsigned rank = rank_file(scan->song, name, artist, album);
            if (!rank || rank < scan->rank) continue;
            if (rank == scan->rank) {
                scan->source->result = AMBIGUOUS;
                continue;
            }
            scan->rank = rank;
            scan->source->result = FOUND;
            scan->source->file = st;
            COPY(scan->source->path, path);
        }
    }
    closedir(dir);
    return ok;
}
static json_t *source_json(const char *path, bool optional) {
    if (*path != '/') return NULL;
    int fd = open_checked(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return optional && errno == ENOENT ? json_object() : NULL;
    struct stat st;
    json_t *root = NULL;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= 8 * MIB) {
        struct area mem = area_new((size_t)st.st_size, true);
        size_t used = 0;
        while (mem.base && used < (size_t)st.st_size) {
            ssize_t n = read(fd, (char *)mem.base + used, st.st_size - used);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            used += (size_t)n;
        }
        if (used == (size_t)st.st_size) root = json_loadb(mem.base, used, JSON_REJECT_DUPLICATES, NULL);
        area_free(&mem);
    }
    close(fd);
    if (json_is_object(root)) return root;
    json_decref(root);
    return NULL;
}
static void lookup(const struct song *song, struct source *out, bool lossless,
                   const struct overrides *sources) {
    // This function runs once in the disposable worker. Parsing happens
    // after fork so no settings or manifest contents return except a match.
    const char *home = getenv("HOME"), *cfg = getenv("XDG_CONFIG_HOME");
    if (!home || home[0] != '/' || !home[1]) {
        out->result = BAD_FOLDER;
        return;
    }
    char path[PATH_MAX];
    int n = cfg && cfg[0] == '/'
                ? snprintf(path, sizeof path, "%s/pear-music/preferences.json", cfg)
                : snprintf(path, sizeof path, "%s/.config/pear-music/preferences.json", home);
    bool inherit_folder = !sources || !sources->has_folder;
    bool inherit_manifest = !sources || !sources->has_manifest;
    json_t *settings = (inherit_folder || inherit_manifest) && n > 0 && n < PATH_MAX
                           ? source_json(path, true) : NULL;
    if (!settings && (inherit_folder || inherit_manifest)) {
        out->result = BAD_FOLDER;
        return;
    }
    json_t *item = json_object_get(settings, "manifest");
    const char *manifest = inherit_manifest ? json_string_value(item) : sources->manifest;
    if (item && !manifest) {
        out->result = BAD_MANIFEST;
        return;
    }
    if (manifest && *manifest) {
        json_t *links = source_json(manifest, false), *value;
        if (!links) {
            out->result = BAD_MANIFEST;
            return;
        }
        const char *key;
        json_object_foreach(links, key, value) {
            const char *url = json_string_value(value);
            if (!song_id(key) || !remote_name(url, NULL)) {
                out->result = BAD_MANIFEST;
                return;
            }
            if (!strcmp(key, song->id)) COPY(out->path, url);
        }
        if (out->path[0]) {
            out->result = FOUND;
            return;
        }
    }
    item = json_object_get(settings, "folder");
    const char *folder = inherit_folder ? json_string_value(item) : sources->folder;
    if (item && !folder) {
        out->result = BAD_FOLDER;
        return;
    }
    if (folder && !*folder) return;
    n = folder ? snprintf(path, sizeof path, "%s", folder)
               : snprintf(path, sizeof path, "%s/Music", home);
    if (n <= 0 || n >= PATH_MAX || !safe_folder(path, home)) {
        out->result = BAD_FOLDER;
        return;
    }
    int fd = open_checked(path, O_RDONLY | O_DIRECTORY);
    if (fd < 0) {
        if (folder || errno != ENOENT) out->result = BAD_FOLDER;
        return;
    }
    struct scan scan = {.song = song, .source = out, .lossless = lossless};
    if (!scan_dir(&scan, fd, path, strlen(path), 0, NULL, NULL)) out->result = BAD_FOLDER;
}

static struct download *begin(struct app *a, enum download_kind kind) {
    struct overrides *sources = a->download ? a->download->sources : NULL;
    if (!a->download) a->download = take(&a->storage, sizeof(struct download));
    struct download *d = a->download;
    if (d)
        *d = (struct download){
            .pidfd = -1, .input = -1, .dest = -1, .tmp = -1, .config = -1,
            .kind = kind, .sources = sources};
    else
        status(a, "No memory available for downloads");
    return d;
}
static bool source_path(const char *path) {
    if (!path || !*path) return true;
    if (*path != '/' || !path[1] || strnlen(path, PATH_MAX) >= PATH_MAX ||
        strstr(path, "://") || strstr(path, "/../") || strstr(path, "/./")) return false;
    for (const unsigned char *p = (const unsigned char *)path; *p; p++)
        if (*p < 32 || *p == 127) return false;
    const char *base = strrchr(path, '/') + 1;
    return strcmp(base, "..") && strcmp(base, ".");
}
bool download_sources(struct app *a, const char *folder, const char *manifest) {
    if (a->guest) return false;
    if (!source_path(folder) || !source_path(manifest))
        return status(a, "Use absolute local paths for your music folder and JSON manifest.");
    struct overrides paths = {.has_folder = folder != NULL, .has_manifest = manifest != NULL};
    if (folder && *folder) {
        const char *home = getenv("HOME");
        COPY(paths.folder, folder);
        if (!home || !safe_folder(paths.folder, home))
            return status(a, "Choose a music subfolder outside Pear's downloads.");
    }
    if (manifest) COPY(paths.manifest, manifest);
    if (!folder && !manifest && (!a->download || !a->download->sources)) return true;
    struct download *d = a->download ? a->download : begin(a, DOWNLOAD_FLAC);
    if (!d) return false;
    if (!d->sources) d->sources = take(&a->storage, sizeof *d->sources);
    if (!d->sources) return status(a, "No memory available for music sources.");
    *d->sources = paths;
    return true;
}
static bool find_song(struct app *a, const struct song *song, flac_player play) {
    if (!a->ring || a->guest || download_active(a)) return false;
    if (!song || !song_id(song->id) || song->path || song->video)
        return status(a, "Choose a song with a catalog ID");
    struct download *d = begin(a, DOWNLOAD_FLAC);
    if (!d) return false;
    d->stage = MATCH;
    d->play = play;
    if (play) d->song = *song;
    // A URL may contain a signed query. Keep the name entirely independent.
    char title[512];
    if (*song->artist && *song->name) snprintf(title, sizeof title, "%s - %s", song->artist, song->name);
    else COPY(title, *song->name ? song->name : song->id);
    COPY(d->stem, strstr(title, "://") ? song->id : title);
    for (unsigned char *s = (unsigned char *)d->stem; *s; ++s)
        if (*s < 32 || *s == 127 || strchr("/\\:*?\"<>|", *s)) *s = '_';
    if (d->stem[0] == '.') d->stem[0] = '_';
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair))
        return status(a, "Could not check your music sources");
    pid_t owner = getpid();
    // Use libc's fork hooks for the JSON parser's allocator inside the worker.
    pid_t child = fork();
    if (!child) {
        close(pair[0]);
        if (setpgid(0, 0) || prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != owner ||
            prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) || dup2(pair[1], 3) < 0 ||
            pear_syscall6(SYS_close_range, 4, UINT_MAX, 0, 0, 0, 0) < 0 || !child_allow_only_music())
            _exit(126);
        ring_pin_worker(a->ring);
        setpriority(PRIO_PROCESS, 0, 5);
        setlocale(LC_CTYPE, "C.UTF-8");
        struct source out = {0};
        lookup(song, &out, play != NULL, d->sources);
        if (play && out.result == FOUND && out.path[0] == '/') {
            int fd = open_checked(out.path, O_RDONLY | O_NONBLOCK);
            struct stat st;
            if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_ino != out.file.st_ino ||
                st.st_dev != out.file.st_dev || !local_info(fd, &out.info))
                out.result = BAD_FLAC;
            closefd(&fd);
        }
        _exit(send(3, &out, sizeof out, MSG_NOSIGNAL) == sizeof out ? 0 : 1);
    }
    close(pair[1]);
    if (child < 0) {
        close(pair[0]);
        return status(a, "Could not start source lookup");
    }
    d->pid = child;
    d->input = pair[0];
    d->pidfd = (int)pear_syscall6(SYS_pidfd_open, child, 0, 0, 0, 0, 0);
    if (d->pidfd < 0 || !ring_watch(a->ring, d->pidfd, POLLIN, CHILD, false) ||
        !ring_timeout(a->ring, 30000, TIME_LIMIT, false)) {
        kill(child, SIGKILL);
        reap(a);
        cleanup(d);
        return status(a, "Could not monitor source lookup");
    }
    status(a, label(MATCH));
    return true;
}
bool download_song(struct app *a, const struct song *song) { return find_song(a, song, NULL); }
bool download_lossless(struct app *a, const struct song *song, flac_player play) {
    if (download_active(a)) return status(a, "Finish or cancel the current transfer first.");
    return play && find_song(a, song, play);
}
void download_cancel_pending_play(struct app *a) {
    if (!download_active(a) || !a->download->play || a->download->handed_off) return;
    a->download->superseded = a->download->cancelled = true;
    signal_job(a->download);
}
static bool start_stream(struct app *a, const char *url) {
    struct download *d = a->download;
    if (a->offline || !remote_name(url, NULL))
        return status(a, "Use a direct HTTPS FLAC source online.");
    int pair[2];
    if (pipe2(pair, O_CLOEXEC)) return status(a, "Could not create the FLAC stream.");
    pid_t owner = getpid();
    pid_t child = fork();
    if (!child) {
        close(pair[0]);
        if (setpgid(0, 0) || prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != owner ||
            prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) || clearenv() || dup2(pair[1], 3) < 0 ||
            pear_syscall6(SYS_close_range, 4, UINT_MAX, 0, 0, 0, 0) < 0)
            _exit(126);
        ring_pin_worker(a->ring);
        if (a->controls && a->controls->view.proxy_url[0]) COPY(download_proxy, a->controls->view.proxy_url);
        else download_proxy[0] = 0;
        _exit(pump_https(url) ? 0 : 1);
    }
    close(pair[1]);
    if (child < 0) {
        close(pair[0]);
        return status(a, "Could not start the FLAC stream.");
    }
    d->input = pair[0];
    d->stage = STREAM;
    d->pid = child;
    d->pidfd = (int)pear_syscall6(SYS_pidfd_open, child, 0, 0, 0, 0, 0);
    if (d->pidfd < 0 || !ring_watch(a->ring, d->pidfd, POLLIN, CHILD, false) ||
        !ring_watch(a->ring, d->input, POLLIN, STREAM_READY, false) ||
        !ring_timeout(a->ring, 45000, TIME_LIMIT, false)) {
        kill(child, SIGKILL);
        reap(a);
        cleanup(d);
        return status(a, "Could not monitor the FLAC stream.");
    }
    status(a, "Checking HTTPS FLAC audio…");
    return true;
}
static bool play_source(struct app *a, struct flac_info info) {
    struct download *d = a->download;
    d->handed_off = true;
    if (a->guest || !d->play(a, &d->song, d->input)) return status(a, "Could not start FLAC playback.");
    char message[100];
    snprintf(message, sizeof message, "%s FLAC · %u-bit · %u Hz · %u ch",
             d->stage == STREAM ? "HTTPS" : "Local", info.bits, info.rate, info.channels);
    if (a->local.lossless) {
        COPY(a->local.flac_info, message);
        a->local.flac_bits = info.bits;
        a->local.flac_rate = info.rate;
    }
    status(a, message);
    return true;
}
static void stream_ready(struct app *a) {
    struct download *d = a->download;
    struct flac_info info;
    ring_unwatch(a->ring, STREAM_READY);
    ring_unwatch(a->ring, TIME_LIMIT);
    if (!d->cancelled && !d->timeout && !a->offline &&
        read(d->input, &info, sizeof info) == sizeof info) {
        if (!play_source(a, info)) signal_job(d);
    } else {
        signal_job(d);
    }
    closefd(&d->input);
}
// Some explicit HTTPS mappings are signed endpoints without extensions.
// Pin a known demuxer to an identified audio header. Never auto-open playlists.
static const char *header_format(int fd) {
    unsigned char b[12];
    if (pread(fd, b, sizeof b, 0) != sizeof b) return NULL;
    if (!memcmp(b, "fLaC", 4)) return "flac";
    if (!memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WAVE", 4)) return "wav";
    if (!memcmp(b, "FORM", 4) && !memcmp(b + 8, "AIF", 3)) return "aiff";
    if (!memcmp(b, "OggS", 4)) return "ogg";
    if (!memcmp(b + 4, "ftyp", 4)) return "mov";
    if (b[0] == 255 && (b[1] & 0xf6) == 0xf0) return "aac";
    if (!memcmp(b, "ID3", 3) || (b[0] == 255 && (b[1] & 0xe0) == 0xe0)) return "mp3";
    return NULL;
}

static bool start(struct app *a, enum download_kind kind, const char *source,
                  const struct source *match) {
    if (!a->ring || a->guest || download_active(a)) return false;
    struct download *d = match ? a->download : begin(a, kind);
    if (!d) return false;
    if (!source || !*source || strnlen(source, PATH_MAX) == PATH_MAX ||
        (unsigned)kind > DOWNLOAD_ATMOS_SPEAKERS)
        return status(a, "Choose an audio source");
    bool remote = source[0] != '/';
    char path[PATH_MAX];
    if (d->play) {
        if (remote) return start_stream(a, source);
    } else if (atmosphere(kind)) {
        if (remote) return status(a, "Choose a local Atmos file");
        if (!download_atmos_available()) return status(a, "The pear-atmos decoder is unavailable");
    } else if (access("/usr/bin/ffmpeg", X_OK))
        return status(a, "Install FFmpeg first");
    if (remote) {
        if (a->offline) return status(a, "Downloads require an online session");
        if (access("/usr/bin/curl", X_OK)) return status(a, "Install curl first");
        if (!remote_name(source, match ? NULL : path))
            return status(a, "Choose an HTTPS link ending in an audio filename");
    } else {
        if (kind == DOWNLOAD_AUDIO) return status(a, "Choose a direct HTTPS audio link");
        COPY(path, source);
    }
    if (match) {
        COPY(d->ext, ".flac");
        if (!remote && !(d->format = local_demuxer(path))) return status(a, "Unsupported audio filename");
    } else if (!filename(d, path))
        return status(a, "Unsupported audio filename");
    if (!remote) {
        d->input = open_checked(path, O_RDONLY | O_NONBLOCK);
        struct stat st;
        if (d->input < 0 || fstat(d->input, &st) || !S_ISREG(st.st_mode) || !st.st_size ||
            st.st_size > (off_t)16 * 1024 * 1024 * 1024) {
            cleanup(d);
            return status(a, "Choose a regular local audio file without symlinks");
        }
        if (match &&
            (st.st_dev != match->file.st_dev || st.st_ino != match->file.st_ino ||
             st.st_size != match->file.st_size || st.st_ctim.tv_sec != match->file.st_ctim.tv_sec ||
             st.st_ctim.tv_nsec != match->file.st_ctim.tv_nsec)) {
            cleanup(d);
            return status(a, "Your file changed during lookup. Try again.");
        }
    }
    if (d->play && match) {
        bool ok = play_source(a, match->info);
        cleanup(d);
        return ok;
    }
    if (!stage(d)) {
        cleanup(d);
        return status(a, "Could not prepare ~/Music/Pear Music");
    }
    if (!launch(a, remote ? FETCH : atmosphere(kind) ? RENDER : ENCODE, source)) {
        cleanup(d);
        return status(a, "Could not start the audio job");
    }
    return true;
}
bool download_start(struct app *a, enum download_kind kind, const char *source) {
    return start(a, kind, source, NULL);
}
static void resolve(struct app *a, bool ok) {
    struct download *d = a->download;
    struct source response;
    ok = ok && recv(d->input, &response, sizeof response, MSG_DONTWAIT) == sizeof response;
    closefd(&d->input);
    if (!ok) {
        status(a, d->cancelled ? "Cancelled"
                  : d->timeout ? "Source lookup timed out"
                               : "Could not check your music sources");
        return;
    }
    switch (response.result) {
    case FOUND:
        start(a, DOWNLOAD_FLAC, response.path, &response);
        break;
    case AMBIGUOUS:
        status(a, "Multiple copies found. Name one file with its catalog ID.");
        break;
    case BAD_MANIFEST:
        status(a, "Check your music source JSON and its HTTPS links");
        break;
    case BAD_FLAC:
        status(a,"The matched source does not have a valid FLAC header and frame.");
        break;
    case BAD_FOLDER:
        status(a, "Could not scan your configured music folder");
        break;
    default:
        status(a, "No matching unprotected copy in your music sources");
        break;
    }
}
void download_event(struct app *a, uint64_t tag, int res, bool more) {
    struct download *d = a->download;
    if (!download_active(a)) return;
    if (tag == STREAM_READY && d->stage == STREAM && d->input >= 0) {
        if (res >= 0 && (res & (POLLIN | POLLHUP))) stream_ready(a);
        else signal_job(d);
    } else if (tag == CHILD) {
        if (res < 0) signal_job(d);
        bool ok = reap(a) && !d->cancelled && !d->timeout && res >= 0;
        if (d->superseded) {
            // A fresh playback request owns the main status line now.
            cleanup(d);
            COPY(d->message, "Cancelled");
            return;
        }
        if (d->stage == STREAM) {
            // A very small stream can complete before its readable event.
            if (d->input >= 0 && ok) stream_ready(a);
            if (!d->handed_off)
                status(a, d->cancelled ? "Cancelled"
                          : d->timeout ? "FLAC stream timed out"
                                       : "HTTPS source unavailable or invalid FLAC.");
            else if (!ok && a->local.lossless_pipe)
                status(a, d->cancelled ? "FLAC stream cancelled" : "FLAC stream interrupted.");
            cleanup(d);
            return;
        }
        if (d->stage == MATCH) {
            resolve(a, ok);
            return;
        }
        if (d->stage == FETCH && ok) {
            d->input = openat(d->tmp, "input", O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
            struct stat st;
            if (d->input >= 0 && !fstat(d->input, &st) && S_ISREG(st.st_mode) && st.st_size > 0 &&
                st.st_size <= 512 * 1024 * 1024 && (d->format || (d->format = header_format(d->input))) &&
                launch(a, d->kind == DOWNLOAD_AUDIO ? VERIFY : ENCODE, NULL))
                return;
            ok = false;
        }
        finish(a, ok);
    } else if (tag == TIME_LIMIT) {
        d->timeout = true;
        signal_job(d);
    } else if (tag == CONFIG) {
        closefd(&d->config);
        if (res < 0) signal_job(d);
    } else if (tag == PROGRESS) {
        struct stat st;
        const char *name = d->stage == ENCODE ? "render.flac" : "input";
        if (!d->cancelled && d->stage != RENDER && !fstatat(d->tmp, name, &st, AT_SYMLINK_NOFOLLOW)) {
            snprintf(d->message, sizeof d->message, "%s · %.1f MiB", label(d->stage),
                     (double)st.st_size / (1024 * 1024));
            a->dirty = true;
        }
        if (!more && res == -ETIME) ring_timeout(a->ring, 500, PROGRESS, false);
    }
}
void download_cancel(struct app *a) {
    if (!download_active(a)) return;
    a->download->cancelled = true;
    signal_job(a->download);
    status(a, "Cancelling…");
}
void download_free(struct app *a) {
    if (!a->download) return;
    if (download_active(a)) {
        signal_job(a->download);
        reap(a);
    }
    cleanup(a->download);
    a->download = NULL;
}
