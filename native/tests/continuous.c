// SPDX-License-Identifier: GPL-3.0-only
// Three private synthetic tones. Output is captured in memory or sent to
// mpv's null device. The browser and studio are never constructed.
#include "app.h"
#include "controls.h"
#include "firefox.h"
#include "queue.h"
#include "studio.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static struct app a;
static char paths[3][64];
static struct ff_state browser;
static char selected[96], command_sent[24];
static int transition = -1;
static double command_value;
void download_cancel_pending_play(struct app *app) { (void)app; }
bool song_id(const char *s) { return s && *s && strspn(s, "0123456789") == strlen(s); }
void catalog_prepare_autoplay(struct app *app) { (void)app; }
void catalog_autoplay(struct app *app) { (void)app; }
void pear_transition(struct app *app, int ms) {
    assert(app == &a);
    transition = ms;
}
bool firefox_video(struct firefox *f, const char *id, double volume) {
    (void)f;
    (void)id;
    (void)volume;
    abort();
}
bool firefox_play(struct firefox *f, const char *id, double volume) {
    (void)f;
    (void)volume;
    COPY(selected, id);
    return id && *id;
}
bool firefox_login(struct firefox *f) {
    (void)f;
    abort();
}
void firefox_control(struct firefox *f, const char *cmd, double v) {
    (void)f;
    COPY(command_sent, cmd);
    command_value = v;
}
void firefox_free(struct firefox *f) { (void)f; }
void firefox_event(struct firefox *f, uint64_t tag, int r, bool more) {
    assert(f == (struct firefox *)&browser && tag == FF_START && !more);
    if (r) browser.favorite_result++;
    if (r > 0) browser.favorite_seq++;
}
const struct ff_state *firefox_state(struct firefox *f) {
    (void)f;
    return &browser;
}

static void sample(int index, int frequency, int seconds) {
    strcpy(paths[index], "/tmp/pear-queue-XXXXXX.wav");
    int fd = mkstemps(paths[index], 4);
    assert(fd >= 0);
    unsigned char wave[44 + 12 * 8000] = {'R', 'I', 'F',  'F',  0xe4, 0x5d, 0,    0,    'W',  'A', 'V',
                                          'E', 'f', 'm',  't',  ' ',  16,   0,    0,    0,    1,   0,
                                          1,   0,   0x40, 0x1f, 0,    0,    0x40, 0x1f, 0,    0,   1,
                                          0,   8,   0,    'd',  'a',  't',  'a',  0xc0, 0x5d, 0,   0};
    unsigned bytes = 8000u * seconds, riff = 36 + bytes;
    memcpy(wave + 4, &riff, 4);
    memcpy(wave + 40, &bytes, 4);
    for (unsigned i = 0; i < bytes; i++)
        wave[i + 44] = (unsigned char)(128 + 64 * sin(6.283185307179586 * frequency * i / 8000));
    assert(write(fd, wave, bytes + 44) == bytes + 44);
    close(fd);
}
static void settings(void) {
    struct mix_options o = MIX_DEFAULTS, loaded = {0};
    assert(!mix_allows(o, true, false, "", ""));
    assert(mix_import(&o,
                      "{\"data\":{\"enabled\":true,\"durationSec\":2.5,\"tempoSensitivity\":0.75,"
                      "\"skipEnabled\":false,\"exclusions\":{\"albums\":false,\"playlists\":true}}}"));
    assert(o.enabled && !o.adaptive && o.tempo == 75 && o.seconds == 2 && o.albums && !o.playlists);
    assert(!mix_allows(o, false, false, "One", "Two") && !mix_allows(o, true, true, "", ""));
    assert(mix_allows(o, true, false, "Album", "Album"));
    assert(!mix_allows(o, true, false, "Album (Live)", "") &&
           !mix_allows(o, true, false, "", "A DJ MIX"));
    assert(mix_import(&o, "{\"normalizeDurationMs\":4250,\"energyBoost\":true}"));
    assert(o.adaptive && o.seconds == 4 && o.energy);
    assert(!mix_import(&o, "{\"durationSec\":1,\"tempoSensitivity\":1.2}") && o.seconds == 4);
    assert(!mix_import(&o, "{\"durationSec\":1,\"durationSec\":2}"));
    assert(!mix_import(&o, "{\"arbitrary\":\"object\"}"));
    assert(o.autoplay && mix_import(&o, "{\"exclusions\":{\"autoplay\":true}}") && !o.autoplay);
    json_t *obj = mix_save(o);
    assert(mix_load(&loaded, obj));
    json_t *roundtrip = mix_save(loaded);
    assert(json_equal(obj, roundtrip) && !loaded.autoplay);
    json_object_del(obj, "Autoplay"); // old settings
    assert(mix_load(&loaded, obj) && loaded.autoplay);
    json_decref(obj);
    json_decref(roundtrip);
    assert(mix_stream_ms(o, true, "123", "456") == 4000);
    assert(!mix_stream_ms(o, true, "ra.22", "456") && !mix_stream_ms(o, true, "123", "123"));
}

