// SPDX-License-Identifier: GPL-3.0-only
// Drive the real file and panel lifecycle with a synthetic player and sheets.
#include "replay_panel.h"
#include "panels.h"
#include "desktop.h"
#include "firefox.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static struct app app;
static struct controls controls;
static struct ff_state radio;
const struct ff_state *firefox_state(struct firefox *f) { (void)f; return &radio; }
bool song_id(const char *s) { return *s && strspn(s, "0123456789") == strlen(s); }
void catalog_show(struct app *a, const char *id, int how) { (void)a; (void)id; (void)how; abort(); }
void navigate(struct app *a, enum page p) { a->page = p; }
void option(struct app *a, enum icon_id icon, const char *name, const char *detail, int op, int arg) {
    struct choice *o = &a->controls->items[a->controls->count++];
    *o = (struct choice){.icon = icon, .op = op, .argument = arg};
    COPY(o->title, name);
    COPY(o->detail, detail);
}
void button(struct app *a, enum icon_id icon, const char *name, int op, int arg) {
    option(a, icon, name, "", op, arg);
}
void text_entry(struct app *a, const char *title, const char *hint) {
    COPY(a->controls->title, title);
    COPY(a->controls->hint, hint);
}
void open_menu(struct app *a, enum sheet sheet) {
    a->controls->sheet = sheet;
    a->controls->count = 0;
    replay_menu(a, sheet);
}
bool desktop_pick_file(struct desktop *d, enum desktop_pick_kind kind) { (void)d; (void)kind; return false; }
bool replay_card_draw(struct app *a, uint32_t *pixels) {
    assert(replay_current(a, NULL)->plays);
    memset(pixels, 255, REPLAY_CARD_W * REPLAY_CARD_H * 4);
    return true;
}
static void select_item(const char *title) {
    for (int i = 0; i < controls.count; i++) {
        const struct choice *o = &controls.items[i];
        if (!strcmp(o->title, title)) {
            assert(o->op == REPLAY_CHOICE);
            replay_choose(&app, o->argument);
            return;
        }
    }
    abort();
}

int main(void) {
    char dir[] = "./replay-test-XXXXXX", root[PATH_MAX], path[PATH_MAX + 16], card[PATH_MAX];
    assert(mkdtemp(dir) && realpath(dir, root));
    assert(!setenv("HOME", root, 1) && !setenv("XDG_CONFIG_HOME", root, 1));
    snprintf(path, sizeof path, "%s/replay.log", root);
    app.controls = &controls;
    app.current = (struct song){.path = "/music/test.flac", .name = "Test", .artist = "Orchard"};
    app.have_song = app.playing = true;
    app.duration = 180;
    assert(replay_open(&app, path));
    replay_update(&app, true);
    app.replay->clock.heard = 65;
    replay_update(&app, false);
    app.guest = true;
    replay_update(&app, true);
    assert(!app.replay->clock.active);
    app.guest = false;
    replay_update(&app, true);
    app.replay->clock.heard = 60;
    controls.view.no_history = true;
    replay_close(&app);
    controls.view.no_history = false;
    assert(access(path, F_OK)); // opt-out discards even an active session

    assert(replay_open(&app, path));
    replay_update(&app, true);
    app.replay->clock.heard = 90;
    for (int i = 0; i < 1000; i++) replay_update(&app, true);
    app.have_song = false;
    replay_update(&app, true);
    assert(!app.replay->loaded && !app.replay->log.nplays);
    struct stat st;
    assert(!stat(path, &st) && (st.st_mode & 0777) == 0600);
    app.have_song = true;
    app.current = (struct song){.id = "ra.1"};
    COPY(radio.radio_id, "1001");
    COPY(radio.radio_title, "Green Hill");
    replay_update(&app, true);
    app.replay->clock.heard = 60;
    COPY(radio.radio_id, "1002");
    replay_update(&app, true);
    app.replay->clock.heard = 40;
    replay_close(&app); // close flushes a final unfinished track
    assert(replay_open(&app, path));
    struct replay_now now;
    const struct replay_summary *s = replay_current(&app, &now);
    assert(s && s->seconds == 190 && s->plays == 3 && now.today_seconds == 190);
    for (int i = 0; i < 1000; i++) assert(replay_current(&app, &now) == s);
    assert(app.replay->cache.computed == 1);
    replay_action(&app, RB_MONTHS);
    assert(controls.count == 1 && *controls.items[0].detail);
    replay_action(&app, RB_YEAR);
    replay_action(&app, RB_YEARS);
    assert(controls.count == 1 && *controls.items[0].detail);
    replay_action(&app, RB_ALL);
    assert(replay_current(&app, NULL)->period.kind == REPLAY_ALL);
    replay_action(&app, RB_GOAL);
    select_item("Daily · 30 min");
    assert(replay_current(&app, NULL)->goal_minutes == 30);
    replay_action(&app, RB_GOAL);
    select_item("Other weekly goal…");
    assert(controls.sheet == REPLAY_GOAL_MINUTES);
    replay_submit(&app, controls.sheet, "10081");
    assert(app.replay->log.goal_minutes == 30);
    replay_submit(&app, controls.sheet, "3");
    assert(replay_current(&app, NULL)->goal_met == 1);
    replay_close(&app);
    assert(replay_open(&app, path));
    replay_action(&app, RB_GOAL);
    assert(app.replay->log.goal == REPLAY_GOAL_WEEKLY && app.replay->log.goal_minutes == 3);
    select_item("Turn off goal");
    assert(!app.replay->log.goal);
    replay_action(&app, RB_SHARE);
    assert(*replay_card_name(&app, card, sizeof card));
    select_item("Save to Pictures");
    assert(!stat(card, &st) && st.st_size && !replay_card_save(&app, card, false));
    assert(!replay_card_save(&app, path, true)); // file chooser cannot replace a non-PNG
    assert(!unlink(card));
    *strrchr(card, '/') = 0;
    assert(!rmdir(card));
    replay_close(&app);
    assert(!unlink(path) && !rmdir(root));
    puts("Replay recording, privacy, sheets, persistence and export passed.");
}
