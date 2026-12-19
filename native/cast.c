// SPDX-License-Identifier: GPL-3.0-only
// One explicit discovery or Cast session per Pear instance. The worker owns
// the network, its disposable PipeWire sink and the encoder. Its bounded
// status channel only carries receiver labels, progress and errors.
#include "cast.h"
#include "cast_wire.h"
#include "firefox.h"
#include "output.h"
#include "sys.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <jansson.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>

enum { RECEIVERS = 32 };
struct cast {
    struct cast_device devices[RECEIVERS];
    int count, fd;
    pid_t pid;
    bool scanning, routed, live;
    char message[180], sink[48], address[32], last_meta_id[25], last_meta_name[128];
};

bool cast_endpoint(const char *s, struct sockaddr_in *address) {
    if (!s || !*s || strlen(s) > 21) return false;
    char ip[32];
    COPY(ip, s);
    char *port = strchr(ip, ':');
    int n = 8009;
    if (port) {
        *port++ = 0;
        if (!*port || strlen(port) > 5 || port[strspn(port, "0123456789")]) return false;
        n = atoi(port);
        if (n <= 1024 || n > 65535) return false;
    }
    *address = (struct sockaddr_in){.sin_family = AF_INET, .sin_port = htons(n)};
    if (inet_pton(AF_INET, ip, &address->sin_addr) != 1) return false;
    uint32_t x = ntohl(address->sin_addr.s_addr);
    return (x >> 24) == 10 || (x >> 20) == 0xac1 || (x >> 16) == 0xc0a8;
}

