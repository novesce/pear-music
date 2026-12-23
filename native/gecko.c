// SPDX-License-Identifier: GPL-3.0-only
// Native GeckoInstaller.cs port. Only a new, authenticated release may
// change gecko/current. Existing releases and Firefox profiles stay intact.
#include "gecko.h"
#include "sys.h"
#include <dirent.h>
#include <fcntl.h>
#include <jansson.h>
#include <linux/fs.h>
#include <linux/openat2.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>

#define NIGHTLY "/pub/firefox/nightly/latest-mozilla-central/"
#define SOURCE "https://archive.mozilla.org" NIGHTLY
#define SUFFIX ".en-US.linux-x86_64.tar.xz"
#define PRIMARY "14F26682D0916CDD81E37B6D61B7B526D98F0353"
#define SIGNER "827E658608679618CD349F93678E455D76767AA3"
#define DISABLED ".no-auto-update"
#define CHECK_MS (30u * 60u * 1000u)

enum phase { PROGRESS, ERROR, CURRENT, INSTALL };
struct update {
    enum phase phase;
    char message[160];
};
struct gecko {
    int root, stage, lock, fd;
    pid_t pid;
    char build[15], tmp[48], message[160];
    bool automatic, success, armed;
};

static int directory(int parent, const char *name, bool create) {
    if (create && mkdirat(parent, name, 0700) && errno != EEXIST) return -1;
    struct open_how how = {.flags = O_DIRECTORY | O_CLOEXEC | O_RDONLY, .resolve = RESOLVE_NO_SYMLINKS};
    long fd = pear_syscall6(SYS_openat2, parent, (long)name, (long)&how, sizeof how, 0, 0);
    if (fd < 0) return -1;
    struct stat st;
    if (!fstat((int)fd, &st) && st.st_uid == getuid() && !(st.st_mode & 0022)) return (int)fd;
    close((int)fd);
    return -1;
}
static int open_root(const struct app *a, bool create) {
    if (a->root[0] != '/') return -1;
    int base = directory(AT_FDCWD, a->root, create);
    if (base < 0) return -1;
    int fd = directory(base, "gecko", create);
    close(base);
    return fd;
}
static bool contents(int dir, const char *name, char *data, size_t cap) {
    int fd = openat(dir, name, O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_RDONLY);
    if (fd < 0) return false;
    struct stat st;
    size_t used = 0;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 && (size_t)st.st_size < cap) {
        while (used < (size_t)st.st_size) {
            ssize_t n = read(fd, data + used, (size_t)st.st_size - used);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                used = 0;
                break;
            }
            used += (size_t)n;
        }
    }
    close(fd);
    data[used] = 0;
    return used && !memchr(data, 0, used);
}
static bool valid_build(const char *s) {
    if (!s || strlen(s) != 14 || strspn(s, "0123456789") != 14) return false;
    struct tm t = {0};
    char check[16];
    return strptime(s, "%Y%m%d%H%M%S", &t) && timegm(&t) > 0 &&
           strftime(check, sizeof check, "%Y%m%d%H%M%S", &t) == 14 && !strcmp(check, s);
}
static bool read_build(int dir, char id[15]) {
    struct stat st;
    char ini[65537], *rest = ini, *line;
    if (dir < 0 || fstatat(dir, "firefox", &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode) ||
        !(st.st_mode & 0100) || st.st_size <= 0 || !contents(dir, "application.ini", ini, sizeof ini))
        return false;
    bool nightly = false;
    const char *build = NULL;
    while ((line = strsep(&rest, "\r\n"))) {
        if (!strcmp(line, "RemotingName=firefox-nightly")) nightly = true;
        if (!strncmp(line, "BuildID=", 8)) {
            if (build) return false;
            build = line + 8;
        }
    }
    if (!nightly || !valid_build(build)) return false;
    memcpy(id, build, 15);
    return true;
}
static bool installed(int root, char id[15]) {
    char relative[40];
    *id = 0;
    ssize_t n = readlinkat(root, "current", relative, sizeof relative - 1);
    if (n < 0) return errno == ENOENT;
    relative[n] = 0;
    if (strncmp(relative, "releases/", 9) || !valid_build(relative + 9)) return false;
    int dir = directory(root, relative, false);
    if (dir < 0) return false;
    // Older installations could be updated in place by Nightly itself.
    // Use the actual newer build as the rollback floor, never a lower one.
    bool ok = read_build(dir, id) && strcmp(id, relative + 9) >= 0;
    close(dir);
    if (!ok) *id = 0;
    return ok;
}
static bool archive_name(const char *index, char name[96], char version[16]) {
    const char prefix[] = "href=\"" NIGHTLY "firefox-";
    while ((index = strstr(index, prefix))) {
        const char *v = index + sizeof prefix - 1;
        index = v;
        unsigned widths[] = {4, 3, 3};
        const char separators[] = {'.', 'a', 0};
        bool valid = true;
        for (int i = 0; i < 3; ++i) {
            size_t n = strspn(index, "0123456789");
            if (!n || n > widths[i]) {
                valid = false;
                break;
            }
            index += n;
            if (i < 2 && *index != separators[i]) {
                valid = false;
                break;
            }
            if (i < 2) ++index;
        }
        if (!valid || strncmp(index, SUFFIX "\"", sizeof SUFFIX)) continue;
        memcpy(version, v, index - v);
        version[index - v] = 0;
        snprintf(name, 96, "firefox-%s" SUFFIX, version);
        return true;
    }
    return false;
}
// 1 for current, 0 for an available update, -1 for untrusted or missing metadata.
static int up_to_date(const char *id, const char *version) {
    char text[16385];
    if (!contents(AT_FDCWD, "metadata", text, sizeof text)) return -1;
    json_t *json = json_loads(text, JSON_REJECT_DUPLICATES, NULL);
    const char *keys[] = {"buildid", "moz_app_name", "moz_update_channel", "moz_pkg_platform",
                          "moz_app_version"};
    const char *expected[] = {id, "firefox", "nightly", "linux-x86_64", version};
    bool ok = json_is_object(json), current = false;
    for (size_t i = 0; ok && i < LEN(keys); ++i) {
        const char *s = json_string_value(json_object_get(json, keys[i]));
        ok = s && (i == 0 ? valid_build(s) : !strcmp(s, expected[i]));
        if (ok && !i) current = strcmp(s, id) <= 0;
    }
    json_decref(json);
    return ok ? current : -1;
}
// Pin both Mozilla fingerprints from GeckoInstaller.cs. Ignoring KEYEXPIRED
// for unrelated historic subkeys does not permit an expired signing key.
static bool valid_signature(char *status) {
    bool good = false, started = false;
    char *line;
    while ((line = strsep(&status, "\n"))) {
        char *parts[13], *save = NULL, *word = strtok_r(line, " \r", &save);
        size_t n = 0;
        while (word && n < LEN(parts)) {
            parts[n++] = word;
            word = strtok_r(NULL, " \r", &save);
        }
        if (n < 2 || strcmp(parts[0], "[GNUPG:]")) continue;
        const char *type = parts[1];
        if (!strcmp(type, "NEWSIG")) {
            if (started) return false;
            started = true;
        } else if (!strcmp(type, "VALIDSIG")) {
            if (!started || good || n != 12 || strcmp(parts[2], SIGNER) || strcmp(parts[11], PRIMARY) ||
                (strcmp(parts[9], "8") && strcmp(parts[9], "9") && strcmp(parts[9], "10")) ||
                strcmp(parts[10], "00"))
                return false;
            good = true;
        } else if (!strcmp(type, "EXPKEYSIG") || !strcmp(type, "EXPSIG") || !strcmp(type, "REVKEYSIG") ||
                   !strcmp(type, "BADSIG") || !strcmp(type, "ERRSIG") || !strcmp(type, "NO_PUBKEY") ||
                   !strcmp(type, "FAILURE") || !strcmp(type, "ERROR"))
            return false;
    }
    return good;
}

