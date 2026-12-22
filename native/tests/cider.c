// SPDX-License-Identifier: GPL-3.0-only
// Checked-in demo and synthetic archives. --live requires isolated virtual KWin.
#include "app.h"
#include "firefox.h"
#include "cider.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

// Automatic online lookups stay off in tests.
bool fetch(struct app *a, const char *url, int request, unsigned version) {
    (void)a, (void)url, (void)request, (void)version;
    return false;
}
bool auto_lyrics(const struct app *a) { return (void)a, false; }
bool firefox_lyrics(struct firefox *f, const char *id, bool words, void (*done)(void *, json_t *), void *opaque) {
    (void)f, (void)id, (void)words, (void)done, (void)opaque;
    return false;
}
static struct app app;
static const struct plugin_pack *load(const char *path) {
    assert(cider_load(&app, path) && !cider_pack(&app));
    assert(!cider_load(&app, path));
    assert(ring_timeout(app.ring, 2000, TEST_END, false));
    for (;;) {
        uint64_t tag;
        int result;
        bool more;
        assert(ring_next(app.ring, &tag, &result, &more, true) == 1);
        assert(tag >= CIDER_START && tag < CIDER_END && !more);
        app.dirty = false;
        cider_event(&app, tag, result);
        if (app.dirty) break;
    }
    assert(ring_unwatch(app.ring, TEST_END));
    return cider_pack(&app);
}
static void put(const char *path, const void *data, size_t n) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    assert(fd >= 0 && write(fd, data, n) == (ssize_t)n && !close(fd));
}
static void le(unsigned char *p, unsigned n, unsigned value) {
    for (unsigned i = 0; i < n; ++i)
        p[i] = value >> (i * 8);
}
static unsigned char zip[8192];
static size_t package(const char *jsname, const char *source, const char *manifest) {
    int count = strstr(source, "./chunk.js") ? 3 : 2;
    const char *names[] = {*manifest == '{' ? "dist/plugin.json" : "dist/plugin.yml", jsname,
                           "dist/chunk.js"};
    const char *data[] = {manifest, source, "export const label = 'Choose song'"};
    unsigned starts[3], pos = 0;
    memset(zip, 0, sizeof zip);
    for (int i = 0; i < count; ++i) {
        unsigned char *loc = zip + pos;
        starts[i] = pos;
        unsigned len = strlen(names[i]), size = strlen(data[i]);
        le(loc, 4, 0x04034b50);
        le(loc + 4, 2, 20);
        le(loc + 8, 2, i ? 8 : 0);
        le(loc + 14, 4, crc32(0, (const unsigned char *)data[i], size));
        le(loc + 22, 4, size);
        le(loc + 26, 2, len);
        memcpy(loc + 30, names[i], len);
        pos += 30 + len;
        if (i) {
            z_stream z = {.next_in = (unsigned char *)data[i],
                          .avail_in = size,
                          .next_out = zip + pos,
                          .avail_out = sizeof zip - pos};
            assert(deflateInit2(&z, 1, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK);
            assert(deflate(&z, Z_FINISH) == Z_STREAM_END && deflateEnd(&z) == Z_OK);
            size = z.total_out;
        } else
            memcpy(zip + pos, data[i], size);
        le(loc + 18, 4, size);
        pos += size;
    }
    unsigned dir = pos;
    for (int i = 0; i < count; ++i) {
        unsigned len = strlen(names[i]);
        le(zip + pos, 4, 0x02014b50);
        memcpy(zip + pos + 6, zip + starts[i] + 4, 26);
        le(zip + pos + 42, 4, starts[i]);
        memcpy(zip + pos + 46, names[i], len);
        pos += 46 + len;
    }
    le(zip + pos, 4, 0x06054b50);
    le(zip + pos + 8, 2, count);
    le(zip + pos + 10, 2, count);
    le(zip + pos + 12, 4, pos - dir);
    le(zip + pos + 16, 4, dir);
    return pos + 22;
}
static void sample(const char *path, char *data, size_t cap) {
    FILE *f = fopen(path, "rb");
    assert(f);
    size_t n = fread(data, 1, cap, f);
    assert(n && n < cap && feof(f) && !fclose(f));
    data[n] = 0;
}

static int actions;
void player_action(struct app *a, enum action action, double v) {
    assert(a == &app && action == SEEK && v == .05);
    ++actions;
}
void player_select(struct app *a, int index) {
    assert(a == &app && a->page == QUEUE && index == 1);
    ++actions;
}
void firefox_control(struct firefox *f, const char *cmd, double value) {
    (void)f;
    (void)cmd;
    (void)value;
    assert(0);
}
void local_control(struct app *a, const char *cmd, double value) {
    (void)a;
    (void)cmd;
    (void)value;
    assert(0);
}
enum wait_for { READY, COPY_TEXT, ACTION };
static void wait_for(enum wait_for op) {
    const struct cider_view *v = cider_view(&app);
    assert(v && v->running);
    assert(ring_timeout(app.ring, 15000, TEST_END, false));
    while (op == READY ? !v->ready : op == COPY_TEXT ? !v->copy[0] : !actions) {
        uint64_t tag;
        int result;
        bool more;
        assert(ring_next(app.ring, &tag, &result, &more, true) == 1);
        assert(tag >= CIDER_LIVE_START && tag < CIDER_LIVE_END);
        cider_live_event(&app, tag, result, more);
        if (!v->running) fprintf(stderr, "Worker stopped: %s\n", app.status);
        assert(v->running);
    }
    assert(ring_unwatch(app.ring, TEST_END));
}
static void live(void) {
    assert(getenv("WAYLAND_DISPLAY") && !strcmp(getenv("WAYLAND_DISPLAY"), "pear-test") &&
           getenv("XDG_RUNTIME_DIR") && strstr(getenv("XDG_RUNTIME_DIR"), "/pear-cider-display-"));
    app.have_song = app.remote = app.playing = true;
    app.position = 17;
    app.duration = 100;
    app.volume = .3;
    app.speed = 1;
    COPY(app.current.name, "Song");
    COPY(app.current.id, "12345");
    COPY(app.current.artist, "Artist");
    COPY(app.market, "US");
    const struct cider_view *v = cider_view(&app);
    assert(v && !v->running && !strcmp(v->id, "music.pear.phrases"));
    app.guest = true;
    assert(!cider_start(&app, true, true));
    app.guest = false;
    assert(cider_start(&app, false, false) && !cider_start(&app, true, true));
    wait_for(READY);
    assert(v->count == 2 && !v->playback && !v->queue);
    cider_run(&app, 0);
    cider_run(&app, 1);
    wait_for(COPY_TEXT);
    assert(!actions && !strcmp(v->copy, "Song · Artist"));
    cider_clear_copy(&app);
    assert(!v->copy[0]);
    COPY(app.current.name, "Changed");
    cider_update(&app);
    cider_run(&app, 1);
    wait_for(COPY_TEXT);
    assert(!strcmp(v->copy, "Changed · Artist"));
    cider_stop(&app);
    assert(!v->running && !v->copy[0] && !v->count);
    assert(cider_start(&app, true, true));
    wait_for(READY);
    assert(v->playback && v->queue);
    cider_run(&app, 0);
    wait_for(ACTION);
    assert(actions == 1);
    cider_stop(&app);
    app.have_song = app.remote = app.playing = false;
    puts("Isolated Cider worker, live state, playback permission, copy review, stop and restart "
         "passed.");
}

static void bundled(const char *file, bool isolated) {
    const char js[] = "import {label} from './chunk.js';"
                      "import {useMusicKit,addMainMenuEntry} from '@ciderapp/pluginkit';"
                      "export default {identifier:'demo.module',setup(){"
                      "const mk=useMusicKit();"
                      "if(mk.nowPlayingItem || mk.queue.items.length!==1 || "
                      "mk.queue.items[0].id!=='23456')throw Error();"
                      "addMainMenuEntry({label,onClick:()=>mk.changeToMediaAtIndex(0)});"
                      "}}";
    const char meta[] = "{\"identifier\":\"demo.module\",\"name\":\"Demo module\","
                        "\"main\":\"plugin.js\",\"version\":\"1.0\"}";
    put(file, zip, package("dist/plugin.js", js, meta));
    assert(!load(file)); // dynamic commands only
    const struct cider_view *v = cider_view(&app);
    assert(v && !v->running && !strcmp(v->name, "Demo module") && !strcmp(v->version, "1.0"));
    if (isolated) {
        struct list *q = &app.tabs[QUEUE];
        q->n = 2;
        app.have_song = true;
        app.remote = false;
        app.current.path = "/private/file";
        q->songs[0] = app.current;
        COPY(q->songs[1].id, "23456");
        COPY(q->songs[1].name, "Public track");
        actions = 0;
        assert(cider_start(&app, true, true));
        wait_for(READY);
        assert(v->count == 1 && !strcmp(v->labels[0], "Choose song"));
        cider_show(&app);
        cider_run(&app, 0);
        wait_for(ACTION);
        assert(actions == 1 && app.page != QUEUE);
        cider_stop(&app);
        app.have_song = false;
    }
    cider_forget(&app);
    assert(!cider_view(&app));
}
static void folder(const char *dir, bool isolated) {
    char build[160], module[192], meta[192], link[192];
    snprintf(build, sizeof build, "%s/dist", dir);
    snprintf(module, sizeof module, "%s/plugin.js", build);
    snprintf(meta, sizeof meta, "%s/plugin.json", build);
    snprintf(link, sizeof link, "%s/reference.js", build);
    assert(!mkdir(build, 0700));
    const char json[] =
        "{\"identifier\":\"test.analyser\",\"name\":\"Analyzer\",\"main\":\"plugin.js\"}";
    const char code[] = "import {addMainMenuEntry} from '@ciderapp/pluginkit';"
                        "export default {identifier:'test.analyser',setup(){"
                        "const a=window.CiderAudio.context.createAnalyser();"
                        "addMainMenuEntry({label:'Spectrum',onClick:()=>{"
                        "const data=new Uint8Array(a.frequencyBinCount);a.getByteFrequencyData(data);"
                        "parent.postMessage({type:'action',action:'panel',value:'mini'},'*');"
                        "parent.postMessage({type:'action',action:'panel',value:'airplay'},'*');"
                        "navigator.clipboard.writeText('Peak '+Math.max(...data));"
                        "}})}}";
    put(module, code, strlen(code));
    put(meta, json, strlen(json));
    assert(!symlink(module, link));
    assert(!load(dir) && !cider_view(&app) && !unlink(link));
    assert(!load(dir) && cider_view(&app));
    if (isolated) {
        uint8_t levels[28];
        memset(levels, 50, sizeof levels);
        for (int i = 0; i < 2; i++) {
            assert(cider_start_granted(&app, i != 0, false, i != 0));
            wait_for(READY);
            assert(cider_meter(&app) == (i != 0));
            cider_feed(&app, levels);
            cider_run(&app, 0);
            wait_for(COPY_TEXT);
            assert(!strcmp(cider_view(&app)->copy, i ? "Peak 128" : "Peak 0"));
            assert(cider_poll(&app) == (i ? CIDER_REQUEST_MINI : CIDER_REQUEST_AIRPLAY));
            assert(cider_poll(&app) == CIDER_REQUEST_NONE);
            cider_clear_copy(&app);
            cider_feed(&app, NULL);
            cider_run(&app, 0);
            wait_for(COPY_TEXT);
            assert(!strcmp(cider_view(&app)->copy, "Peak 0"));
            cider_stop(&app);
            assert(!cider_meter(&app) && cider_poll(&app) == CIDER_REQUEST_NONE);
        }
    }
    assert(!unlink(module) && !unlink(meta) && !rmdir(build));
    puts("Cider build folder import and link rejection passed.");
}
int main(int argc, char **argv) {
    assert(lists_init(&app));
    assert(restrict_self());
    char dir[] = "/tmp/pear-cider-XXXXXX", example[PATH_MAX], path[128], file[128];
    assert(mkdtemp(dir));
    assert(!setenv("HOME", dir, 1) && !setenv("XDG_DATA_HOME", dir, 1) &&
           !setenv("XDG_CONFIG_HOME", dir, 1));
    snprintf(path, sizeof path, "%s/script.js", dir);
    snprintf(file, sizeof file, "%s/demo.zip", dir);
    app.ring = ring_open(false);
    assert(app.ring && !cider_load(&app, "relative.js") && !cider_load(&app, "/"));
    app.guest = true;
    assert(!cider_load(&app, path));
    app.guest = false;
    assert(realpath("../examples/cider/plugin.js", example) ||
           realpath("examples/cider/plugin.js", example));
    const struct plugin_pack *p = load(example);
    assert(p && p->count == 2);
    assert(!strcmp(p->commands[0].action, "seek") && p->commands[0].value == -12);
    assert(!strcmp(p->commands[1].text, "{title} · {artist}"));
    bool isolated = argc == 2 && !strcmp(argv[1], "--live");
    if (isolated) live();
    bundled(file, isolated);
    folder(dir, isolated);
    assert(!symlink(example, path) && !load(path) && !unlink(path));
    char phrases[2048], yml[1024];
    sample(example, phrases, sizeof phrases);
    assert(strlen(example) + 1 < sizeof example);
    strcpy(strrchr(example, '.') + 1, "yml");
    sample(example, yml, sizeof yml);
    put(file, zip, package("dist/plugin.js", phrases, yml));
    p = load(file);
    assert(p && p->count == 2 && p->commands[0].value == -12);

    const char js[] =
        "import {AppleMusic as p,addMainMenuEntry as register} from '@ciderapp/pluginkit';"
        "addMainMenuEntry({label:'misleading', onClick:()=>AppleMusic.pause()});"
        "menu.addMenuItem({label:'Next', onClick() {store.skipToNext();}});"
        "menu.addMenuItem({label:'Speed', onClick: () => useMusicKit().setPlaybackRate(0.9)});"
        "menu.addMenuItem({label:'Copy', onClick: () => "
        "navigator.clipboard.writeText(AppleMusic.nowPlayingItem.attributes.name)});"
        "register({label:'Skip',onClick:()=>p.seekToTime(p.currentPlaybackTime+10)});";
    const char manifest[] = "{\"name\":\"Demo\",\"identifier\":\"demo.cider\",\"entry\":{\"plugin.js\":"
                            "{\"type\":\"main\"}}}";
    size_t n = package("dist/plugin.js", js, manifest);
    put(file, zip, n);
    p = load(file);
    assert(p && p->count == 5 && !strcmp(p->commands[0].title, "Pause") &&
           !strcmp(p->commands[1].action, "next") && p->commands[2].value == .9 &&
           !strcmp(p->commands[3].text, "{title}") && p->commands[4].value == 10);
    zip[60] ^= 1;
    put(file, zip, n);
    assert(!load(file)); // altered manifest
    n = package("dist/../plugin.js", js, manifest);
    put(file, zip, n);
    assert(!load(file));
    n = package("dist/plugin.js", js, manifest);
    put(file, zip, n - 1);
    assert(!load(file));
    le(zip + n - 6, 4, 0xffffffff);
    put(file, zip, n);
    assert(!load(file));
    const char bad[] =
        "// addMainMenuEntry({label:'Next',onClick:()=>AppleMusic.next()})\n"
        "\"menu.addMenuItem({label:'Pause',onClick:()=>AppleMusic.pause()})\";"
        "addMainMenuEntry({label:'Copy',onClick:()=>navigator.clipboard.writeText('arbitrary text')});"
        "addMainMenuEntry({label:'Huge',onClick:()=>AppleMusic.setPlaybackRate(99)});"
        "addMainMenuEntry({label:'Two',onClick(){AppleMusic.next();fetch('/');}});"
        "addMainMenuEntry({label:'Bad',onClick:()=>fetch('https://invalid.test')});";
    put(path, bad, strlen(bad));
    assert(!load(path));
    put(path, js, strlen(js));
    assert(!truncate(path, 4 * MIB + 1) && !load(path));

    // Multi-plugin slots (up to 4) + persistent 0600 per-plugin config + install consent checks.
    COPY(app.root, dir);
    char cfg_path[PATH_MAX];
    assert(cider_config_path(&app, "demo.multi.one", cfg_path, sizeof cfg_path));
    assert(!cider_config_path(&app, "../escape", cfg_path, sizeof cfg_path));
    json_t *saved_cfg = json_pack("{s:{s:b,s:i},s:{s:s}}", "settings", "enabled", true, "gain", 3, "storage", "k", "v");
    assert(cider_config_save(&app, "demo.multi.one", saved_cfg));
    json_decref(saved_cfg);
    struct stat cfg_st;
    assert(lstat(cfg_path, &cfg_st) == 0 && (cfg_st.st_mode & 0777) == 0600);
    json_t *reloaded_cfg = cider_config_load(&app, "demo.multi.one");
    assert(json_is_object(reloaded_cfg));
    assert(json_integer_value(json_object_get(json_object_get(reloaded_cfg, "settings"), "gain")) == 3);
    json_decref(reloaded_cfg);

    // Load 4 distinct plugins into slots 0..3 concurrently.
    const char *slot_ids[4] = {"demo.multi.one", "demo.multi.two", "demo.multi.three", "demo.multi.four"};
    for (int s = 0; s < CIDER_MAX_SLOTS; s++) {
        char m[256];
        snprintf(m, sizeof m, "{\"name\":\"Plugin %d\",\"identifier\":\"%s\",\"main\":\"plugin.js\"}", s + 1, slot_ids[s]);
        size_t zn = package("dist/plugin.js", js, m);
        put(file, zip, zn);
        assert(cider_load_slot(&app, s, file));
        assert(ring_timeout(app.ring, 2000, TEST_END, false));
        for (;;) {
            uint64_t tag;
            int result;
            bool more;
            assert(ring_next(app.ring, &tag, &result, &more, true) == 1);
            app.dirty = false;
            cider_event(&app, tag, result);
            if (app.dirty) break;
        }
        assert(ring_unwatch(app.ring, TEST_END));
    }
    assert(cider_slot_count(&app) == 4);
    for (int s = 0; s < CIDER_MAX_SLOTS; s++) {
        assert(cider_find_slot(&app, slot_ids[s]) == s);
        assert(cider_select_slot(&app, s));
        assert(cider_view(&app) && !strcmp(cider_view(&app)->id, slot_ids[s]));
    }
    assert(cider_unload_id(&app, "demo.multi.two"));
    assert(cider_slot_count(&app) == 3 && cider_find_slot(&app, "demo.multi.two") == -1);

    // Consent-gated plugin install request validation.
    char req_id[64];
    assert(cider_request_install(&app, "cider-plugin://music.pear.test/plugin.js", req_id, sizeof req_id));
    assert(!strcmp(req_id, "music.pear.test"));
    assert(!cider_request_install(&app, "cider-plugin://../escape", req_id, sizeof req_id));
    assert(!cider_request_install(&app, "javascript:alert(1)", req_id, sizeof req_id));

    assert(unlink(cfg_path) == 0);
    char cfg_dir[PATH_MAX];
    snprintf(cfg_dir, sizeof cfg_dir, "%s/plugin-config", dir);
    assert(rmdir(cfg_dir) == 0);

    assert(!app.have_song && !app.playing && !app.ff);
    ring_close(app.ring);
    cider_close(&app);
    assert(!unlink(path) && !unlink(file) && !rmdir(dir));
    puts("Static Cider commands, Phrase tools, ZIP bounds, rejected actions, multi-slot and persistent config "
         "passed.");
}