// Avahi's parsable discovery records use decimal byte escapes for service
// names. Labels are never interpolated into commands, hostnames or URLs.
static bool label(const char *s, char out[128]) {
    unsigned char raw[512] = {0};
    size_t n = 0;
    while (*s && *s != '"' && n < sizeof raw - 4) {
        unsigned v = (unsigned char)*s++;
        if (v == '\\' && strspn(s, "0123456789") >= 3) {
            v = (s[0] - '0') * 100 + (s[1] - '0') * 10 + s[2] - '0';
            s += 3;
            if (v > 255) return false;
        }
        if (v) raw[n++] = (unsigned char)v;
    }
    json_t *valid = json_string((char *)raw);
    if (!valid) return false;
    json_decref(valid);
    unsigned used = 0, chars = 0;
    bool space = false;
    for (unsigned i = 0; i < n && chars < 64;) {
        unsigned char c = raw[i];
        unsigned len = c < 128 ? 1 : c < 224 ? 2 : c < 240 ? 3 : 4;
        uint32_t cp = c < 128 ? c : c & (0x7f >> len);
        for (unsigned j = 1; j < len; ++j)
            cp = (cp << 6) | (raw[i + j] & 63);
        const unsigned char *p = raw + i;
        i += len;
        if (cp <= 32 || (cp >= 127 && cp <= 160)) {
            space = used > 0;
            continue;
        }
        if ((cp >= 0x200b && cp <= 0x200f) || (cp >= 0x2028 && cp <= 0x202e) ||
            (cp >= 0x2060 && cp <= 0x206f) || cp == 0xfeff || cp == 0x61c)
            continue;
        if (used + len + space >= 128 || chars + space >= 64) break;
        if (space) {
            out[used++] = ' ';
            ++chars;
        }
        memcpy(out + used, p, len);
        used += len;
        space = false;
        ++chars;
    }
    out[used] = 0;
    return used > 0;
}
bool cast_service(char *line, struct cast_device *device) {
    char *part[9];
    for (int i = 0; i < 9; i++)
        if (!(part[i] = strsep(&line, ";"))) return false;
    if (strcmp(part[0], "=") || strcmp(part[2], "IPv4") || strcmp(part[4], "_googlecast._tcp") ||
        strcmp(part[5], "local") || strpbrk(part[7], ":/") || !*part[8])
        return false;
    *device = (struct cast_device){0};
    if (snprintf(device->address, sizeof device->address, "%s:%s", part[7], part[8]) >=
        (int)sizeof device->address)
        return false;
    struct sockaddr_in sa;
    if (!cast_endpoint(device->address, &sa)) return false;
    const char *fn = line ? strstr(line, "\"fn=") : NULL;
    return label(fn ? fn + 4 : part[3], device->name);
}
bool cast_busy(const struct app *a) {
    return a->cast && a->cast->pid > 0;
}
bool cast_live(const struct app *a) {
    return a->cast && a->cast->live;
}
const char *cast_status(const struct app *a) {
    return a->cast ? a->cast->message : "";
}
int cast_count(const struct app *a) {
    return a->cast ? a->cast->count : 0;
}
const char *cast_name(const struct app *a, int i) {
    return i >= 0 && i < cast_count(a) ? a->cast->devices[i].name : "";
}
const char *cast_address(const struct app *a, int i) {
    return i >= 0 && i < cast_count(a) ? a->cast->devices[i].address : "";
}
static bool status(struct app *a, const char *message) {
    COPY(a->status, message);
    if (a->cast) COPY(a->cast->message, message);
    a->dirty = true;
    return false;
}
static void finish(struct app *a, const char *message) {
    struct cast *c = a->cast;
    if (!c || c->pid <= 0) return;
    ring_unwatch(a->ring, CAST_START);
    ring_unwatch(a->ring, CAST_TIMEOUT);
    ring_unwatch(a->ring, CAST_ROUTE);
    close(c->fd);
    // The unreaped worker is the only possible owner of this process group.
    if (kill(-c->pid, SIGKILL) < 0) kill(c->pid, SIGKILL);
    if (!ring_reap(a->ring, c->pid))
        while (waitpid(c->pid, NULL, 0) < 0 && errno == EINTR) {
        }
    c->pid = 0;
    if (c->routed) output_override(a, NULL, a->ff ? firefox_pid(a->ff) : 0);
    c->live = c->scanning = c->routed = false;
    status(a, message);
}
void cast_update_metadata(struct app *a) {
    struct cast *c = a->cast;
    if (!c || c->pid <= 0 || !c->live || !a->have_song || !a->current.name[0]) return;
    if (!strcmp(c->last_meta_id, a->current.id) && !strcmp(c->last_meta_name, a->current.name)) return;
    COPY(c->last_meta_id, a->current.id);
    COPY(c->last_meta_name, a->current.name);
    struct cast_notice msg = {.code = CAST_META};
    COPY(msg.meta.title, a->current.name);
    COPY(msg.meta.artist, a->current.artist);
    COPY(msg.meta.album, a->current.album);
    if (!strncmp(a->current.art, "https://", 8)) COPY(msg.meta.artwork, a->current.art);
    (void)send(c->fd, &msg, sizeof msg, MSG_NOSIGNAL | MSG_DONTWAIT);
}
void cast_stop(struct app *a) {
    finish(a, "Google Cast stopped.");
}
void cast_close(struct app *a) {
    cast_stop(a);
    a->cast = NULL;
}