// Measure exact overlap and frequency changes through two consecutive fades
// in one stream. Four seconds of retained tail must not truncate short songs.
static void waveform(void) {
    int first = open(paths[0], O_RDONLY | O_CLOEXEC), control = -1;
    pid_t child = 0;
    struct mix_options o = MIX_DEFAULTS;
    o.enabled = true;
    o.adaptive = false;
    int output = mix_continuous(a.ring, first, "wav", o, 1, 0, &child, &control);
    close(first);
    assert(output >= 0 && control >= 0 && child > 0);
    size_t total = 0;
    static unsigned char raw[44 + 7 * 48000 * 8 + 8];
    int handoffs = 0, requested = 0;
    for (;;) {
        struct pollfd fds[] = {{output, POLLIN, 0}, {control, POLLIN, 0}};
        assert(poll(fds, 2, 3000) > 0);
        if (fds[1].revents & POLLIN) {
            struct mix_signal msg;
            ssize_t n = recv(control, &msg, sizeof msg, 0);
            if (!n) {
                close(control);
                control = -1;
            } else {
                assert(n == sizeof msg);
                if (msg.kind == MIX_WANT) {
                    assert(msg.serial == (unsigned)requested && requested < 3);
                    struct mix_target target = {.options = o, .serial = msg.serial, .speed = 1};
                    if (++requested < 3) COPY(target.path, paths[requested]);
                    assert(send(control, &target, sizeof target, MSG_NOSIGNAL) == sizeof target);
                } else if (msg.kind == MIX_CUE) {
                    ++handoffs;
                    assert(fabs(msg.start - 2 * handoffs) < .001);
                } else
                    assert(msg.kind == MIX_LENGTH);
            }
        }
        if (fds[0].revents & (POLLIN | POLLHUP)) {
            ssize_t n = read(output, raw + total, sizeof raw - total);
            assert(n >= 0 && total < sizeof raw);
            if (!n) break;
            total += (size_t)n;
        }
    }
    close(output);
    if (control >= 0) close(control);
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
    assert(requested == 3 && handoffs == 2 && total == 44 + 7 * 48000 * 8);
    int positive[7] = {0};
    float prev = 0;
    for (unsigned i = 0; i < 7 * 48000; i++) {
        struct mix_frame f;
        memcpy(&f, raw + 44 + 8 * i, sizeof f);
        assert(isfinite(f.l) && fabsf(f.l) < .961f && f.l == f.r);
        if (f.l > 0 && prev <= 0) positive[i / 48000]++;
        prev = f.l;
    }
    assert(abs(positive[0] - 220) <= 1 && abs(positive[3] - 440) <= 1 && abs(positive[6] - 880) <= 1);
}
static void step(void) {
    uint64_t tag;
    int result;
    bool more;
    assert(ring_next(a.ring, &tag, &result, &more, true) == 1);
    if (tag == TEST_END) {
        fprintf(stderr, "Timed out at track %d, position %.3f, pending %d, cue %d, want %d: %s\n",
                a.queue_index, a.position, a.pending, a.local.cue, a.local.want, a.status);
        abort();
    }
    player_event(&a, tag, result, more);
    if (!a.local.pid && !a.local.opening && *a.status) {
        fprintf(stderr, "Unexpected playback failure at event %llu: %s\n", (unsigned long long)tag,
                a.status);
        abort();
    }
}
static void queue_playback(void) {
    local_init(&a);
    a.offline = true;
    a.local.muted_test = true;
    a.local.automix.enabled = true;
    a.speed = 1.5;
    a.volume = .1;
    a.page = FILES;
    a.tabs[FILES].n = 3;
    for (int i = 0; i < 3; i++) {
        a.tabs[FILES].songs[i].path = paths[i];
        COPY(a.tabs[FILES].songs[i].name, paths[i]);
    }
    player_select(&a, 0);
    while (!a.playing || !a.duration) step();
    assert(a.local.continuous && a.local.mix_worker > 0);
    pid_t pid = a.local.pid, worker = a.local.mix_worker;
    int previous = 0;
    while (a.local.pid) {
        step();
        if (a.local.pid) assert(a.local.pid == pid && a.local.mix_worker == worker);
        if (a.queue_index != previous) {
            assert(a.queue_index == previous + 1 && queue_active(&a));
            previous = a.queue_index;
            assert(a.current.path == paths[previous] && a.position < .5);
        }
    }
    assert(previous == 2 && a.play_count == 3 && !a.playing);
    assert(a.local.automix.enabled);
    player_stop(&a);
}