static bool command(char *const argv[], char *data, size_t cap) {
    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC)) return false;
    pid_t owner = getpid(), pid = fork();
    if (!pid) {
        char *const env[] = {"PATH=/usr/bin:/bin", "LANG=C", "LC_ALL=C", "HOME=.", "TMPDIR=.", NULL};
        int nil = open("/dev/null", O_RDWR);
        if (nil < 0 || prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != owner ||
            dup2(nil, 0) < 0 || dup2(data ? pipefd[1] : nil, 1) < 0 || dup2(nil, 2) < 0 ||
            pear_syscall6(SYS_close_range, 3, UINT_MAX, 0, 0, 0, 0) < 0)
            _exit(125);
        execve(argv[0], argv, env);
        _exit(127);
    }
    close(pipefd[1]);
    if (pid < 0) {
        close(pipefd[0]);
        return false;
    }
    size_t used = 0;
    bool ok = true;
    while (data) {
        if (used >= cap - 1) {
            ok = false;
            break;
        }
        ssize_t n = read(pipefd[0], data + used, cap - 1 - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ok = !n;
            break;
        }
        used += (size_t)n;
    }
    close(pipefd[0]);
    if (data) {
        data[used] = 0;
        ok = ok && !memchr(data, 0, used);
    }
    int code = 0;
    pid_t child;
    do
        child = waitpid(pid, &code, 0);
    while (child < 0 && errno == EINTR);
    return ok && child == pid && WIFEXITED(code) && !WEXITSTATUS(code);
}
static bool fetch_file(const char *key, char *name, unsigned limit) {
    char url[256], size[20], code[16];
    if (snprintf(url, sizeof url, SOURCE "%s", key) >= (int)sizeof url) return false;
    snprintf(size, sizeof size, "%u", limit);
    char *const args[] = {"/usr/bin/curl",
                          "-q",
                          "--silent",
                          "--fail",
                          "--globoff",
                          "--proto",
                          "=https",
                          "--max-filesize",
                          size,
                          "--max-time",
                          limit > MIB ? "540" : "20",
                          "--connect-timeout",
                          "12",
                          "--output",
                          name,
                          "--write-out",
                          "%{http_code}",
                          url,
                          NULL};
    struct stat st;
    return command(args, code, sizeof code) && !strcmp(code, "200") &&
           !fstatat(AT_FDCWD, name, &st, AT_SYMLINK_NOFOLLOW) && S_ISREG(st.st_mode) && st.st_size > 0 &&
           st.st_size <= limit;
}
static void report(enum phase phase, const char *text) {
    struct update event = {.phase = phase};
    COPY(event.message, text);
    if (send(3, &event, sizeof event, MSG_NOSIGNAL) != sizeof event) _exit(1);
}
static void prune_old(const char *existing);

