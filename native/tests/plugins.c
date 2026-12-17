// SPDX-License-Identifier: GPL-3.0-only
// Synthetic profile only. Never connect to a Wayland session or a user clipboard.
#include "app.h"
#include "plugins.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static struct app a;
static void fixture(const char *path, const char *contents) {
    int fd = open(path, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
    assert(fd >= 0);
    size_t len = strlen(contents);
    assert(write(fd, contents, len) == (ssize_t)len && !close(fd));
}
static void load(void) {
    assert(!a.plugins && !plugins_count(&a));
    a.ring = ring_open(false);
    assert(a.ring && plugins_open(&a) && plugins_count(&a) == 2);
    assert(ring_timeout(a.ring, 100, TEST_END, false));
    for (;;) {
        uint64_t tag;
        int result;
        bool more;
        assert(ring_next(a.ring, &tag, &result, &more, true) == 1);
        if (tag == TEST_END) break;
        assert(!more && tag >= PLUGINS_START && tag < PLUGINS_END);
        plugins_event(&a, tag, result);
    }
}
static void finish(void) {
    plugins_wayland_close(&a);
    ring_close(a.ring);
    plugins_close(&a);
}
static void pasted(struct app *app, const char *text) {
    (void)app;
    (void)text;
    assert(0 && "No clipboard present");
}
#define PACK(id, commands) "{\"format\":1,\"id\":\"" id "\",\"name\":\"Demo\",\"description\":\"Test\",\"commands\":[" commands "]}"
#define ITEM(action) "{\"title\":\"Demo\",\"action\":\"" action "\"}"
#define VAL(action, n) "{\"title\":\"Demo\",\"action\":\"" action "\",\"value\":" #n "}"
#define MSG(template) "{\"title\":\"Demo\",\"action\":\"copy\",\"text\":\"" template "\"}"

int main(void) {
    char temp[] = "/tmp/pear-plugins-XXXXXX";
    assert(mkdtemp(temp));
    assert(!setenv("HOME", temp, 1) && !setenv("XDG_CONFIG_HOME", temp, 1) && !setenv("XDG_DATA_HOME", temp, 1));
    snprintf(a.root, sizeof a.root, "%s/pear-music", temp);
    assert(!mkdir(a.root, 0700));
    char prefs[128], source[128];
    snprintf(prefs, sizeof prefs, "%s/pear-music/preferences.json", temp);
    snprintf(source, sizeof source, "%s/pear-music/command-plugins.json", temp);
    fixture(prefs, "{\"commandPlugins\":[" PACK("tempo", VAL("speed", 0.9)) "],\"pluginEnabled\":{\"rehearsal\":false}}");
    fixture(source, "\xef\xbb\xbf["
        PACK("tempo", ITEM("artist")) ","
        PACK("bad-id!", ITEM("artist")) ","
        PACK("command", ITEM("shell")) ","
        PACK("two", ITEM("mark") ",{\"title\":\"dEmO\",\"action\":\"clear\"}") ","
        PACK("speed", VAL("speed", 9)) ","
        PACK("seek", VAL("seek", 1.5)) ","
        PACK("sleep", VAL("sleep", 181)) ","
        PACK("script", "{\"title\":\"Name\",\"action\":\"artist\",\"script\":\"code\"}") ","
        PACK("meta", MSG("{secret}")) ","
        PACK("control", MSG("test\\u202etext")) ","
        PACK("template", MSG("{album} {artist} {title} {time} {url}")) ","
        PACK("timer", VAL("sleep", 60)) "]");
    load();
    assert(plugins_count(&a) == 5);
    assert(!plugins_get(&a, -1) && !plugins_get(&a, 5));
    const struct plugin_pack *pack = plugins_get(&a, 0);
    assert(!strcmp(pack->id, "rehearsal") && !pack->enabled && pack->count == 6);
    assert(!strcmp(plugins_get(&a, 1)->id, "liner-notes"));
    pack = plugins_get(&a, 2);
    assert(!strcmp(pack->id, "tempo") && pack->enabled && pack->commands[0].value == 0.9);
    assert(!strcmp(plugins_get(&a, 4)->id, "timer"));
    pack = plugins_get(&a, 3);
    assert(!strcmp(pack->id, "template") && pack->enabled && pack->count == 1);
    const struct plugin_item *item = pack->commands;
    char out[256];
    assert(!plugin_render(&a, item, out, sizeof out));
    a.have_song = true;
    a.position = 123.99;
    COPY(a.market, "th");
    COPY(a.current.id, "1234");
    COPY(a.current.name, "{album}");
    COPY(a.current.album, "A");
    COPY(a.current.artist, "B");
    assert(!plugin_render(&a, item, out, 5));
    assert(plugin_render(&a, item, out, sizeof out));
    assert(!strcmp(out, "A B {album} 2:03 https://music.apple.com/th/song/1234"));
    assert(!plugin_copy(&a, item) && !plugin_paste(&a, pasted));
    a.current.path = "/private/test";
    assert(!plugin_render(&a, item, out, sizeof out));
    assert(plugin_render(&a, plugins_get(&a, 1)->commands, out, sizeof out));
    assert(!strcmp(out, "B — {album}"));
    finish();

    a.guest = true;
    load();
    assert(plugins_count(&a) == 2 && plugins_get(&a, 0)->enabled);
    finish();
    a.guest = false;
    assert(!unlink(prefs) && !unlink(source));
    fixture(source, "{\"id\":\"bad\",\"id\":\"dup\",\"format\":1,\"name\":\"Demo\",\"description\":\"Test\",\"commands\":[" ITEM("mark") "]}");
    load();
    assert(plugins_count(&a) == 2);
    finish();
    assert(!unlink(source));
    fixture(source, PACK("too-large", ITEM("album")));
    assert(!truncate(source, 512 * 1024 + 1));
    load();
    assert(plugins_count(&a) == 2);
    finish();
    assert(!unlink(source));
    fixture(prefs, PACK("elsewhere", ITEM("album")));
    assert(!symlink(prefs, source));
    load();
    assert(plugins_count(&a) == 2);
    finish();
    assert(!unlink(source) && !unlink(prefs) && !rmdir(a.root) && !rmdir(temp));
    puts("Command plugins: bundled, migration, restricted imports, templates and guest isolation passed");
}
