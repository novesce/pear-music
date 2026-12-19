// SPDX-License-Identifier: GPL-3.0-only
// No user directories, desktop services, network or real accounts.
#include "scrobble.h"
#include <assert.h>
#include <curl/curl.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

static struct app a;
static struct listening_clock clock_state;
static enum report_kind step(int elapsed, double position) {
    a.position = position;
    return scrobble_observe(&clock_state, &a, elapsed * 1000, 100 + elapsed, true, true);
}
static void pump(void) {
    for (;;) {
        uint64_t tag;
        int result;
        bool more;
        assert(ring_next(a.ring, &tag, &result, &more, true) == 1);
        assert(tag >= SC_START && tag < SC_END);
        if (scrobble_event(&a, tag, result, more)) return;
    }
}
static void write_config(const char *path, const char *value, mode_t mode) {
    int fd = open(path, O_CREAT | O_EXCL | O_CLOEXEC | O_WRONLY, 0600);
    assert(fd >= 0 && write(fd, value, strlen(value)) == (ssize_t)strlen(value));
    assert(!fchmod(fd, mode) && !close(fd));
}
static void imports(const char *dir) {
    char path[512], link[512];
    snprintf(path, sizeof path, "%s/private.json", dir);
    snprintf(link, sizeof link, "%s/link", dir);
    const char *data[] = {
        "{\"Key\":\"KKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKK\",\"Secret\":\"XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX\","
        "\"Session\":\"SSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSS\",\"Scrobble\":true,\"NowPlaying\":true}",
        "{\"Service\":\"Libre.fm\",\"Token\":\"SSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSS\"}",
        "{\"Service\":\"Maloja\",\"Token\":\"fake-key\",\"Destination\":\"https://example.invalid/"
        "private-path\","
        "\"Scrobble\":true}",
        "{\"Service\":\"ListenBrainz\",\"Token\":\"lb-fake-token\",\"Scrobble\":true,\"NowPlaying\":true}"};
    assert(!scrobble_import(&a, SC_LASTFM, "relative.json"));
    assert(!scrobble_set(&a, SC_LASTFM, true, true));
    a.guest = true;
    assert(!scrobble_import(&a, SC_LASTFM, path));
    a.guest = false;
    write_config(path, data[0], 0644);
    assert(scrobble_import(&a, SC_LASTFM, path));
    pump();
    assert(!scrobble_enabled(&a, SC_LASTFM));
    assert(!chmod(path, 0600) && !symlink(path, link));
    assert(scrobble_import(&a, SC_LASTFM, link));
    pump();
    assert(!scrobble_enabled(&a, SC_LASTFM) && !unlink(link));
    assert(scrobble_import(&a, SC_MALOJA, path));
    pump();
    assert(!scrobble_enabled(&a, SC_MALOJA) && !unlink(path));
    for (int i = 0; i < SC_SERVICES; i++) {
        write_config(path, data[i], i ? 0400 : 0600);
        assert(scrobble_import(&a, i, path) && !scrobble_ready(&a, i));
        pump();
        assert(scrobble_ready(&a, i) && !scrobble_live(&a, i) && !scrobble_history(&a, i));
        assert(!scrobble_import(&a, i, path));
        assert(*scrobble_destination(&a, i));
        if (i == SC_MALOJA) assert(!strcmp(scrobble_destination(&a, i), "https://example.invalid:443"));
        assert(scrobble_set(&a, i, true, false) && scrobble_history(&a, i) && !scrobble_live(&a, i));
        if (i == SC_MALOJA)
            assert(!scrobble_set(&a, i, false, true));
        else {
            assert(scrobble_set(&a, i, false, true) && !scrobble_history(&a, i) &&
                   scrobble_live(&a, i));
            assert(scrobble_set(&a, i, true, true) && scrobble_history(&a, i) && scrobble_live(&a, i));
        }
        assert(scrobble_set(&a, i, false, false) && !scrobble_history(&a, i) && !scrobble_live(&a, i));
        assert(scrobble_toggle(&a, i) && !scrobble_enabled(&a, i) && !*scrobble_destination(&a, i));
        assert(!unlink(path));
    }
}
int main(void) {
    char path[] = "/tmp/pear-scrobble-XXXXXX";
    assert(mkdtemp(path));
    assert(!setenv("XDG_CONFIG_HOME", path, 1));
    assert(!setenv("HOME", path, 1));
    assert(!setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/pear-test", 1));
    assert(!curl_global_init(CURL_GLOBAL_DEFAULT));
    assert(scrobble_check());
    a.ring = ring_open(false);
    assert(a.ring);
    for (int i = 0; i < SC_SERVICES; ++i) {
        assert(*scrobble_name(i));
        assert(!scrobble_enabled(&a, i));
        assert(!scrobble_toggle(&a, i));
        assert(strstr(scrobble_status(&a, i), "Connect"));
    }
    imports(path);
    a.current = (struct song){.name = "Track", .artist = "Artist", .id = "123"};
    a.playing = a.have_song = a.remote = true;
    a.duration = 40;
    a.speed = 1;
    assert(step(0, 0) == REPORT_NONE);
    assert(step(1, 1) == REPORT_LIVE);
    assert(step(2, 1) == REPORT_NONE);
    assert(step(3, 15) == REPORT_NONE && clock_state.heard == 1);
    a.playing = false;
    assert(step(4, 16) == REPORT_NONE);
    a.playing = true;
    assert(step(5, 17) == REPORT_NONE);
    assert(step(10, 18) == REPORT_NONE && clock_state.heard == 1);
    for (int i = 1; i < 19; ++i) assert(step(10 + i, 18 + i) == REPORT_NONE);
    assert(step(29, 37) == REPORT_LISTEN);
    assert(step(30, 38) == REPORT_NONE && clock_state.start == 100);
    assert(step(31, 0) == REPORT_NONE && clock_state.start == 131);
    assert(step(32, 1) == REPORT_LIVE);
    a.current.video = true;
    assert(step(33, 2) == REPORT_NONE && !clock_state.start);
    a.current.video = false;
    a.current.path = "/tmp/test.flac";
    assert(step(34, 3) == REPORT_NONE && !clock_state.start);
    a.current.path = NULL;
    a.duration = 30;
    assert(step(35, 4) == REPORT_NONE && !clock_state.start);
    a.duration = 600;
    COPY(a.current.id, "ra.1234");
    assert(step(36, 5) == REPORT_NONE && !clock_state.start);
    COPY(a.current.id, "567");
    for (int i = 0; i < 240; ++i) assert(step(40 + i, i) != REPORT_LISTEN);
    assert(step(280, 240) == REPORT_LISTEN);
    scrobble_update(&a);
    scrobble_close(&a);
    ring_close(a.ring);
    curl_global_cleanup();
    assert(!rmdir(path));
    puts("Scrobbling consent, payloads, seeking, pause, replay, eligibility and thresholds passed.");
}
