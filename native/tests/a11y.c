// SPDX-License-Identifier: GPL-3.0-only
// Offline AT-SPI2 accessibility bridge unit test (no live AT-SPI daemon required).
#include "a11y.h"
#include "app.h"
#include "controls.h"
#include "lyrics.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static enum action last_action;
static double last_value;
static int selected_row = -1;
static int hearted;
static const char *fake_lyric = "Midnight rain on Tokyo neon";

void player_action(struct app *a, enum action act, double val) {
    last_action = act;
    last_value = val;
    if (act == VOLUME) a->volume = val;
    if (act == SEEK) a->position = val * a->duration;
    if (act == PLAY) a->playing = !a->playing;
    if (act == SHUFFLE) a->shuffle = !a->shuffle;
}

void player_select(struct app *a, int row) {
    (void)a;
    selected_row = row;
}

void heart(struct app *a, const struct song *s) {
    (void)a;
    (void)s;
    hearted++;
}

int lyrics_current(const struct app *a) { return a && a->have_song ? 0 : -1; }
const char *lyrics_text(const struct app *a, int index) {
    (void)a;
    return index == 0 ? fake_lyric : "";
}

#ifdef PEAR_DBUS
static DBusMessage *call_method(struct app *a, const char *path, const char *iface, const char *member) {
    DBusMessage *msg = dbus_message_new_method_call("org.pear.test", path, iface, member);
    assert(msg);
    dbus_message_set_serial(msg, 1);
    DBusMessage *reply = a11y_handle_message(a, ":1.42", "org.a11y.atspi.Registry",
                                             "/org/a11y/atspi/accessible/root", msg);
    dbus_message_unref(msg);
    assert(reply);
    return reply;
}

static void check_prop_str(struct app *a, enum a11y_node node, const char *iface, const char *prop,
                           const char *expected) {
    DBusMessage *msg = dbus_message_new_method_call("org.pear.test", a11y_node_path(node),
                                                    "org.freedesktop.DBus.Properties", "Get");
    assert(msg);
    dbus_message_set_serial(msg, 2);
    assert(dbus_message_append_args(msg, DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING, &prop,
                                    DBUS_TYPE_INVALID));
    DBusMessage *reply = a11y_handle_message(a, ":1.42", "org.a11y.atspi.Registry",
                                             "/org/a11y/atspi/accessible/root", msg);
    dbus_message_unref(msg);
    assert(reply && dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    DBusMessageIter it, sub;
    assert(dbus_message_iter_init(reply, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_VARIANT);
    dbus_message_iter_recurse(&it, &sub);
    assert(dbus_message_iter_get_arg_type(&sub) == DBUS_TYPE_STRING);
    const char *got = NULL;
    dbus_message_iter_get_basic(&sub, &got);
    assert(got && !strcmp(got, expected));
    dbus_message_unref(reply);
}

static void check_set_value(struct app *a, enum a11y_node node, double val) {
    DBusMessage *msg = dbus_message_new_method_call("org.pear.test", a11y_node_path(node),
                                                    "org.freedesktop.DBus.Properties", "Set");
    assert(msg);
    dbus_message_set_serial(msg, 3);
    const char *iface = "org.a11y.atspi.Value", *prop = "CurrentValue";
    DBusMessageIter it, var;
    dbus_message_iter_init_append(msg, &it);
    assert(dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface));
    assert(dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &prop));
    assert(dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "d", &var));
    assert(dbus_message_iter_append_basic(&var, DBUS_TYPE_DOUBLE, &val));
    assert(dbus_message_iter_close_container(&it, &var));
    DBusMessage *reply = a11y_handle_message(a, ":1.42", "org.a11y.atspi.Registry",
                                             "/org/a11y/atspi/accessible/root", msg);
    dbus_message_unref(msg);
    assert(reply && dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN);
    dbus_message_unref(reply);
}
#endif

