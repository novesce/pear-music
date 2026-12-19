// SPDX-License-Identifier: GPL-3.0-only
// Bounded-memory animated album artwork decoder & ambient Ken Burns controller.
// Decodes up to MOTION_COVER_MAX_FRAMES (256x256 RGBA, <= 6 MiB total) from a
// validated Apple editorial motion video URL via non-blocking ffmpeg pipe on io_uring,
// then loops smoothly in memory with zero ongoing network/decoder cost.
// Automatically pauses when window is unfocused, paused, or reduceMotion is enabled.
#include "motion_cover.h"
#include "app.h"
#include "controls.h"
#include "firefox.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum {
    MC_TAG_READ = MOTION_COVER_START,
    MC_TAG_TICK = MOTION_COVER_START + 1,
    MC_FRAME_BYTES = MOTION_COVER_DIM * MOTION_COVER_DIM * 4
};

struct motion_cover {
    struct app *a;
    char url[768];
    uint32_t *frames; // contiguous MOTION_COVER_MAX_FRAMES * MOTION_COVER_DIM * MOTION_COVER_DIM
    unsigned frame_count, cur_frame;
    size_t partial_bytes;
    int pipe_fd;
    pid_t pid;
    bool reading, timer_armed;
    double phase_sec;
    uint64_t last_ns;
};

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

bool motion_cover_url_valid(const char *url) {
    if (!url || strncmp(url, "https://", 8)) return false;
    size_t len = strlen(url);
    if (len < 16 || len >= 768) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)url[i];
        if (c <= 32 || c == 127 || c == '"' || c == '\'' || c == '\\') return false;
    }
    const char *host = url + 8;
    const char *slash = strchr(host, '/');
    if (!slash || slash == host) return false;
    size_t hlen = (size_t)(slash - host);
    if (memchr(host, '@', hlen) || memchr(host, ':', hlen)) return false;
    // Allow only Apple CDN hosts for motion covers.
    const char *suf1 = ".mzstatic.com";
    const char *suf2 = ".apple.com";
    size_t l1 = strlen(suf1), l2 = strlen(suf2);
    bool ok_host = (hlen > l1 && !memcmp(host + hlen - l1, suf1, l1)) ||
                   (hlen > l2 && !memcmp(host + hlen - l2, suf2, l2));
    if (!ok_host) return false;
    for (size_t i = 0; i < hlen; i++) {
        char ch = host[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
              ch == '-' || ch == '.'))
            return false;
    }
    return true;
}

bool motion_cover_active_allowed(bool setting_on, bool reduce_motion, bool focused, bool playing) {
    return setting_on && !reduce_motion && focused && playing;
}

void motion_cover_ken_burns(double t_sec, float *out_scale, float *out_ox, float *out_oy) {
    // Gentle Takram-disciplined ambient drift: 1.00..1.055 zoom, subtle Lissajous pan.
    double s = 1.0275 + 0.0275 * sin(t_sec * 0.35);
    double ox = 0.018 * sin(t_sec * 0.23);
    double oy = 0.014 * cos(t_sec * 0.19);
    if (out_scale) *out_scale = (float)s;
    if (out_ox) *out_ox = (float)ox;
    if (out_oy) *out_oy = (float)oy;
}

static void stop_decoder(struct motion_cover *mc) {
    if (!mc) return;
    if (mc->reading && mc->a && mc->a->ring) {
        ring_unwatch(mc->a->ring, MC_TAG_READ);
        mc->reading = false;
    }
    if (mc->pipe_fd >= 0) {
        close(mc->pipe_fd);
        mc->pipe_fd = -1;
    }
    if (mc->pid > 0) {
        kill(mc->pid, SIGTERM);
        int status = 0;
        if (waitpid(mc->pid, &status, WNOHANG) == 0) {
            kill(mc->pid, SIGKILL);
            waitpid(mc->pid, &status, 0);
        }
        mc->pid = 0;
    }
}

static void stop_timer(struct motion_cover *mc) {
    if (mc && mc->timer_armed && mc->a && mc->a->ring) {
        ring_unwatch(mc->a->ring, MC_TAG_TICK);
        mc->timer_armed = false;
    }
}

static void reset_frames(struct motion_cover *mc) {
    mc->frame_count = 0;
    mc->cur_frame = 0;
    mc->partial_bytes = 0;
}