static void transport(void) {
    assert(!unlink(paths[0]));
    sample(0, 220, 12);
    a.local.automix.seconds = 1;
    a.local.automix.enabled = false;
    a.speed = 1;
    player_select(&a, 0);
    while (!a.playing || !a.duration) step();
    assert(a.duration == 12);
    player_action(&a, PLAY, 0);
    while (a.playing) step();
    struct mix_options enabled = a.local.automix;
    enabled.enabled = true;
    local_apply_mix(&a, enabled);
    while (a.pending || !a.local.loaded || !a.local.paused) step();
    assert(a.local.continuous && !a.playing);
    player_action(&a, SEEK, .5);
    while (a.pending || !a.local.loaded || !a.local.paused) step();
    assert(!a.playing && a.position >= 6 && a.position < 6.3);
    player_action(&a, PREV, 0);
    while (a.pending || !a.local.loaded || !a.local.paused) step();
    assert(!a.playing && a.position < .3 && a.queue_index == 0);
    player_action(&a, PLAY, 0);
    while (!a.playing) step();
    pid_t current = a.local.pid;
    player_action(&a, PLAY_NEXT, 2);
    assert(a.tabs[QUEUE].songs[1].path == paths[2]);
    player_action(&a, NEXT, 0);
    while (a.queue_index == 0) step();
    assert(a.local.pid == current && a.current.path == paths[2] && !a.queued[a.queue_index]);
    player_action(&a, CLEAR_QUEUE, 0);
    a.status[0] = 0;
    assert(a.tabs[QUEUE].n == 1 && a.queue_index == 0);
    while (a.local.pid) step();
    assert(a.queue_index == 0 && a.current.path == paths[2]);
    player_stop(&a);
}
static void streams(void) {
    a.offline = false;
    a.ff = (struct firefox *)&browser;
    a.local.automix = MIX_DEFAULTS;
    a.local.automix.enabled = true;
    a.page = SEARCH;
    a.tabs[SEARCH].n = 3;
    COPY(a.tabs[SEARCH].songs[0].id, "123");
    COPY(a.tabs[SEARCH].songs[1].id, "456");
    COPY(a.tabs[SEARCH].songs[2].id, "ra.789");
    browser.authorized = true;
    player_select(&a, 0);
    assert(transition == 0);
    a.started = a.playing = true;
    a.pending = false;
    player_action(&a, NEXT, 0);
    assert(transition == 4000);
    // Cancel B during lookup, then immediately choose A again. The mock
    // browser acknowledges cancellation synchronously.
    assert(a.pending && !a.started);
    browser.playing = browser.pending = false;
    player_action(&a, PLAY, 0);
    assert(!strcmp(command_sent, "toggle") && !a.pending && !a.playing);
    player_select(&a, 0);
    assert(!transition && !strcmp(selected, "123"));
    a.started = a.playing = true;
    a.pending = false;
    a.duration = 120;
    a.studio = (struct studio *)&transition; // only the stub sees this
    transition = -1;
    player_action(&a, SEEK, .25);
    assert(!transition && !strcmp(command_sent, "seek") && command_value == 30);
    transition = -1;
    player_action(&a, VOLUME, 0);
    assert(transition == -1 && !strcmp(command_sent, "volume") && !command_value);
    player_action(&a, VOLUME, .1);
    a.studio = NULL;
    a.local.automix.skips = false;
    player_action(&a, NEXT, 0);
    assert(!transition && !strcmp(selected, "456"));
    // The skip preference must still allow a natural end to crossfade.
    player_select(&a, 0);
    a.started = true;
    a.pending = false;
    a.auto_advance = true;
    player_event(&a, FF_START, 0, false);
    assert(transition == 4000 && !strcmp(selected, "456"));
    a.local.automix.skips = true;
    a.started = a.playing = true;
    a.pending = false;
    player_action(&a, NEXT, 0);
    assert(transition == 0);
    a.ff = NULL;
}
static void favorite_events(void) {
    static struct controls controls;
    a.controls = &controls;
    a.ff = (struct firefox *)&browser;
    struct list *combined = &a.tabs[FAVORITES], *cloud = &a.tabs[LIBRARY];
    a.library_kind = FAVORITE_TRACKS;
    assert(queue_active(&a) && !strcmp(a.current.id, "ra.789"));
    combined->n = 1;
    combined->songs[0] = (struct song){.id = "123", .name = "Legacy", .local_favorite = true};
    controls.target = combined->songs[0];
    browser.playing = true;
    COPY(browser.radio_title, "Radio song");
    COPY(browser.radio_id, "123");
    player_event(&a, FF_START, 0, false);
    assert(!a.current.favorite);
    COPY(browser.favorite_id, "123");
    browser.favorite_on = true;
    COPY(browser.message, "Saved to Apple favorites");
    COPY(a.status, "Updating");
    player_event(&a, FF_START, 1, false);
    assert(!strcmp(a.status, browser.message) && a.current.favorite && controls.target.favorite);
    assert(combined->n == 1 && combined->songs[0].favorite && combined->songs[0].local_favorite);
    assert(a.tabs[SEARCH].songs[0].favorite && a.tabs[QUEUE].songs[0].favorite && cloud->n == 1);
    // Same response text, but for a track which disappeared during playback.
    a.favorite_target = (struct song){.id = "987", .name = "Original title"};
    COPY(browser.favorite_id, "987");
    COPY(a.status, "Updating");
    player_event(&a, FF_START, 1, false);
    assert(!strcmp(a.status, browser.message) && combined->n == 2 && cloud->n == 2);
    assert(!strcmp(combined->songs[1].name, "Original title"));
    COPY(browser.message, "Could not confirm");
    COPY(a.status, "Updating");
    browser.favorite_on = false;
    player_event(&a, FF_START, -1, false);
    assert(!strcmp(a.status, browser.message) && combined->n == 2);
    combined->selected = combined->first = cloud->selected = cloud->first = 1;
    COPY(browser.favorite_id, "123");
    player_event(&a, FF_START, 1, false);
    assert(!controls.target.favorite && !a.current.favorite && !apple_favorite(&a, "123"));
    assert(combined->n == 2 && cloud->n == 1 && !cloud->selected && !cloud->first);
    COPY(browser.favorite_id, "987");
    player_event(&a, FF_START, 1, false);
    assert(combined->n == 1 && !combined->selected && !combined->first && !cloud->n);
    a.ff = NULL;
    a.controls = NULL;
}
static void stations(void) {
    a.ff = (struct firefox *)&browser;
    a.offline = true;
    player_station(&a, "11", "Lantern");
    assert(!strcmp(selected, "ra.789"));
    a.offline = false;
    player_station(&a, "ra.11", "Invalid");
    assert(!strcmp(selected, "ra.789"));
    player_station(&a, "11", "Lantern");
    assert(!strcmp(selected, "ra.11") && a.page == SEARCH && a.tabs[SEARCH].n == 3);
    assert(queue_active(&a) && a.tabs[QUEUE].n == 1 && !strcmp(a.tabs[QUEUE].songs[0].id, "ra.11"));
    browser.seeded = browser.playing = true;
    browser.duration = 201;
    COPY(browser.radio_id, "12");
    COPY(browser.radio_title, "Harbor");
    COPY(browser.radio_album, "Shore");
    player_event(&a, FF_START, 0, false);
    assert(!strcmp(a.current.name, "Harbor") && !strcmp(a.current.album, "Shore") && a.duration == 201);
    assert(!strcmp(a.current.id, "ra.11") && !strcmp(a.tabs[QUEUE].songs[0].name, "Station · Lantern"));
    player_action(&a, NEXT, 0);
    assert(!strcmp(command_sent, "next"));
    player_action(&a, PREV, 0);
    assert(!strcmp(command_sent, "previous"));
    player_action(&a, PLAY_NEXT, 1);
    player_station(&a, "33", "Night Trio");
    assert(!strcmp(selected, "ra.33") && queue_active(&a));
    assert(a.tabs[QUEUE].n == 2 && a.queued[1] && !strcmp(a.tabs[QUEUE].songs[1].id, "456"));
    player_action(&a, NEXT, 0);
    assert(!strcmp(selected, "456") && !a.queued[1]);
    const struct song track = {.id = "500", .name = "Continue"};
    browser = (struct ff_state){.pending = true};
    player_resume(&a, &track, 28);
    assert(a.resume.seeking && !strcmp(selected, track.id));
    player_event(&a, FF_START, 0, false);
    assert(a.resume.seeking);
    browser = (struct ff_state){.playing = true, .duration = 100};
    player_event(&a, FF_START, 0, false);
    assert(!a.resume.seeking && !strcmp(command_sent, "seek") && fabs(command_value - 28) < .001);
    command_sent[0] = 0;
    player_event(&a, FF_START, 0, false);
    assert(!*command_sent);
    player_resume(&a, &track, 42);
    player_select_from(&a, SEARCH, 1);
    assert(!a.resume.seeking && !strcmp(selected, "456"));
    a.ff = NULL;
}
int main(void) {
    assert(lists_init(&a));
    settings();
    assert(restrict_self());
    a.ring = ring_open(false);
    assert(a.ring);
    for (int i = 0; i < 3; i++) sample(i, 220 << i, 3);
    waveform();
    assert(ring_timeout(a.ring, 18000, TEST_END, false));
    queue_playback();
    transport();
    streams();
    favorite_events();
    stations();
    player_finish(&a);
    ring_close(a.ring);
    for (int i = 0; i < 3; i++) assert(!unlink(paths[i]));
    assert(waitpid(-1, NULL, WNOHANG) < 0 && errno == ECHILD);
    puts(
        "Auto Mix settings, Cider import, two exact spectral overlaps and uninterrupted queue passed.");
}