static bool launch(struct app *a, const char *target) {
    if (a->guest || a->offline || !a->ring) return status(a, "Google Cast requires an online session.");
    if (cast_busy(a)) return false;
    if (!a->cast) a->cast = take(&a->storage, sizeof *a->cast);
    struct cast *c = a->cast;
    if (!c) return status(a, "Not enough room for Google Cast.");
    struct sockaddr_in receiver;
    if (target) {
        if (!cast_endpoint(target, &receiver))
            return status(a, "Enter a private IPv4 address, optionally followed by :8009.");
        if (output_overridden(a)) return status(a, "Stop Audio Studio before casting.");
        unsigned char nonce[16];
        if (getrandom(nonce, sizeof nonce, 0) != sizeof nonce)
            return status(a, "Could not create a private Cast output.");
        strcpy(c->sink, "pearcast-");
        for (size_t i = 0; i < sizeof nonce; ++i)
            snprintf(c->sink + 9 + 2 * i, 3, "%02x", nonce[i]);
        COPY(c->address, target);
    } else
        c->count = 0;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair))
        return status(a, "Could not create Cast session.");
    pid_t owner = getpid();
    pid_t pid = fork();
    if (!pid) {
        sigset_t mask;
        sigemptyset(&mask);
        signal(SIGPIPE, SIG_IGN);
        if (setpgid(0, 0) || prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != owner ||
            prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
            sigprocmask(SIG_SETMASK, &mask, NULL) || dup2(pair[1], 3) < 0 ||
            pear_syscall6(SYS_close_range, 4, UINT_MAX, 0, 0, 0, 0) < 0)
            _exit(125);
        ring_pin_worker(a->ring);
        cast_worker(3, target ? &receiver : NULL, c->sink);
        _exit(0);
    }
    close(pair[1]);
    if (pid < 0) {
        close(pair[0]);
        return status(a, "Could not start Cast worker.");
    }
    c->pid = pid;
    c->fd = pair[0];
    c->scanning = !target;
    if (!ring_recv(a->ring, c->fd, CAST_START) ||
        !ring_timeout(a->ring, target ? 28000 : 10000, CAST_TIMEOUT, false)) {
        finish(a, "Could not monitor Google Cast.");
        return false;
    }
    status(a, target ? "Connecting to Google Cast…" : "Looking for Cast devices on your network…");
    return true;
}
bool cast_scan(struct app *a) {
    return launch(a, NULL);
}
bool cast_start(struct app *a, const char *address) {
    return address && launch(a, address);
}
static bool route(struct app *a) {
    struct cast *c = a->cast;
    int state = output_override_state(a);
    if (state > 0) {
        char text[128];
        snprintf(text, sizeof text, "Casting to %s", c->address);
        ring_unwatch(a->ring, CAST_TIMEOUT);
        c->live = true;
        status(a, text);
    } else if (state < 0 || !ring_timeout(a->ring, 80, CAST_ROUTE, false))
        finish(a, "Could not move Pear playback to the Cast output.");
    else
        return false;
    return true;
}
bool cast_event(struct app *a, uint64_t tag, int result, bool more) {
    if (!cast_busy(a)) return false;
    struct cast *c = a->cast;
    if (tag == CAST_TIMEOUT) {
        finish(a, "Google Cast timed out.");
        return true;
    }
    if (tag == CAST_ROUTE) return route(a);
    if (tag != CAST_START) return false;
    struct cast_notice msg;
    if (result != sizeof msg || !ring_data(a->ring)) {
        finish(a, "Google Cast disconnected.");
        return true;
    }
    memcpy(&msg, ring_data(a->ring), sizeof msg);
    if (msg.code == SCAN_DONE && c->scanning) {
        finish(a, c->count ? "Select a receiver. Casting replaces its current playback."
                           : "No Cast devices found.");
        return true;
    }
    if (msg.code == CAST_ERROR) {
        finish(a, msg.device.name);
        return true;
    }
    if (!more && !ring_recv(a->ring, c->fd, CAST_START)) {
        finish(a, "Lost the Cast worker.");
        return true;
    }
    if (msg.code == FOUND_DEVICE && c->scanning && c->count < RECEIVERS) {
        for (int i = 0; i < c->count; ++i)
            if (!strcmp(msg.device.address, c->devices[i].address)) return false;
        c->devices[c->count++] = msg.device;
        return true;
    }
    if (msg.code == CAST_READY && !c->scanning && !c->routed) {
        if (!output_override(a, c->sink, a->ff ? firefox_pid(a->ff) : 0)) {
            finish(a, "Could not route Pear playback. Check your audio output.");
            return true;
        }
        c->routed = true;
        return route(a);
    }
    return false;
}