static void start_decoder(struct motion_cover *mc) {
    if (!mc || !mc->a || !mc->a->ring || !motion_cover_url_valid(mc->url)) return;
    stop_decoder(mc);
    reset_frames(mc);
    if (!mc->frames) {
        mc->frames = calloc((size_t)MOTION_COVER_MAX_FRAMES * MOTION_COVER_DIM * MOTION_COVER_DIM,
                            sizeof(uint32_t));
        if (!mc->frames) return;
    }
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC | O_NONBLOCK) < 0) return;
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return;
    }
    if (pid == 0) {
        dup2(pfd[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        close(pfd[0]);
        close(pfd[1]);
        char vf[128];
        snprintf(vf, sizeof vf,
                 "scale=%d:%d:force_original_aspect_ratio=increase,crop=%d:%d,fps=10",
                 MOTION_COVER_DIM, MOTION_COVER_DIM, MOTION_COVER_DIM, MOTION_COVER_DIM);
        char *const argv[] = {"ffmpeg",   "-nostdin", "-loglevel", "quiet",
                              "-i",       mc->url,    "-t",        "3",
                              "-vf",      vf,         "-f",        "rawvideo",
                              "-pix_fmt", "rgba",     "pipe:1",    NULL};
        execvp("ffmpeg", argv);
        _exit(127);
    }
    close(pfd[1]);
    mc->pipe_fd = pfd[0];
    mc->pid = pid;
    mc->reading = ring_watch(mc->a->ring, mc->pipe_fd, POLLIN, MC_TAG_READ, true);
    if (!mc->reading) stop_decoder(mc);
}

struct motion_cover *motion_cover_open(struct app *a) {
    struct motion_cover *mc = calloc(1, sizeof *mc);
    if (!mc) return NULL;
    mc->a = a;
    mc->pipe_fd = -1;
    mc->last_ns = now_ns();
    return mc;
}

void motion_cover_set_url(struct motion_cover *mc, const char *url) {
    if (!mc) return;
    const char *next = (url && motion_cover_url_valid(url)) ? url : "";
    if (!strcmp(mc->url, next)) return;
    stop_decoder(mc);
    reset_frames(mc);
    COPY(mc->url, next);
    if (mc->url[0] && mc->a && mc->a->controls && mc->a->controls->view.motion_covers &&
        !mc->a->controls->view.reduce_motion && !mc->a->offline && !mc->a->native_test) {
        start_decoder(mc);
    }
}

void motion_cover_update(struct motion_cover *mc) {
    if (!mc || !mc->a || !mc->a->controls) return;
    struct app *a = mc->a;
    const struct preferences *p = &a->controls->view;
    bool setting = p->motion_covers && !p->reduce_motion;
    if (a->ff) {
        firefox_motion_covers(a->ff, setting);
        const struct ff_state *fs = firefox_state(a->ff);
        if (fs && setting && fs->motion_url[0]) motion_cover_set_url(mc, fs->motion_url);
        else if (!setting && mc->url[0]) motion_cover_set_url(mc, "");
    } else if (!setting && mc->url[0]) {
        motion_cover_set_url(mc, "");
    }
    bool allow = motion_cover_active_allowed(p->motion_covers, p->reduce_motion, a->focused, a->playing) &&
                 a->have_song && !a->native_test;
    if (allow && !mc->timer_armed && a->ring) {
        mc->last_ns = now_ns();
        mc->timer_armed = ring_timeout(a->ring, 100, MC_TAG_TICK, false);
    } else if (!allow && mc->timer_armed) {
        stop_timer(mc);
    }
}

void motion_cover_event(struct motion_cover *mc, uint64_t tag, int res, bool more) {
    if (!mc) return;
    if (tag == MC_TAG_TICK) {
        mc->timer_armed = false;
        if (!mc->a || !mc->a->controls) return;
        const struct preferences *p = &mc->a->controls->view;
        bool allow = motion_cover_active_allowed(p->motion_covers, p->reduce_motion, mc->a->focused,
                                                 mc->a->playing) &&
                     mc->a->have_song;
        if (!allow) return;
        uint64_t t = now_ns();
        double dt = (double)(t - mc->last_ns) / 1e9;
        if (dt < 0.0 || dt > 1.0) dt = 0.1;
        mc->last_ns = t;
        mc->phase_sec += dt;
        if (mc->frame_count > 1) mc->cur_frame = (mc->cur_frame + 1) % mc->frame_count;
        mc->a->dirty = true;
        mc->timer_armed = ring_timeout(mc->a->ring, 100, MC_TAG_TICK, false);
        return;
    }
    if (tag == MC_TAG_READ) {
        if (!more) mc->reading = false;
        if (res < 0 || mc->pipe_fd < 0 || !mc->frames) {
            stop_decoder(mc);
            return;
        }
        unsigned char *base = (unsigned char *)mc->frames;
        for (;;) {
            if (mc->frame_count >= MOTION_COVER_MAX_FRAMES) {
                stop_decoder(mc);
                return;
            }
            size_t off = (size_t)mc->frame_count * MC_FRAME_BYTES + mc->partial_bytes;
            size_t want = MC_FRAME_BYTES - mc->partial_bytes;
            ssize_t got = read(mc->pipe_fd, base + off, want);
            if (got > 0) {
                mc->partial_bytes += (size_t)got;
                if (mc->partial_bytes == MC_FRAME_BYTES) {
                    mc->frame_count++;
                    mc->partial_bytes = 0;
                    if (mc->a) mc->a->dirty = true;
                }
            } else if (got == 0) {
                stop_decoder(mc);
                return;
            } else {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                stop_decoder(mc);
                return;
            }
        }
        if (!mc->reading && mc->pipe_fd >= 0 && mc->a && mc->a->ring) {
            mc->reading = ring_watch(mc->a->ring, mc->pipe_fd, POLLIN, MC_TAG_READ, true);
        }
    }
}

const uint32_t *motion_cover_frame(const struct motion_cover *mc, int *out_dim) {
    if (!mc || !mc->frames || !mc->frame_count) return NULL;
    if (mc->a && mc->a->controls &&
        (!mc->a->controls->view.motion_covers || mc->a->controls->view.reduce_motion))
        return NULL;
    unsigned idx = mc->cur_frame % mc->frame_count;
    if (out_dim) *out_dim = MOTION_COVER_DIM;
    return mc->frames + (size_t)idx * MOTION_COVER_DIM * MOTION_COVER_DIM;
}

double motion_cover_phase(const struct motion_cover *mc) { return mc ? mc->phase_sec : 0.0; }

void motion_cover_close(struct motion_cover *mc) {
    if (!mc) return;
    stop_timer(mc);
    stop_decoder(mc);
    free(mc->frames);
    free(mc);
}
