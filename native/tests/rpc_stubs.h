// SPDX-License-Identifier: GPL-3.0-only
// Player and UI doubles shared by the offline control tests.
#include "app.h"
#include "controls.h"
#include "deeplink.h"
#include "panels.h"
void refresh(struct app *a) { a->load_search = !a->offline; }
static int last_action;
static double last_value;
static int last_fav;
void player_action(struct app *a, enum action act, double val) {
    last_action = (int)act;
    last_value = val;
    if (act == PLAY) a->playing = !a->playing;
    else if (act == STOP) a->playing = false;
    else if (act == SHUFFLE) a->shuffle = !a->shuffle;
    else if (act == REPEAT) a->repeat = (a->repeat + 1) % 3;
    else if (act == VOLUME) a->volume = val;
    else if (act == SEEK) a->position = val * a->duration;
}
void player_favorite(struct app *a, const char *id, bool on) {
    (void)a; (void)id;
    last_fav = on ? 1 : -1;
}
void player_select(struct app *a, int index) { (void)a; (void)index; }
void firefox_control(struct firefox *f, const char *cmd, double val) { (void)f; (void)cmd; (void)val; }
void local_control(struct app *a, const char *cmd, double val) { (void)a; (void)cmd; (void)val; }
bool fetch(struct app *a, const char *u, int r, unsigned v) { (void)a; (void)u; (void)r; (void)v; return false; }
bool auto_lyrics(const struct app *a) { (void)a; return false; }
bool firefox_lyrics(struct firefox *f, const char *id, bool w, void (*d)(void *, json_t *), void *o) {
    (void)f; (void)id; (void)w; (void)d; (void)o; return false;
}
bool deeplink_open(struct app *a, const char *url) {
    (void)a;
    return url && !strncmp(url, "pear://", 7);
}
void open_menu(struct app *a, enum sheet s) { (void)a; (void)s; }
void move_choice(struct app *a, int by) { (void)a; (void)by; }
bool clipboard_copy(struct app *a, const char *s) { (void)a; (void)s; return true; }
void button(struct app *a, enum icon_id ic, const char *t, int op, int arg) {
    (void)a; (void)ic; (void)t; (void)op; (void)arg;
}
void option(struct app *a, enum icon_id ic, const char *t, const char *d, int op, int arg) {
    (void)a; (void)ic; (void)t; (void)d; (void)op; (void)arg;
}