int main(void) {
    struct app a = {0};
    assert(lists_init(&a));
    struct controls c = {0};
    a.controls = &c;
    a.width = 1280;
    a.height = 800;
    a.focused = true;
    a.have_song = true;
    a.playing = true;
    a.shuffle = true;
    a.repeat = REPEAT_ONE;
    a.duration = 200.0;
    a.position = 50.0;
    a.volume = 0.75;
    COPY(a.current.id, "123456");
    COPY(a.current.name, "Sakura");
    COPY(a.current.artist, "Ryuichi");
    COPY(a.query, "ambient");
    a.page = TOP;
    a.tabs[TOP].n = 2;
    a.tabs[TOP].selected = 1;
    COPY(a.tabs[TOP].songs[1].name, "Haru");
    COPY(a.tabs[TOP].songs[1].artist, "YMO");

    // 1. Path lookup & hierarchy invariants.
    for (int i = 0; i < A11Y_NODE_COUNT; i++) {
        const char *p = a11y_node_path((enum a11y_node)i);
        assert(a11y_node_from_path(p) == i);
    }
    assert(a11y_node_from_path("/invalid") == -1);
    assert(a11y_node_parent(A11Y_ROOT) == -1);
    assert(a11y_node_child_count(A11Y_ROOT) == 1);
    assert(a11y_node_child_at(A11Y_ROOT, 0) == A11Y_WINDOW);
    assert(a11y_node_parent(A11Y_WINDOW) == A11Y_ROOT);
    assert(a11y_node_child_count(A11Y_WINDOW) == 12);
    assert(a11y_node_role(A11Y_ROOT) == ATSPI_ROLE_APPLICATION);
    assert(a11y_node_role(A11Y_SEEK) == ATSPI_ROLE_SLIDER);
    assert(!strcmp(a11y_node_role_name(A11Y_PLAY_PAUSE), "push button"));

    // 2. Dynamic names, text, states.
    char buf[256];
    a11y_node_name(&a, A11Y_NOW_PLAYING, buf, sizeof buf);
    assert(!strcmp(buf, "Sakura — Ryuichi (Playing)"));
    a11y_node_name(&a, A11Y_PLAY_PAUSE, buf, sizeof buf);
    assert(!strcmp(buf, "Pause"));
    a11y_node_name(&a, A11Y_LYRIC, buf, sizeof buf);
    assert(!strcmp(buf, fake_lyric));
    a11y_node_name(&a, A11Y_FOCUSED_ITEM, buf, sizeof buf);
    assert(!strcmp(buf, "Haru — YMO"));
    a11y_node_text(&a, A11Y_SEARCH, buf, sizeof buf);
    assert(!strcmp(buf, "ambient"));

    uint32_t st[2];
    a11y_node_states(&a, A11Y_SHUFFLE, st);
    assert(st[0] & (1u << ATSPI_STATE_CHECKED));
    a11y_node_states(&a, A11Y_FOCUSED_ITEM, st);
    assert(st[0] & (1u << ATSPI_STATE_FOCUSED));
    a.typing = true;
    a11y_node_states(&a, A11Y_SEARCH, st);
    assert((st[0] & (1u << ATSPI_STATE_FOCUSED)) && (st[0] & (1u << ATSPI_STATE_EDITABLE)));
    a.typing = false;

    // 3. Values & actions.
    double cur = 0, lo = 0, hi = 0, step = 0;
    assert(a11y_node_value(&a, A11Y_SEEK, &cur, &lo, &hi, &step));
    assert(fabs(cur - 50.0) < 1e-6 && fabs(hi - 200.0) < 1e-6);
    assert(a11y_node_value(&a, A11Y_VOLUME, &cur, &lo, &hi, &step));
    assert(fabs(cur - 75.0) < 1e-6 && fabs(hi - 100.0) < 1e-6);
    assert(a11y_node_set_value(&a, A11Y_VOLUME, 40.0));
    assert(last_action == VOLUME && fabs(a.volume - 0.4) < 1e-6);
    assert(a11y_node_set_value(&a, A11Y_SEEK, 100.0));
    assert(last_action == SEEK && fabs(a.position - 100.0) < 1e-6);
    assert(a11y_node_do_action(&a, A11Y_FAVORITE, 0) && hearted == 1);
    assert(a11y_node_do_action(&a, A11Y_FOCUSED_ITEM, 0) && selected_row == 1);
    assert(!a11y_node_do_action(&a, A11Y_PLAY_PAUSE, 1));

#ifdef PEAR_DBUS
    // 4. Full D-Bus AT-SPI2 wire protocol tests via a11y_handle_message().
    check_prop_str(&a, A11Y_ROOT, "org.a11y.atspi.Application", "ToolkitName", "Pear Native");
    check_prop_str(&a, A11Y_NOW_PLAYING, "org.a11y.atspi.Accessible", "Name", "Sakura — Ryuichi (Playing)");
    check_prop_str(&a, A11Y_REPEAT, "org.a11y.atspi.Accessible", "Name", "Repeat one");

    // Introspect & GetRole.
    DBusMessage *r = call_method(&a, a11y_node_path(A11Y_ROOT), "org.freedesktop.DBus.Introspectable",
                                 "Introspect");
    const char *xml = NULL;
    assert(dbus_message_get_args(r, NULL, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID) &&
           strstr(xml, "org.a11y.atspi.Accessible") && strstr(xml, "org.a11y.atspi.Value"));
    dbus_message_unref(r);

    r = call_method(&a, a11y_node_path(A11Y_SEEK), "org.a11y.atspi.Accessible", "GetRole");
    dbus_uint32_t role = 0;
    assert(dbus_message_get_args(r, NULL, DBUS_TYPE_UINT32, &role, DBUS_TYPE_INVALID) &&
           role == ATSPI_ROLE_SLIDER);
    dbus_message_unref(r);

    // Component.GetExtents + GrabFocus.
    r = call_method(&a, a11y_node_path(A11Y_SEARCH), "org.a11y.atspi.Component", "GrabFocus");
    dbus_bool_t grabbed = FALSE;
    assert(dbus_message_get_args(r, NULL, DBUS_TYPE_BOOLEAN, &grabbed, DBUS_TYPE_INVALID) && grabbed &&
           a.typing);
    dbus_message_unref(r);

    // Text.GetText with slicing.
    DBusMessage *tmsg = dbus_message_new_method_call("org.pear.test", a11y_node_path(A11Y_SEARCH),
                                                     "org.a11y.atspi.Text", "GetText");
    dbus_message_set_serial(tmsg, 4);
    dbus_int32_t s = 0, e = 3;
    assert(dbus_message_append_args(tmsg, DBUS_TYPE_INT32, &s, DBUS_TYPE_INT32, &e, DBUS_TYPE_INVALID));
    r = a11y_handle_message(&a, ":1.42", "org.a11y.atspi.Registry", "/org/a11y/atspi/accessible/root", tmsg);
    dbus_message_unref(tmsg);
    const char *slice = NULL;
    assert(dbus_message_get_args(r, NULL, DBUS_TYPE_STRING, &slice, DBUS_TYPE_INVALID) && !strcmp(slice, "amb"));
    dbus_message_unref(r);

    // Action.DoAction via D-Bus.
    DBusMessage *amsg = dbus_message_new_method_call("org.pear.test", a11y_node_path(A11Y_PLAY_PAUSE),
                                                     "org.a11y.atspi.Action", "DoAction");
    dbus_message_set_serial(amsg, 5);
    dbus_int32_t idx = 0;
    assert(dbus_message_append_args(amsg, DBUS_TYPE_INT32, &idx, DBUS_TYPE_INVALID));
    r = a11y_handle_message(&a, ":1.42", "org.a11y.atspi.Registry", "/org/a11y/atspi/accessible/root", amsg);
    dbus_message_unref(amsg);
    dbus_bool_t did = FALSE;
    assert(dbus_message_get_args(r, NULL, DBUS_TYPE_BOOLEAN, &did, DBUS_TYPE_INVALID) && did && !a.playing);
    dbus_message_unref(r);

    // Value.CurrentValue Set via D-Bus.
    check_set_value(&a, A11Y_VOLUME, 60.0);
    assert(fabs(a.volume - 0.6) < 1e-6);

    // Unknown object returns D-Bus error cleanly.
    r = call_method(&a, "/org/a11y/atspi/accessible/nonexistent", "org.a11y.atspi.Accessible", "GetRole");
    assert(dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_ERROR);
    dbus_message_unref(r);
#endif

    puts("AT-SPI2 accessibility hierarchy, states, Text/Value/Action/Component D-Bus bridge passed.");
    return 0;
}