// Pear owns updates for its private copy only. Prevent Nightly from
// rewriting the live files behind the versioned symlink.
static bool manage_build(const char *existing) {
    char next[15];
    int dir = directory(AT_FDCWD, "firefox", false);
    if (dir < 0) return false;
    int policy = directory(dir, "distribution", true);
    bool ok = read_build(dir, next) && policy >= 0;
    if (ok) {
        static const char json[] = "{\"policies\":{\"DisableAppUpdate\":true}}\n";
        int fd = openat(policy, "policies.json", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        ok = fd >= 0 && write(fd, json, sizeof json - 1) == sizeof json - 1;
        if (fd >= 0) close(fd);
    }
    if (policy >= 0) close(policy);
    if (ok) {
        int fd = openat(dir, ".pear-managed", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        ok = fd >= 0;
        if (fd >= 0) close(fd);
    }
    close(dir);
    if (ok && *existing && strcmp(next, existing) > 0) prune_old(existing);
    return ok;
}
static void worker(const char *existing) {
    struct area mem = area_new(MIB + 1, false);
    char name[96], version[16], key[120];
    report(PROGRESS, "Checking Mozilla’s Firefox Nightly builds…");
    if (!mem.base || !fetch_file("", "index", MIB) || !contents(AT_FDCWD, "index", mem.base, mem.size) ||
        !archive_name(mem.base, name, version)) {
        report(ERROR,
               "Could not find Mozilla’s x86-64 Nightly archive. Check curl and your connection.");
        return;
    }
    if (*existing) {
        snprintf(key, sizeof key, "%.*s.json", (int)strlen(name) - 7, name);
        int current = fetch_file(key, "metadata", 16384) ? up_to_date(existing, version) : -1;
        if (current < 0) {
            report(ERROR, "Could not check Nightly. Keeping the installed browser.");
            return;
        }
        if (current) {
            report(CURRENT, "Private Firefox Nightly is already current.");
            return;
        }
    }
    snprintf(key, sizeof key, "%s.asc", name);
    report(PROGRESS, "Downloading Firefox Nightly and Mozilla’s signature…");
    if (!fetch_file("KEY", "KEY", 256 * 1024) || !fetch_file(key, "signature", 32 * 1024) ||
        !fetch_file(name, "nightly.tar.xz", 256 * MIB)) {
        report(ERROR, "Mozilla download failed. Check your connection and disk space.");
        return;
    }
    report(PROGRESS, "Verifying Mozilla’s release signature…");
    char home[PATH_MAX];
    if (!getcwd(home, sizeof home)) {
        report(ERROR, "Unable to open the temporary keyring.");
        return;
    }
#define GPG                                                                                             \
    "/usr/bin/gpg", "--batch", "--no-options", "--homedir", home, "--no-autostart",                     \
        "--no-auto-key-retrieve", "--no-tty"
    // A local, read-only keyring needs no agent socket, even on long XDG paths.
    char *decode[] = {GPG, "--output", "mozilla.gpg", "--dearmor", "KEY", NULL};
    char *verify[] = {GPG, "--no-default-keyring", "--keyring", "./mozilla.gpg", "--status-fd=1",
                      "--verify", "signature", "nightly.tar.xz", NULL};
#undef GPG
    if (!command(decode, NULL, 0) || !command(verify, mem.base, 65536) || !valid_signature(mem.base)) {
        report(ERROR, "Mozilla signature check failed. The existing runtime was left intact.");
        return;
    }
    report(PROGRESS, "Unpacking verified Firefox Nightly…");
    char *unpack[] = {
        "/usr/bin/tar",   "--extract", "--xz", "--no-same-owner", "--no-same-permissions", "--file",
        "nightly.tar.xz", "firefox",   NULL};
    if (!command(unpack, NULL, 0)) {
        report(ERROR, "Could not extract Firefox. Check tar, xz and disk space.");
        return;
    }
    if (!manage_build(existing)) {
        report(ERROR, "The verified runtime could not be installed. Your current build is unchanged.");
        return;
    }
    report(INSTALL, "Private Firefox Nightly is ready for the next browser session.");
}

// The parent holds the advisory lock and publishes only after the verifier
// exits successfully. Cancellation cannot replace the active symlink.
static void clear_stage(int fd, int depth) {
    DIR *dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        if (!unlinkat(fd, name, 0) || errno != EISDIR || depth <= 0) continue;
        int child = openat(fd, name, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (child >= 0) {
            clear_stage(child, depth - 1);
            unlinkat(fd, name, AT_REMOVEDIR);
        }
    }
    closedir(dir);
}
// A Nightly tree is several hundred MB. Keep the current build as a
// fallback, plus any older browser still locked by a player. Only collect
// versioned trees created by this updater, never profiles or legacy files.
static void prune_old(const char *existing) {
    int releases = directory(AT_FDCWD, "../releases", false);
    if (releases < 0) return;
    DIR *list = fdopendir(releases);
    if (!list) {
        close(releases);
        return;
    }
    struct dirent *item;
    while ((item = readdir(list))) {
        const char *name = item->d_name;
        if (!valid_build(name) || strcmp(name, existing) >= 0) continue;
        int dir = directory(releases, name, false);
        if (dir < 0) continue;
        char id[15];
        struct stat marker;
        int exe = openat(dir, "firefox", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (exe >= 0 && !flock(exe, LOCK_EX | LOCK_NB) &&
            !fstatat(dir, ".pear-managed", &marker, AT_SYMLINK_NOFOLLOW) && S_ISREG(marker.st_mode) &&
            read_build(dir, id) && !strcmp(id, name)) {
            clear_stage(dir, 32);
            unlinkat(releases, name, AT_REMOVEDIR);
        } else {
            close(dir);
        }
        if (exe >= 0) close(exe);
    }
    closedir(list);
}
static void cleanup(struct gecko *g) {
    if (g->stage >= 0) {
        // Btrfs can cap readdir at the last entry present when the fd was
        // opened. The worker populated this directory after prepare().
        int populated = directory(g->stage, ".", false);
        close(g->stage);
        if (populated >= 0) clear_stage(populated, 32);
    }
    if (*g->tmp && g->root >= 0) unlinkat(g->root, g->tmp, AT_REMOVEDIR);
    if (g->root >= 0) close(g->root);
    if (g->lock >= 0) close(g->lock);
    if (g->fd >= 0) close(g->fd);
    g->root = g->stage = g->lock = g->fd = -1;
    g->tmp[0] = 0;
}
static bool prepare(struct app *a) {
    struct gecko *g = a->gecko;
    g->root = open_root(a, true);
    if (g->root < 0) return false;
    g->lock =
        openat(g->root, ".install.lock", O_CREAT | O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW, 0600);
    struct stat st;
    if (g->lock < 0 || fstat(g->lock, &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
        flock(g->lock, LOCK_EX | LOCK_NB) || !installed(g->root, g->build))
        return false;
    uint64_t nonce;
    if (getrandom(&nonce, sizeof nonce, 0) != sizeof nonce) return false;
    char name[48];
    snprintf(name, sizeof name, ".install-%016llx", (unsigned long long)nonce);
    if (mkdirat(g->root, name, 0700)) return false;
    COPY(g->tmp, name);
    g->stage = directory(g->root, name, false);
    return g->stage >= 0;
}
static enum phase publish(struct gecko *g) {
    char next[15], relative[32];
    int source = directory(g->stage, "firefox", false);
    if (source < 0) return ERROR;
    bool valid = read_build(source, next);
    close(source);
    if (!valid || !installed(g->root, g->build)) return ERROR;
    if (strcmp(g->build, next) >= 0) return CURRENT;
    int releases = directory(g->root, "releases", true);
    if (releases < 0) return ERROR;
    snprintf(relative, sizeof relative, "releases/%s", next);
    bool ok = !symlinkat(relative, g->stage, "next") &&
              !pear_syscall6(SYS_renameat2, g->stage, (long)"firefox", releases, (long)next,
                             RENAME_NOREPLACE, 0);
    if (ok && renameat(g->stage, "next", g->root, "current")) {
        renameat(releases, next, g->stage, "firefox");
        ok = false;
    }
    close(releases);
    if (!ok) return ERROR;
    COPY(g->build, next);
    return INSTALL;
}
static bool status(struct app *a, const char *text) {
    if (a->gecko) COPY(a->gecko->message, text);
    COPY(a->status, text);
    a->dirty = true;
    return false;
}
const char *gecko_build(const struct app *a) {
    return a->gecko ? a->gecko->build : "";
}
const char *gecko_status(const struct app *a) {
    return a->gecko ? a->gecko->message : "";
}
bool gecko_busy(const struct app *a) {
    return a->gecko && a->gecko->pid > 0;
}
bool gecko_automatic(const struct app *a) {
    return a->gecko && a->gecko->automatic;
}

// Startup covers missed releases while Pear was closed. The one-shot timer
// also covers sessions that stay open for days, without a polling thread.
static void auto_check(struct app *a) {
    struct gecko *g = a->gecko;
    const char *override = getenv("PEAR_FIREFOX");
    if (!a->ring || !g->automatic || a->offline || a->guest || (override && *override)) return;
    if (!g->armed) g->armed = ring_timeout(a->ring, CHECK_MS, GECKO_CHECK, false);
    if (!gecko_busy(a)) gecko_install(a);
}
bool gecko_schedule(struct app *a, bool enable) {
    struct gecko *g = a->gecko;
    if (!g || a->guest) return false;
    int root = open_root(a, true);
    if (root < 0) return status(a, "Could not open the private browser folder.");
    bool ok;
    if (enable) {
        ok = !unlinkat(root, DISABLED, 0) || errno == ENOENT;
    } else {
        int fd = openat(root, DISABLED, O_CREAT | O_WRONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
        ok = fd >= 0;
        if (ok) close(fd);
    }
    close(root);
    if (!ok) return status(a, "Could not save automatic update settings.");
    g->automatic = enable;
    if (enable) {
        auto_check(a);
    } else {
        if (g->armed) ring_unwatch(a->ring, GECKO_CHECK);
        g->armed = false;
        status(a, "Automatic Nightly updates disabled.");
    }
    return true;
}
bool gecko_open(struct app *a) {
    if (a->guest || a->gecko) return true;
    struct gecko *g = take(&a->storage, sizeof *g);
    if (!g) return false;
    a->gecko = g;
    *g = (struct gecko){.root = -1, .stage = -1, .lock = -1, .fd = -1, .automatic = true};
    int root = open_root(a, false);
    if (root >= 0) {
        installed(root, g->build);
        struct stat st;
        g->automatic = fstatat(root, DISABLED, &st, AT_SYMLINK_NOFOLLOW) && errno == ENOENT;
        close(root);
    }
    auto_check(a);
    return true;
}
static void finish(struct app *a, enum phase phase, const char *text, bool cancel) {
    struct gecko *g = a->gecko;
    if (!gecko_busy(a)) return;
    ring_unwatch(a->ring, GECKO_START);
    ring_unwatch(a->ring, GECKO_LIMIT);
    if (cancel && kill(-g->pid, SIGKILL) < 0) kill(g->pid, SIGKILL);
    int code = 0;
    pid_t pid;
    do
        pid = waitpid(g->pid, &code, 0);
    while (pid < 0 && errno == EINTR);
    g->pid = 0;
    if (!cancel && (pid < 0 || !WIFEXITED(code) || WEXITSTATUS(code))) {
        phase = ERROR;
        text = "The private runtime helper failed.";
    }
    if (phase == INSTALL) {
        phase = publish(g);
        if (phase == ERROR)
            text = "The verified runtime could not be installed. Your current build is unchanged.";
        if (phase == CURRENT) text = "Private Firefox Nightly is already current.";
    }
    g->success = phase == CURRENT || phase == INSTALL;
    cleanup(g);
    status(a, text);
}
void gecko_cancel(struct app *a) {
    finish(a, ERROR, "Firefox update cancelled.", true);
}
void gecko_close(struct app *a) {
    if (a->gecko && a->gecko->armed) ring_unwatch(a->ring, GECKO_CHECK);
    gecko_cancel(a);
    a->gecko = NULL;
}
bool gecko_install(struct app *a) {
#if !defined(__x86_64__)
    return status(a, "The packaged Nightly installer supports Linux x86-64 only.");
#endif
    if (a->guest || !a->gecko || !a->ring || gecko_busy(a)) return false;
    if (a->offline) return status(a, "Go online to update private Firefox Nightly.");
    struct gecko *g = a->gecko;
    g->success = false;
    int pair[2];
    if (!prepare(a) || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair)) {
        cleanup(g);
        return status(
            a, "Could not lock the private runtime. Check permissions or another update in progress.");
    }
    pid_t parent = getpid(), pid = fork();
    if (!pid) {
        sigset_t mask;
        sigemptyset(&mask);
        umask(0077);
        struct rlimit limit = {512 * MIB, 512 * MIB};
        if (setpgid(0, 0) || prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != parent ||
            prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || sigprocmask(SIG_SETMASK, &mask, NULL) ||
            setrlimit(RLIMIT_FSIZE, &limit) || fchdir(g->stage) || dup2(pair[1], 3) < 0 ||
            pear_syscall6(SYS_close_range, 4, UINT_MAX, 0, 0, 0, 0) < 0)
            _exit(125);
        ring_pin_worker(a->ring);
        setpriority(PRIO_PROCESS, 0, 10);
        worker(g->build);
        _exit(0);
    }
    close(pair[1]);
    g->fd = pair[0];
    if (pid < 0) {
        cleanup(g);
        return status(a, "Could not start the private runtime installer.");
    }
    g->pid = pid;
    if (!ring_recv(a->ring, g->fd, GECKO_START) || !ring_timeout(a->ring, 600000, GECKO_LIMIT, false)) {
        finish(a, ERROR, "Could not monitor the private runtime installer.", true);
        return false;
    }
    status(a, "Checking Mozilla’s Firefox Nightly builds…");
    return true;
}
bool gecko_event(struct app *a, uint64_t tag, int result, bool more) {
    if (tag == GECKO_CHECK && a->gecko && a->gecko->armed) {
        a->gecko->armed = false;
        if (result == -ETIME) auto_check(a);
        return gecko_busy(a);
    }
    if (!gecko_busy(a)) return false;
    if (tag == GECKO_LIMIT) {
        finish(a, ERROR, "Firefox update timed out.", true);
        return true;
    }
    if (tag != GECKO_START) return false;
    struct update event;
    if (result != sizeof event || !ring_data(a->ring)) {
        finish(a, ERROR, "The private runtime helper stopped unexpectedly.", true);
        return true;
    }
    memcpy(&event, ring_data(a->ring), sizeof event);
    if (event.phase != PROGRESS)
        finish(a, event.phase, event.message, false);
    else if (!more && !ring_recv(a->ring, a->gecko->fd, GECKO_START))
        finish(a, ERROR, "Could not monitor the private runtime update.", true);
    else
        status(a, event.message);
    return true;
}
int gecko_cli(bool scheduled) {
    struct area mem = area_new(sizeof(struct app) + MIB, false);
    struct app *a = take(&mem, sizeof *a);
    if (!a) {
        area_free(&mem);
        return 1;
    }
    int code = 1;
    a->storage = mem;
    if (!data_dirs(a) || !restrict_self() || !gecko_open(a)) goto out;
    if (scheduled && (!gecko_automatic(a) || !*gecko_build(a))) {
        code = 0;
        goto out;
    }
    a->ring = ring_open(false);
    if (!a->ring || !gecko_install(a)) goto out;
    while (gecko_busy(a)) {
        uint64_t tag;
        int res;
        bool more;
        if (ring_next(a->ring, &tag, &res, &more, true) != 1) goto out;
        gecko_event(a, tag, res, more);
    }
    code = a->gecko->success ? 0 : 1;
out:
    if (*gecko_status(a)) fprintf(code ? stderr : stdout, "%s\n", gecko_status(a));
    gecko_close(a);
    if (a->ring) ring_close(a->ring);
    area_free(&mem);
    return code;
}
