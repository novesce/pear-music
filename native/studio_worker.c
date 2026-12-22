// SPDX-License-Identifier: GPL-3.0-only
// Optional host process. Only the selected Pear monitor can ever be recorded.
// The sink lives for the lifetime of pw-cli. No system default is changed.
#include "studio_dsp.h"
#include <pulse/pulseaudio.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/eventfd.h>

enum { CONTROL = 3 };
struct worker {
    pa_mainloop *loop;
    pa_context *context;
    pa_stream *in, *out;
    struct processor *dsp, *prepared;
    struct studio_command pending;
    struct studio_report latency;
    pthread_t designer;
    int designed;
    bool preparing;
    struct mix_frame block[STUDIO_BLOCK];
    size_t used;
    char source[96], target[512];
    bool failed, seen, ready, active;
};
static void report(int kind) {
    struct studio_report r = {.kind = kind};
    if (send(CONTROL, &r, sizeof r, MSG_NOSIGNAL | MSG_DONTWAIT) != sizeof r) _exit(2);
}
static void quit(struct worker *w) {
    w->failed = true;
    pa_mainloop_quit(w->loop, 1);
}
static void stream_state(pa_stream *s, void *data) {
    struct worker *w = data;
    pa_stream_state_t state = pa_stream_get_state(s);
    if (!PA_STREAM_IS_GOOD(state)) {
        quit(w);
        return;
    }
    if (state != PA_STREAM_READY) return;
    const char *name = pa_stream_get_device_name(s);
    if (!name || strcmp(name, s == w->in ? w->source : w->target)) {
        quit(w);
        return;
    }
    if (!w->ready && pa_stream_get_state(w->in) == PA_STREAM_READY &&
        pa_stream_get_state(w->out) == PA_STREAM_READY) {
        w->ready = true;
        report(READY);
    }
}
static void on_audio(pa_stream *s, size_t bytes, void *data) {
    struct worker *w = data;
    while (bytes > 0) {
        const void *ptr = NULL;
        size_t size = 0;
        if (pa_stream_peek(s, &ptr, &size) < 0) {
            quit(w);
            return;
        }
        if (!size) return;
        if (size % sizeof(struct mix_frame)) {
            quit(w);
            return;
        }
        size_t left = w->ready && w->active ? size : 0;
        while (left) {
            size_t n = sizeof w->block - w->used;
            if (n > left) n = left;
            if (ptr)
                memcpy((char *)w->block + w->used, (const char *)ptr + size - left, n);
            else
                memset((char *)w->block + w->used, 0, n);
            w->used += n;
            left -= n;
            if (w->used < sizeof w->block) continue;
            w->used = 0;
            struct studio_report msg = {0};
            // Meter frames are expendable. Keep the latest latency until
            // accepted: a missed final hold can otherwise offset every lyric.
            bool update = processor_run(w->dsp, w->block, &msg);
            if (update && msg.kind == LATENCY) w->latency = msg;
            if (w->latency.kind == LATENCY) {
                if (send(CONTROL, &w->latency, sizeof msg, MSG_DONTWAIT | MSG_NOSIGNAL) == sizeof msg)
                    w->latency = (struct studio_report){0};
            } else if (update)
                send(CONTROL, &msg, sizeof msg, MSG_DONTWAIT | MSG_NOSIGNAL);
            if (pa_stream_write(w->out, w->block, sizeof w->block, NULL, 0, PA_SEEK_RELATIVE) < 0) {
                quit(w);
                return;
            }
        }
        if (pa_stream_drop(s) < 0) {
            quit(w);
            return;
        }
        bytes = bytes >= size ? bytes - size : 0;
    }
}
static void monitor_info(pa_context *ctx, const pa_source_info *info, int end, void *data) {
    (void)ctx;
    (void)end;
    struct worker *w = data;
    if (info && info->monitor_of_sink != PA_INVALID_INDEX && !strcmp(info->name, w->source))
        w->seen = true;
}
static void server_info(pa_context *ctx, const pa_server_info *info, void *data) {
    (void)ctx;
    struct worker *w = data;
    // A pinned stream cannot move. Let the parent rebuild the private
    // route with the new system default and clear queued, stale audio.
    if (!info || !info->default_sink_name || strlen(info->default_sink_name) >= sizeof w->target ||
        (*w->target && strcmp(w->target, info->default_sink_name)))
        quit(w);
    else
        strcpy(w->target, info->default_sink_name);
}
static void server_changed(pa_context *ctx, pa_subscription_event_type_t event, uint32_t index,
                           void *data) {
    (void)index;
    if ((event & PA_SUBSCRIPTION_EVENT_FACILITY_MASK) != PA_SUBSCRIPTION_EVENT_SERVER) return;
    pa_operation *op = pa_context_get_server_info(ctx, server_info, data);
    if (op) pa_operation_unref(op);
    else quit(data);
}
static void subscription_ready(pa_context *ctx, int success, void *data) {
    (void)ctx;
    if (!success) quit(data);
}
static void context_changed(pa_context *ctx, void *data) {
    if (!PA_CONTEXT_IS_GOOD(pa_context_get_state(ctx))) quit(data);
}
static bool wait_operation(struct worker *w, pa_operation *op) {
    if (!op) return false;
    while (!w->failed && pa_operation_get_state(op) == PA_OPERATION_RUNNING)
        if (pa_mainloop_iterate(w->loop, 1, NULL) < 0) w->failed = true;
    pa_operation_unref(op);
    return !w->failed;
}
// Designing a long filter must never block the PulseAudio dispatch loop.
static void *prepare_effect(void *data) {
    struct worker *w = data;
    struct processor *next = processor_new();
    if (next && !processor_command(next, &w->pending)) {
        processor_free(next);
        next = NULL;
    }
    w->prepared = next;
    if (eventfd_write(w->designed, 1) < 0) _exit(1);
    return NULL;
}
static void apply_effect(pa_mainloop_api *api, pa_io_event *e, int fd, pa_io_event_flags_t flags,
                         void *data) {
    (void)api;
    (void)e;
    (void)flags;
    struct worker *w = data;
    eventfd_t n;
    if (eventfd_read(fd, &n) < 0 || pthread_join(w->designer, NULL)) {
        quit(w);
        return;
    }
    w->preparing = false;
    if (!w->prepared) {
        report(FAILED);
        return;
    }
    processor_adopt(w->dsp, w->prepared);
    processor_free(w->prepared);
    w->prepared = NULL;
    report(READY);
}
static void handle(pa_mainloop_api *api, pa_io_event *e, int fd, pa_io_event_flags_t flags, void *data) {
    (void)api;
    (void)e;
    (void)flags;
    struct worker *w = data;
    struct studio_command c;
    if (recv(fd, &c, sizeof c, MSG_TRUNC) != sizeof c) {
        quit(w);
        return;
    }
    if (c.op == CONFIGURE) {
        if (w->preparing) {
            report(FAILED);
            return;
        }
        w->pending = c;
        w->preparing = !pthread_create(&w->designer, NULL, prepare_effect, w);
        if (!w->preparing) report(FAILED);
        return;
    }
    if (c.op == RESET_TRACK || c.op == TRANSITION || c.op == APPLE_TRACK)
        w->latency = (struct studio_report){0};
    if (c.op == RESET_TRACK) {
        w->used = 0;
        pa_operation *op = pa_stream_flush(w->in, NULL, NULL);
        if (op) pa_operation_unref(op);
        op = pa_stream_flush(w->out, NULL, NULL);
        if (op) pa_operation_unref(op);
    }
    if (c.op == ACTIVE) {
        w->active = c.apple;
        if (!w->active) w->used = 0;
        if (w->ready) {
            pa_operation *op = pa_stream_cork(w->in, !w->active, NULL, NULL);
            if (op)
                pa_operation_unref(op);
            else
                quit(w);
            if (!w->active) {
                op = pa_stream_flush(w->out, NULL, NULL);
                if (op) pa_operation_unref(op);
            }
        }
        return;
    }
    if (!processor_command(w->dsp, &c)) quit(w);
}
static bool streams(struct worker *w) {
    pa_sample_spec spec = {PA_SAMPLE_FLOAT32LE, STUDIO_RATE, 2};
    w->in = pa_stream_new(w->context, "Pear Audio Studio input", &spec, NULL);
    w->out = pa_stream_new(w->context, "Pear Music", &spec, NULL);
    if (!w->in || !w->out) return false;
    pa_stream_set_state_callback(w->in, stream_state, w);
    pa_stream_set_state_callback(w->out, stream_state, w);
    pa_stream_set_read_callback(w->in, on_audio, w);
    pa_buffer_attr b = {
        .maxlength = 96000, .tlength = 16384, .prebuf = 8192, .minreq = 4096, .fragsize = 4096};
    pa_stream_flags_t flags = PA_STREAM_ADJUST_LATENCY | PA_STREAM_DONT_MOVE;
    return pa_stream_connect_playback(w->out, w->target, &b, flags, NULL, NULL) == 0 &&
           pa_stream_connect_record(w->in, w->source, &b, flags | PA_STREAM_START_CORKED) == 0;
}
static pid_t sink(const char *name) {
    char spec[640];
    snprintf(spec, sizeof spec,
             "{ factory.name=support.null-audio-sink node.name=%s "
             "node.description=\"Pear Audio Studio\" media.class=Audio/Sink audio.channels=2 "
             "audio.position=[ FL FR ] node.virtual=true node.driver=false monitor.channel-volumes=true "
             "object.linger=false priority.session=-100 }",
             name);
    pid_t owner = getpid(), child = fork();
    if (child != 0) return child;
    if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || getppid() != owner) _exit(1);
    close(CONTROL);
    int fd = open("/dev/null", O_RDWR);
    if (fd < 0 || dup2(fd, 0) < 0 || dup2(fd, 1) < 0) _exit(1);
    if (fd > 2) close(fd);
    execl("/usr/bin/pw-cli", "pw-cli", "-m", "create-node", "adapter", spec, (char *)NULL);
    _exit(1);
}
int main(int argc, char **argv) {
    struct worker w = {0};
    struct studio_command config;
    if (argc != 3 || strncmp(argv[1], "pear-studio-", 12) || strlen(argv[1]) != 28 ||
        strspn(argv[1] + 12, "0123456789abcdef") != 16 || strlen(argv[2]) >= sizeof w.target ||
        recv(CONTROL, &config, sizeof config, MSG_TRUNC) != sizeof config || config.op != CONFIGURE)
        return 1;
    snprintf(w.source, sizeof w.source, "%s.monitor", argv[1]);
    strcpy(w.target, argv[2]);
    w.dsp = processor_new();
    if (!w.dsp || !processor_command(w.dsp, &config)) {
        report(FAILED);
        return 1;
    }
    w.loop = pa_mainloop_new();
    if (!w.loop) return 1;
    pa_mainloop_api *api = pa_mainloop_get_api(w.loop);
    w.context = pa_context_new(api, "Pear Audio Studio");
    if (!w.context || pa_context_connect(w.context, NULL, PA_CONTEXT_NOAUTOSPAWN, NULL) < 0) return 1;
    while (pa_context_get_state(w.context) != PA_CONTEXT_READY)
        if (!PA_CONTEXT_IS_GOOD(pa_context_get_state(w.context)) ||
            pa_mainloop_iterate(w.loop, 1, NULL) < 0)
            return 1;
    pa_context_set_state_callback(w.context, context_changed, &w);
    if (!*w.target) {
        // Subscribe before resolving the name. A manual selection stays
        // pinned even when another device becomes the desktop default.
        pa_context_set_subscribe_callback(w.context, server_changed, &w);
        if (!wait_operation(&w, pa_context_subscribe(w.context, PA_SUBSCRIPTION_MASK_SERVER,
                                                     subscription_ready, &w)) ||
            !wait_operation(&w, pa_context_get_server_info(w.context, server_info, &w)))
            return 1;
    }
    if (!*w.target || !strncmp(w.target, "pear-studio-", 12) || !strncmp(w.target, "pearcast-", 9))
        return 1;
    pid_t node = sink(argv[1]);
    if (node <= 0) return 1;
    for (int i = 0; i < 100 && !w.seen; i++) {
        usleep(30000);
        if (!wait_operation(&w,
                            pa_context_get_source_info_by_name(w.context, w.source, monitor_info, &w)))
            return 1;
    }
    if (!w.seen || !streams(&w)) return 1;
    while (!w.ready)
        if (w.failed || pa_mainloop_iterate(w.loop, 1, NULL) < 0) return 1;
    w.designed = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (w.designed < 0 || !api->io_new(api, w.designed, PA_IO_EVENT_INPUT, apply_effect, &w)) return 1;
    if (!api->io_new(api, CONTROL, PA_IO_EVENT_INPUT, handle, &w)) return 1;
    pa_mainloop_run(w.loop, NULL);
    kill(node, SIGTERM);
    waitpid(node, NULL, 0);
    if (w.preparing) pthread_join(w.designer, NULL);
    processor_free(w.prepared);
    processor_free(w.dsp);
    return 0;
}
