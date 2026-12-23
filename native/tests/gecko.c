// SPDX-License-Identifier: GPL-3.0-only
// All helpers are intercepted. No downloads, real browser, GnuPG home,
// timers or desktop data. Fake signatures only exercise parser and gates.
#include "gecko.h"
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define SOURCE "https://archive.mozilla.org/pub/firefox/nightly/latest-mozilla-central/"
#define LINK "href=\"/pub/firefox/nightly/latest-mozilla-central/"
#define FILEBASE "firefox-172.0a1.en-US.linux-x86_64"
#define PRIMARY "14F26682D0916CDD81E37B6D61B7B526D98F0353"
#define SIGNER "827E658608679618CD349F93678E455D76767AA3"
#define FIRST "20261201000000"
#define NEWER "20261217000000"
#define OLD "20250101000000"
#define GECKO_DIR "pear-music/gecko/"
#define THIRD "20261218000000"
#define FOURTH "20261219000000"

enum fixture {
    VALID,
    CURRENT,
    INVALID_DATE,
    BAD_ARCHIVE,
    REDIRECT,
    WRONG_PRIMARY,
    WRONG_SIGNER,
    WEAK_HASH,
    EXPIRED,
    DUPLICATE,
    OLDER,
    UPDATE,
    UPDATE_AGAIN,
    UPDATE_LAST,
    BAD_METADATA,
    NON_NIGHTLY,
    STALL
};
static enum fixture mode;
static char base[] = "/tmp/pear-nightly-XXXXXX";
static struct app a;
// Deliberately fail to link if built without --wrap=execve.
extern int __real_execve(const char *, char *const[], char *const[]);
static int (*volatile original)(const char *, char *const[], char *const[]) = __real_execve;
static void put(const char *path, const char *text, mode_t perms) {
    int fd = open(path, O_CREAT | O_EXCL | O_NOFOLLOW | O_WRONLY, perms);
    assert(fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text));
    close(fd);
}
static const char *arg(char *const argv[], const char *name) {
    for (int i = 1; argv[i]; ++i)
        if (!strcmp(argv[i], name)) return argv[i + 1];
    return NULL;
}
__attribute__((used, externally_visible)) int __wrap_execve(const char *program, char *const args[],
                                                            char *const environment[]) {
    assert(!strcmp(args[0], program));
    for (int i = 0; environment[i]; ++i) {
        assert(strncmp(environment[i], "TAR_OPTIONS=", 12) && strncmp(environment[i], "GNUPGHOME=", 10));
        assert(strncmp(environment[i], "CURL_HOME=", 10) && strncmp(environment[i], "XZ_DEFAULTS=", 12));
    }
    if (!strcmp(program, "/usr/bin/curl")) {
        assert(!strcmp(args[1], "-q") && !strcmp(arg(args, "--proto"), "=https") &&
               !arg(args, "--location"));
        const char *file = arg(args, "--output");
        const char *url = args[1];
        for (int i = 2; args[i]; ++i)
            url = args[i];
        assert(!strncmp(url, SOURCE, strlen(SOURCE)));
        if (!strcmp(url, SOURCE) && !strcmp(file, "index")) {
            if (mode == STALL)
                for (;;)
                    pause();
            put(file, mode == BAD_ARCHIVE ? LINK "../" FILEBASE ".tar.xz\"" : LINK FILEBASE ".tar.xz\"",
                0600);
        } else if (!strcmp(url, SOURCE FILEBASE ".json") && !strcmp(file, "metadata")) {
            char metadata[256];
            snprintf(metadata, sizeof metadata,
                     "{\"buildid\":\"%s\",\"moz_app_name\":\"firefox\",\"moz_app_version\":\"172.0a1\","
                     "\"moz_update_channel\":\"nightly\",\"moz_pkg_platform\":\"linux-x86_64\"}",
                     mode == CURRENT ? FIRST : mode == BAD_METADATA ? "0" : FOURTH);
            put(file, metadata, 0600);
        } else {
            if (mode == CURRENT || mode == BAD_METADATA) _exit(91);
            assert((!strcmp(url, SOURCE "KEY") && !strcmp(file, "KEY")) ||
                   (!strcmp(url, SOURCE FILEBASE ".tar.xz.asc") && !strcmp(file, "signature")) ||
                   (!strcmp(url, SOURCE FILEBASE ".tar.xz") && !strcmp(file, "nightly.tar.xz")));
            put(file, "fixture", 0600);
        }
        dprintf(1, "%s", mode == REDIRECT ? "301" : "200");
    } else if (!strcmp(program, "/usr/bin/gpg")) {
        char stage[PATH_MAX];
        assert(getcwd(stage, sizeof stage) && !strncmp(stage, base, strlen(base)) &&
               !strcmp(arg(args, "--homedir"), stage) && arg(args, "--no-options") &&
               arg(args, "--no-auto-key-retrieve"));
        if (arg(args, "--verify")) {
            assert(!strcmp(arg(args, "--verify"), "signature") && arg(args, "--status-fd=1") &&
                   arg(args, "--no-default-keyring") && !strcmp(arg(args, "--keyring"), "./mozilla.gpg"));
            for (int i = 0; i < (mode == DUPLICATE ? 2 : 1); ++i)
                dprintf(1,
                        "[GNUPG:] NEWSIG\n[GNUPG:] KEYEXPIRED 1684354261\n"
                        "[GNUPG:] VALIDSIG %s 2026-12-16 1797419323 0 4 0 1 %s 00 %s\n",
                        mode == WRONG_SIGNER ? PRIMARY : SIGNER, mode == WEAK_HASH ? "2" : "10",
                        mode == WRONG_PRIMARY ? SIGNER : PRIMARY);
            if (mode == EXPIRED) dprintf(1, "[GNUPG:] EXPKEYSIG 678E455D76767AA3 Test\n");
        } else
            assert(!strcmp(arg(args, "--dearmor"), "KEY") && !strcmp(arg(args, "--output"), "mozilla.gpg"));
    } else if (!strcmp(program, "/usr/bin/tar")) {
        assert(!strcmp(arg(args, "--file"), "nightly.tar.xz") && arg(args, "--no-same-owner"));
        const char *date = mode == INVALID_DATE ? "20269901000000"
                           : mode == UPDATE_AGAIN ? THIRD
                           : mode == UPDATE_LAST  ? FOURTH
                           : mode == UPDATE       ? NEWER
                           : mode == OLDER      ? OLD
                                                : FIRST;
        char ini[128];
        snprintf(ini, sizeof ini, "RemotingName=firefox%s\nBuildID=%s\n",
                 mode == NON_NIGHTLY ? "" : "-nightly", date);
        assert(!mkdir("firefox", 0700));
        put("firefox/firefox", "mock executable", 0700);
        put("firefox/application.ini", ini, 0600);
    } else
        _exit(92);
    _exit(0);
}
static void finish(void) {
    while (gecko_busy(&a)) {
        uint64_t tag;
        int r;
        bool more;
        assert(ring_next(a.ring, &tag, &r, &more, true) == 1);
        assert(tag >= GECKO_START && tag < GECKO_END);
        assert(gecko_event(&a, tag, r, more));
    }
    DIR *dir = opendir(GECKO_DIR);
    assert(dir);
    struct dirent *entry;
    while ((entry = readdir(dir)))
        assert(strncmp(entry->d_name, ".install-", 9));
    closedir(dir);
}
static void run(enum fixture scenario, const char *expected) {
    mode = scenario;
    assert(gecko_install(&a) && !gecko_install(&a));
    finish();
    if (!strstr(gecko_status(&a), expected))
        fprintf(stderr, "Scenario %d: %s\n", mode, gecko_status(&a));
    assert(strstr(gecko_status(&a), expected));
}
static void remove_release(const char *id) {
    char dir[128];
    snprintf(dir, sizeof dir, GECKO_DIR "releases/%s", id);
    assert(!chdir(dir));
    assert(!unlink("distribution/policies.json") && !rmdir("distribution") && !unlink(".pear-managed"));
    assert(!unlink("firefox") && !unlink("application.ini"));
    assert(!chdir(base) && !rmdir(dir));
}
int main(void) {
    assert(original);
#if !defined(__x86_64__)
    puts("Private Nightly installer is Linux x86-64 only.");
    return 0;
#endif
    alarm(20);
    assert(mkdtemp(base) && !chdir(base));
    assert(!setenv("HOME", base, 1) && !setenv("XDG_DATA_HOME", base, 1) &&
           !setenv("XDG_CONFIG_HOME", base, 1));
    assert(!setenv("TAR_OPTIONS", "bad", 1) && !setenv("GNUPGHOME", "unused", 1));
    unsetenv("PEAR_FIREFOX");
    a.offline = true;
    a.storage = area_new(MIB, false);
    a.ring = ring_open(false);
    assert(a.ring && data_dirs(&a) && gecko_open(&a));
    assert(!gecko_busy(&a) && gecko_automatic(&a) && !*gecko_build(&a));
    assert(!gecko_install(&a));
    a.offline = false;
    run(BAD_ARCHIVE, "Could not find");
    run(REDIRECT, "Could not find");
    run(WRONG_SIGNER, "signature check failed");
    run(WEAK_HASH, "signature check failed");
    run(EXPIRED, "signature check failed");
    run(DUPLICATE, "signature check failed");
    run(INVALID_DATE, "could not be installed");
    run(NON_NIGHTLY, "could not be installed");
    assert(!*gecko_build(&a) && access(GECKO_DIR "current", F_OK));
    run(VALID, "is ready");
    assert(!strcmp(gecko_build(&a), FIRST));
    run(CURRENT, "already current");
    run(BAD_METADATA, "Could not check");
    run(OLDER, "already current");
    run(WRONG_PRIMARY, "signature check failed");
    assert(!strcmp(gecko_build(&a), FIRST));
    int lock = open(GECKO_DIR ".install.lock", O_WRONLY);
    assert(lock >= 0 && !flock(lock, LOCK_EX | LOCK_NB));
    assert(!gecko_install(&a));
    close(lock);
    mode = STALL;
    assert(gecko_install(&a));
    gecko_cancel(&a);
    assert(!gecko_busy(&a) && strstr(gecko_status(&a), "cancelled"));
    assert(gecko_schedule(&a, false) && !gecko_automatic(&a));
    gecko_close(&a);
    mode = CURRENT;
    assert(gecko_open(&a) && !gecko_busy(&a) && !gecko_automatic(&a));
    assert(gecko_schedule(&a, true) && gecko_automatic(&a) && gecko_busy(&a));
    finish();
    gecko_close(&a);
    assert(gecko_open(&a) && gecko_busy(&a));
    finish();
    ring_unwatch(a.ring, GECKO_CHECK);
    assert(gecko_event(&a, GECKO_CHECK, -ETIME, false));
    finish();
    int pinned = open(GECKO_DIR "releases/" FIRST "/firefox", O_RDONLY);
    assert(pinned >= 0 && !flock(pinned, LOCK_SH | LOCK_NB));
    run(UPDATE, "is ready");
    run(UPDATE_AGAIN, "is ready");
    assert(!strcmp(gecko_build(&a), THIRD) && !access(GECKO_DIR "releases/" FIRST "/firefox", X_OK));
    close(pinned);
    run(UPDATE_LAST, "is ready");
    assert(!strcmp(gecko_build(&a), FOURTH) && access(GECKO_DIR "releases/" FIRST, F_OK) &&
           access(GECKO_DIR "releases/" NEWER, F_OK));
    gecko_close(&a);
    ring_close(a.ring);
    area_free(&a.storage);
    assert(!unlink(GECKO_DIR "current") && !unlink(GECKO_DIR ".install.lock"));
    remove_release(THIRD);
    remove_release(FOURTH);
    assert(!rmdir(GECKO_DIR "releases") && !rmdir(GECKO_DIR) && !rmdir("pear-music"));
    assert(!chdir("/tmp") && !rmdir(base));
    puts("Nightly package selection, signature gates, atomic upgrade, rollback prevention and automatic "
         "checks passed.");
}
