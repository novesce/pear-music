// SPDX-License-Identifier: GPL-3.0-only
// Lightweight AT-SPI2 D-Bus accessibility bridge using libdbus-1 on io_uring.
// Discovers org.a11y.Bus on the session bus, connects to the AT-SPI2 bus when
// screen reader / accessibility is enabled (or opted in via Preferences / PEAR_A11Y=1),
// registers the application root on org.a11y.atspi.Registry, exposes Accessible,
// Component, Action, Text, and Value interfaces for Pear's key landmarks, and emits
// Object:StateChanged:focused & Object:PropertyChange:accessible-name signals.
#include "a11y.h"
#include "app.h"
#include "controls.h"
#include "lyrics.h"
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

static const char *const node_paths[A11Y_NODE_COUNT] = {
    [A11Y_ROOT] = "/org/a11y/atspi/accessible/root",
    [A11Y_WINDOW] = "/org/a11y/atspi/accessible/window",
    [A11Y_NOW_PLAYING] = "/org/a11y/atspi/accessible/now_playing",
    [A11Y_PLAY_PAUSE] = "/org/a11y/atspi/accessible/play_pause",
    [A11Y_PREV] = "/org/a11y/atspi/accessible/prev",
    [A11Y_NEXT] = "/org/a11y/atspi/accessible/next",
    [A11Y_SHUFFLE] = "/org/a11y/atspi/accessible/shuffle",
    [A11Y_REPEAT] = "/org/a11y/atspi/accessible/repeat",
    [A11Y_FAVORITE] = "/org/a11y/atspi/accessible/favorite",
    [A11Y_SEEK] = "/org/a11y/atspi/accessible/seek",
    [A11Y_VOLUME] = "/org/a11y/atspi/accessible/volume",
    [A11Y_SEARCH] = "/org/a11y/atspi/accessible/search",
    [A11Y_LYRIC] = "/org/a11y/atspi/accessible/lyric",
    [A11Y_FOCUSED_ITEM] = "/org/a11y/atspi/accessible/focused_item",
};

static const enum a11y_node window_children[] = {
    A11Y_NOW_PLAYING, A11Y_PLAY_PAUSE, A11Y_PREV,   A11Y_NEXT,   A11Y_SHUFFLE,      A11Y_REPEAT,
    A11Y_FAVORITE,    A11Y_SEEK,       A11Y_VOLUME, A11Y_SEARCH, A11Y_LYRIC,        A11Y_FOCUSED_ITEM,
};

const char *a11y_node_path(enum a11y_node node) {
    if ((unsigned)node >= A11Y_NODE_COUNT) return "/org/a11y/atspi/null";
    return node_paths[node];
}

int a11y_node_from_path(const char *path) {
    if (!path) return -1;
    for (int i = 0; i < A11Y_NODE_COUNT; i++)
        if (!strcmp(path, node_paths[i])) return i;
    return -1;
}

uint32_t a11y_node_role(enum a11y_node node) {
    switch (node) {
    case A11Y_ROOT: return ATSPI_ROLE_APPLICATION;
    case A11Y_WINDOW: return ATSPI_ROLE_FRAME;
    case A11Y_NOW_PLAYING:
    case A11Y_LYRIC: return ATSPI_ROLE_LABEL;
    case A11Y_PLAY_PAUSE:
    case A11Y_PREV:
    case A11Y_NEXT:
    case A11Y_REPEAT: return ATSPI_ROLE_PUSH_BUTTON;
    case A11Y_SHUFFLE:
    case A11Y_FAVORITE: return ATSPI_ROLE_TOGGLE_BUTTON;
    case A11Y_SEEK:
    case A11Y_VOLUME: return ATSPI_ROLE_SLIDER;
    case A11Y_SEARCH: return ATSPI_ROLE_TEXT;
    case A11Y_FOCUSED_ITEM: return ATSPI_ROLE_LIST_ITEM;
    default: return 0;
    }
}

const char *a11y_node_role_name(enum a11y_node node) {
    switch (node) {
    case A11Y_ROOT: return "application";
    case A11Y_WINDOW: return "frame";
    case A11Y_NOW_PLAYING:
    case A11Y_LYRIC: return "label";
    case A11Y_PLAY_PAUSE:
    case A11Y_PREV:
    case A11Y_NEXT:
    case A11Y_REPEAT: return "push button";
    case A11Y_SHUFFLE:
    case A11Y_FAVORITE: return "toggle button";
    case A11Y_SEEK:
    case A11Y_VOLUME: return "slider";
    case A11Y_SEARCH: return "text";
    case A11Y_FOCUSED_ITEM: return "list item";
    default: return "unknown";
    }
}

int a11y_node_child_count(enum a11y_node node) {
    if (node == A11Y_ROOT) return 1;
    if (node == A11Y_WINDOW) return (int)LEN(window_children);
    return 0;
}

int a11y_node_child_at(enum a11y_node node, int index) {
    if (node == A11Y_ROOT && index == 0) return A11Y_WINDOW;
    if (node == A11Y_WINDOW && index >= 0 && index < (int)LEN(window_children))
        return window_children[index];
    return -1;
}

int a11y_node_parent(enum a11y_node node) {
    if (node == A11Y_ROOT) return -1;
    if (node == A11Y_WINDOW) return A11Y_ROOT;
    if ((unsigned)node < A11Y_NODE_COUNT) return A11Y_WINDOW;
    return -1;
}

static bool has_action_iface(enum a11y_node node) {
    switch (node) {
    case A11Y_PLAY_PAUSE:
    case A11Y_PREV:
    case A11Y_NEXT:
    case A11Y_SHUFFLE:
    case A11Y_REPEAT:
    case A11Y_FAVORITE:
    case A11Y_FOCUSED_ITEM:
        return true;
    default:
        return false;
    }
}

static bool has_text_iface(enum a11y_node node) {
    return node == A11Y_NOW_PLAYING || node == A11Y_SEARCH || node == A11Y_LYRIC ||
           node == A11Y_FOCUSED_ITEM;
}

static bool has_value_iface(enum a11y_node node) {
    return node == A11Y_SEEK || node == A11Y_VOLUME;
}

void a11y_node_name(const struct app *a, enum a11y_node node, char *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0;
    switch (node) {
    case A11Y_ROOT:
    case A11Y_WINDOW:
        copy_text(out, cap, "Pear Music");
        break;
    case A11Y_NOW_PLAYING:
        if (a && a->have_song && a->current.name[0]) {
            if (a->current.artist[0])
                snprintf(out, cap, "%s — %s (%s)", a->current.name, a->current.artist,
                         a->playing ? "Playing" : "Paused");
            else
                snprintf(out, cap, "%s (%s)", a->current.name, a->playing ? "Playing" : "Paused");
        } else {
            copy_text(out, cap, "Not playing");
        }
        break;
    case A11Y_PLAY_PAUSE:
        copy_text(out, cap, (a && a->playing) ? "Pause" : "Play");
        break;
    case A11Y_PREV:
        copy_text(out, cap, "Previous track");
        break;
    case A11Y_NEXT:
        copy_text(out, cap, "Next track");
        break;
    case A11Y_SHUFFLE:
        copy_text(out, cap, (a && a->shuffle) ? "Shuffle on" : "Shuffle off");
        break;
    case A11Y_REPEAT:
        if (!a || a->repeat == REPEAT_OFF) copy_text(out, cap, "Repeat off");
        else if (a->repeat == REPEAT_ALL) copy_text(out, cap, "Repeat all");
        else copy_text(out, cap, "Repeat one");
        break;
    case A11Y_FAVORITE: {
        bool fav = a && a->have_song && (a->current.favorite || apple_favorite(a, a->current.id));
        copy_text(out, cap, fav ? "Remove from Favorites" : "Add to Favorites");
        break;
    }
    case A11Y_SEEK:
        copy_text(out, cap, "Playback position");
        break;
    case A11Y_VOLUME:
        copy_text(out, cap, "Volume");
        break;
    case A11Y_SEARCH:
        copy_text(out, cap, "Search Apple Music and library");
        break;
    case A11Y_LYRIC: {
        int idx = a ? lyrics_current(a) : -1;
        const char *line = (a && idx >= 0) ? lyrics_text(a, idx) : "";
        copy_text(out, cap, (line && *line) ? line : "No active lyric");
        break;
    }
    case A11Y_FOCUSED_ITEM:
        if (a && a->page < PAGES) {
            const struct list *l = &a->tabs[a->page];
            if (l->n > 0 && l->selected >= 0 && l->selected < l->n) {
                const struct song *s = &l->songs[l->selected];
                if (s->artist[0])
                    snprintf(out, cap, "%s — %s", s->name, s->artist);
                else
                    copy_text(out, cap, s->name);
                break;
            }
        }
        copy_text(out, cap, "No track selected");
        break;
    default:
        break;
    }
}

void a11y_node_text(const struct app *a, enum a11y_node node, char *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0;
    if (node == A11Y_SEARCH) {
        copy_text(out, cap, a ? a->query : "");
        return;
    }
    a11y_node_name(a, node, out, cap);
}

static inline void set_bit(uint32_t bits[2], unsigned state) {
    if (state < 32) bits[0] |= 1u << state;
    else if (state < 64) bits[1] |= 1u << (state - 32);
}

void a11y_node_states(const struct app *a, enum a11y_node node, uint32_t out[2]) {
    out[0] = out[1] = 0;
    set_bit(out, ATSPI_STATE_ENABLED);
    set_bit(out, ATSPI_STATE_SENSITIVE);
    set_bit(out, ATSPI_STATE_VISIBLE);
    set_bit(out, ATSPI_STATE_SHOWING);
    if (node == A11Y_WINDOW && a && a->focused) set_bit(out, ATSPI_STATE_ACTIVE);
    if (node == A11Y_SEARCH) {
        set_bit(out, ATSPI_STATE_FOCUSABLE);
        set_bit(out, ATSPI_STATE_EDITABLE);
        if (a && a->typing) set_bit(out, ATSPI_STATE_FOCUSED);
    } else if (node == A11Y_FOCUSED_ITEM) {
        set_bit(out, ATSPI_STATE_FOCUSABLE);
        set_bit(out, ATSPI_STATE_SELECTED);
        if (a && a->focused && !a->typing && (!a->controls || a->controls->sheet == HIDDEN))
            set_bit(out, ATSPI_STATE_FOCUSED);
    } else if (node == A11Y_SHUFFLE) {
        set_bit(out, ATSPI_STATE_FOCUSABLE);
        if (a && a->shuffle) set_bit(out, ATSPI_STATE_CHECKED);
    } else if (node == A11Y_FAVORITE) {
        set_bit(out, ATSPI_STATE_FOCUSABLE);
        if (a && a->have_song && (a->current.favorite || apple_favorite(a, a->current.id)))
            set_bit(out, ATSPI_STATE_CHECKED);
    } else if (node != A11Y_ROOT && node != A11Y_WINDOW && node != A11Y_NOW_PLAYING && node != A11Y_LYRIC) {
        set_bit(out, ATSPI_STATE_FOCUSABLE);
    }
}

bool a11y_node_value(const struct app *a, enum a11y_node node, double *cur, double *lo, double *hi,
                     double *step) {
    if (node == A11Y_SEEK) {
        double dur = (a && a->duration > 0.0) ? a->duration : 0.0;
        double pos = (a && a->position > 0.0) ? a->position : 0.0;
        if (pos > dur && dur > 0.0) pos = dur;
        if (cur) *cur = pos;
        if (lo) *lo = 0.0;
        if (hi) *hi = dur;
        if (step) *step = 5.0;
        return true;
    }
    if (node == A11Y_VOLUME) {
        double vol = a ? a->volume * 100.0 : 0.0;
        if (vol < 0.0) vol = 0.0;
        if (vol > 100.0) vol = 100.0;
        if (cur) *cur = vol;
        if (lo) *lo = 0.0;
        if (hi) *hi = 100.0;
        if (step) *step = 5.0;
        return true;
    }
    return false;
}

bool a11y_node_set_value(struct app *a, enum a11y_node node, double val) {
    if (!a || !isfinite(val)) return false;
    if (node == A11Y_SEEK) {
        if (a->duration <= 0.0) return false;
        double frac = val / a->duration;
        if (frac < 0.0) frac = 0.0;
        if (frac > 1.0) frac = 1.0;
        player_action(a, SEEK, frac);
        a->dirty = true;
        return true;
    }
    if (node == A11Y_VOLUME) {
        double vol = val / 100.0;
        if (vol < 0.0) vol = 0.0;
        if (vol > 1.0) vol = 1.0;
        player_action(a, VOLUME, vol);
        a->dirty = true;
        return true;
    }
    return false;
}

bool a11y_node_do_action(struct app *a, enum a11y_node node, int index) {
    if (!a || index != 0) return false;
    switch (node) {
    case A11Y_PLAY_PAUSE:
        player_action(a, PLAY, 0);
        return true;
    case A11Y_PREV:
        player_action(a, PREV, 0);
        return true;
    case A11Y_NEXT:
        player_action(a, NEXT, 0);
        return true;
    case A11Y_SHUFFLE:
        player_action(a, SHUFFLE, 0);
        return true;
    case A11Y_REPEAT:
        player_action(a, REPEAT, 0);
        return true;
    case A11Y_FAVORITE:
        if (!a->have_song) return false;
        heart(a, &a->current);
        return true;
    case A11Y_FOCUSED_ITEM:
        if (a->page < PAGES && a->tabs[a->page].n > 0) {
            player_select(a, a->tabs[a->page].selected);
            return true;
        }
        return false;
    default:
        return false;
    }
}

#ifdef PEAR_DBUS

#define A11Y_BUS_SVC "org.a11y.Bus"
#define A11Y_BUS_PATH "/org/a11y/bus"
#define A11Y_STATUS_IFACE "org.a11y.Status"
#define ATSPI_REGISTRY_SVC "org.a11y.atspi.Registry"
#define ATSPI_REGISTRY_PATH "/org/a11y/atspi/registry"
#define ATSPI_SOCKET_IFACE "org.a11y.atspi.Socket"
#define ATSPI_ACCESSIBLE "org.a11y.atspi.Accessible"
#define ATSPI_APPLICATION "org.a11y.atspi.Application"
#define ATSPI_COMPONENT "org.a11y.atspi.Component"
#define ATSPI_ACTION "org.a11y.atspi.Action"
#define ATSPI_TEXT "org.a11y.atspi.Text"
#define ATSPI_VALUE "org.a11y.atspi.Value"
#define ATSPI_EVENT_OBJ "org.a11y.atspi.Event.Object"
#define PROPS_IFACE "org.freedesktop.DBus.Properties"
#define INTRO_IFACE "org.freedesktop.DBus.Introspectable"

enum { SESSION_WATCHES = 8, ATSPI_WATCHES = 8 };

struct ax_watch {
    DBusWatch *watch;
    bool armed;
};

struct a11y {
    struct app *a;
    DBusConnection *session;
    DBusConnection *atspi;
    struct ax_watch s_watches[SESSION_WATCHES];
    struct ax_watch a_watches[ATSPI_WATCHES];
    dbus_uint32_t s_hello, s_enabled_req, s_sr_req, s_addr_req;
    dbus_uint32_t a_hello, a_embed_req;
    bool s_ready, s_failed, status_enabled, sr_enabled, addr_pending;
    bool a_ready, a_registered, a_failed;
    char unique[64], desktop_bus[64], desktop_path[128];

    // Last published state for signal diffing.
    enum a11y_node last_focused;
    char last_now[320], last_lyric[256], last_item[320];
    bool last_playing;
};

static bool app_str(DBusMessageIter *it, const char *s) {
    if (!s || !dbus_validate_utf8(s, NULL)) s = "";
    return dbus_message_iter_append_basic(it, DBUS_TYPE_STRING, &s);
}

static bool app_ref(DBusMessageIter *it, const char *bus, const char *path) {
    DBusMessageIter st;
    const char *b = bus ? bus : "";
    const char *p = (path && path[0] == '/') ? path : "/org/a11y/atspi/null";
    return dbus_message_iter_open_container(it, DBUS_TYPE_STRUCT, NULL, &st) &&
           app_str(&st, b) &&
           dbus_message_iter_append_basic(&st, DBUS_TYPE_OBJECT_PATH, &p) &&
           dbus_message_iter_close_container(it, &st);
}

static size_t utf8_char_count(const char *s) {
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)s; p && *p; p++)
        if ((*p & 0xc0u) != 0x80u) n++;
    return n;
}

static void utf8_slice(const char *src, int start, int end, char *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0;
    if (!src) return;
    int total = (int)utf8_char_count(src);
    if (start < 0) start = 0;
    if (end < 0 || end > total) end = total;
    if (start >= end) return;
    const unsigned char *p = (const unsigned char *)src;
    int idx = 0;
    const unsigned char *b0 = NULL, *b1 = NULL;
    while (*p) {
        if (idx == start && !b0) b0 = p;
        if (idx == end) { b1 = p; break; }
        p++;
        while ((*p & 0xc0u) == 0x80u) p++;
        idx++;
    }
    if (!b0) return;
    if (!b1) b1 = p;
    size_t bytes = (size_t)(b1 - b0);
    if (bytes >= cap) bytes = cap - 1;
    memcpy(out, b0, bytes);
    out[bytes] = 0;
}

static void node_extents(const struct app *a, enum a11y_node node, int out[4]) {
    int w = (a && a->width) ? (int)a->width : 1024;
    int h = (a && a->height) ? (int)a->height : 720;
    out[0] = 0; out[1] = 0; out[2] = w; out[3] = h;
    if (node == A11Y_ROOT || node == A11Y_WINDOW) return;
    if (node == A11Y_SEARCH) { out[0] = 240; out[1] = 16; out[2] = 320; out[3] = 36; return; }
    if (node == A11Y_LYRIC) { out[0] = 240; out[1] = 80; out[2] = w - 280; out[3] = 64; return; }
    if (node == A11Y_FOCUSED_ITEM) { out[0] = 240; out[1] = 160; out[2] = w - 280; out[3] = 56; return; }
    // Player deck landmarks at bottom.
    out[1] = h > 100 ? h - 84 : 0;
    out[3] = 44;
    out[0] = 24 + ((int)node - A11Y_NOW_PLAYING) * 60;
    out[2] = (node == A11Y_SEEK) ? 240 : (node == A11Y_VOLUME) ? 100 : 44;
}

static bool append_interfaces(enum a11y_node node, DBusMessageIter *it) {
    DBusMessageIter arr;
    if (!dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "s", &arr)) return false;
    bool ok = app_str(&arr, ATSPI_ACCESSIBLE) && app_str(&arr, ATSPI_COMPONENT);
    if (ok && node == A11Y_ROOT) ok = app_str(&arr, ATSPI_APPLICATION);
    if (ok && has_action_iface(node)) ok = app_str(&arr, ATSPI_ACTION);
    if (ok && has_text_iface(node)) ok = app_str(&arr, ATSPI_TEXT);
    if (ok && has_value_iface(node)) ok = app_str(&arr, ATSPI_VALUE);
    return ok && dbus_message_iter_close_container(it, &arr);
}

static bool append_prop_variant(const struct app *a, enum a11y_node node, const char *bus,
                                const char *d_bus, const char *d_path, const char *iface,
                                const char *prop, DBusMessageIter *it) {
    DBusMessageIter v;
    char buf[384];
    if (!strcmp(iface, ATSPI_ACCESSIBLE)) {
        if (!strcmp(prop, "Name")) {
            a11y_node_name(a, node, buf, sizeof buf);
            return dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "s", &v) &&
                   app_str(&v, buf) && dbus_message_iter_close_container(it, &v);
        }
        if (!strcmp(prop, "Description")) {
            return dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "s", &v) &&
                   app_str(&v, a11y_node_role_name(node)) && dbus_message_iter_close_container(it, &v);
        }
        if (!strcmp(prop, "Locale")) {
            return dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "s", &v) &&
                   app_str(&v, "en_US") && dbus_message_iter_close_container(it, &v);
        }
        if (!strcmp(prop, "ChildCount")) {
            dbus_int32_t cc = a11y_node_child_count(node);
            return dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "i", &v) &&
                   dbus_message_iter_append_basic(&v, DBUS_TYPE_INT32, &cc) &&
                   dbus_message_iter_close_container(it, &v);
        }
        if (!strcmp(prop, "Parent")) {
            int par = a11y_node_parent(node);
            const char *pb = par < 0 ? (d_bus && *d_bus ? d_bus : ATSPI_REGISTRY_SVC) : bus;
            const char *pp = par < 0 ? (d_path && *d_path ? d_path : "/org/a11y/atspi/accessible/root")
                                     : a11y_node_path((enum a11y_node)par);
            return dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "(so)", &v) &&
                   app_ref(&v, pb, pp) && dbus_message_iter_close_container(it, &v);
        }
    } else if (!strcmp(iface, ATSPI_APPLICATION) && node == A11Y_ROOT) {
        if (!strcmp(prop, "ToolkitName"))
            return dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "s", &v) &&
                   app_str(&v, "Pear Native") && dbus_message_iter_close_container(it, &v);
        if (!strcmp(prop, "Version"))
            return dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "s", &v) &&
                   app_str(&v, "1.0") && dbus_message_iter_close_container(it, &v);
        if (!strcmp(prop, "AtspiVersion"))
            return dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "s", &v) &&
                   app_str(&v, "2.1") && dbus_message_iter_close_container(it, &v);
        if (!strcmp(prop, "Id")) {
            dbus_int32_t id = 1;
            return dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "i", &v) &&
                   dbus_message_iter_append_basic(&v, DBUS_TYPE_INT32, &id) &&
                   dbus_message_iter_close_container(it, &v);
        }
    } else if (!strcmp(iface, ATSPI_ACTION) && has_action_iface(node)) {
        if (!strcmp(prop, "NActions")) {
            dbus_int32_t n = 1;
            return dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "i", &v) &&
                   dbus_message_iter_append_basic(&v, DBUS_TYPE_INT32, &n) &&
                   dbus_message_iter_close_container(it, &v);
        }
    } else if (!strcmp(iface, ATSPI_TEXT) && has_text_iface(node)) {
        a11y_node_text(a, node, buf, sizeof buf);
        dbus_int32_t n = (dbus_int32_t)utf8_char_count(buf);
        if (!strcmp(prop, "CharacterCount") || !strcmp(prop, "CaretOffset")) {
            return dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "i", &v) &&
                   dbus_message_iter_append_basic(&v, DBUS_TYPE_INT32, &n) &&
                   dbus_message_iter_close_container(it, &v);
        }
    } else if (!strcmp(iface, ATSPI_VALUE) && has_value_iface(node)) {
        double cur = 0, lo = 0, hi = 0, step = 1;
        a11y_node_value(a, node, &cur, &lo, &hi, &step);
        double val = 0;
        if (!strcmp(prop, "CurrentValue")) val = cur;
        else if (!strcmp(prop, "MinimumValue")) val = lo;
        else if (!strcmp(prop, "MaximumValue")) val = hi;
        else if (!strcmp(prop, "MinimumIncrement")) val = step;
        else return false;
        return dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "d", &v) &&
               dbus_message_iter_append_basic(&v, DBUS_TYPE_DOUBLE, &val) &&
               dbus_message_iter_close_container(it, &v);
    }
    return false;
}

static const char intro_xml[] =
    "<node>"
    "<interface name='" INTRO_IFACE "'><method name='Introspect'><arg type='s' direction='out'/></method></interface>"
    "<interface name='" PROPS_IFACE "'>"
    "<method name='Get'><arg type='s'/><arg type='s'/><arg type='v' direction='out'/></method>"
    "<method name='Set'><arg type='s'/><arg type='s'/><arg type='v'/></method>"
    "<method name='GetAll'><arg type='s'/><arg type='a{sv}' direction='out'/></method></interface>"
    "<interface name='" ATSPI_ACCESSIBLE "'>"
    "<property name='Name' type='s' access='read'/>"
    "<property name='Description' type='s' access='read'/>"
    "<property name='Parent' type='(so)' access='read'/>"
    "<property name='ChildCount' type='i' access='read'/>"
    "<method name='GetRole'><arg type='u' direction='out'/></method>"
    "<method name='GetRoleName'><arg type='s' direction='out'/></method>"
    "<method name='GetChildAtIndex'><arg type='i'/><arg type='(so)' direction='out'/></method>"
    "<method name='GetIndexInParent'><arg type='i' direction='out'/></method>"
    "<method name='GetState'><arg type='au' direction='out'/></method>"
    "<method name='GetInterfaces'><arg type='as' direction='out'/></method>"
    "<method name='GetApplication'><arg type='(so)' direction='out'/></method>"
    "</interface>"
    "<interface name='" ATSPI_COMPONENT "'>"
    "<method name='GetExtents'><arg type='u'/><arg type='(iiii)' direction='out'/></method>"
    "<method name='GetPosition'><arg type='u'/><arg type='i' direction='out'/><arg type='i' direction='out'/></method>"
    "<method name='GetSize'><arg type='i' direction='out'/><arg type='i' direction='out'/></method>"
    "<method name='Contains'><arg type='i'/><arg type='i'/><arg type='u'/><arg type='b' direction='out'/></method>"
    "<method name='GetLayer'><arg type='u' direction='out'/></method>"
    "<method name='GrabFocus'><arg type='b' direction='out'/></method>"
    "</interface>"
    "<interface name='" ATSPI_ACTION "'>"
    "<property name='NActions' type='i' access='read'/>"
    "<method name='GetName'><arg type='i'/><arg type='s' direction='out'/></method>"
    "<method name='GetDescription'><arg type='i'/><arg type='s' direction='out'/></method>"
    "<method name='GetKeyBinding'><arg type='i'/><arg type='s' direction='out'/></method>"
    "<method name='DoAction'><arg type='i'/><arg type='b' direction='out'/></method>"
    "</interface>"
    "<interface name='" ATSPI_TEXT "'>"
    "<property name='CharacterCount' type='i' access='read'/>"
    "<property name='CaretOffset' type='i' access='read'/>"
    "<method name='GetText'><arg type='i'/><arg type='i'/><arg type='s' direction='out'/></method>"
    "<method name='GetTextAtOffset'><arg type='i'/><arg type='u'/><arg type='s' direction='out'/><arg type='i' direction='out'/><arg type='i' direction='out'/></method>"
    "</interface>"
    "<interface name='" ATSPI_VALUE "'>"
    "<property name='MinimumValue' type='d' access='read'/>"
    "<property name='MaximumValue' type='d' access='read'/>"
    "<property name='MinimumIncrement' type='d' access='read'/>"
    "<property name='CurrentValue' type='d' access='readwrite'/>"
    "</interface></node>";

DBusMessage *a11y_handle_message(struct app *a, const char *bus_name, const char *desktop_bus,
                                 const char *desktop_path, DBusMessage *msg) {
    if (!msg || dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_METHOD_CALL) return NULL;
    int nid = a11y_node_from_path(dbus_message_get_path(msg));
    if (nid < 0) return dbus_message_new_error(msg, DBUS_ERROR_UNKNOWN_OBJECT, "Unknown AT-SPI node");
    enum a11y_node node = (enum a11y_node)nid;
    const char *bus = bus_name ? bus_name : "";

    DBusMessage *reply = dbus_message_new_method_return(msg);
    if (!reply) return NULL;
    DBusMessageIter it;
    dbus_message_iter_init_append(reply, &it);
    const char *err = NULL;

    if (dbus_message_is_method_call(msg, INTRO_IFACE, "Introspect")) {
        if (!app_str(&it, intro_xml)) err = DBUS_ERROR_NO_MEMORY;
    } else if (dbus_message_is_method_call(msg, PROPS_IFACE, "Get")) {
        const char *iface = NULL, *prop = NULL;
        if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING, &prop,
                                   DBUS_TYPE_INVALID))
            err = DBUS_ERROR_INVALID_ARGS;
        else if (!append_prop_variant(a, node, bus, desktop_bus, desktop_path, iface, prop, &it))
            err = DBUS_ERROR_UNKNOWN_PROPERTY;
    } else if (dbus_message_is_method_call(msg, PROPS_IFACE, "Set")) {
        DBusMessageIter args, var;
        const char *iface = NULL, *prop = NULL;
        if (dbus_message_iter_init(msg, &args) && dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&args, &iface);
            if (dbus_message_iter_next(&args) && dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_STRING) {
                dbus_message_iter_get_basic(&args, &prop);
                if (dbus_message_iter_next(&args) &&
                    dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_VARIANT &&
                    !strcmp(iface, ATSPI_VALUE) && !strcmp(prop, "CurrentValue")) {
                    dbus_message_iter_recurse(&args, &var);
                    if (dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_DOUBLE) {
                        double val = 0;
                        dbus_message_iter_get_basic(&var, &val);
                        if (!a11y_node_set_value(a, node, val)) err = DBUS_ERROR_INVALID_ARGS;
                    } else err = DBUS_ERROR_INVALID_ARGS;
                } else err = DBUS_ERROR_PROPERTY_READ_ONLY;
            } else err = DBUS_ERROR_INVALID_ARGS;
        } else err = DBUS_ERROR_INVALID_ARGS;
    } else if (dbus_message_is_method_call(msg, PROPS_IFACE, "GetAll")) {
        const char *iface = NULL;
        if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &iface, DBUS_TYPE_INVALID))
            err = DBUS_ERROR_INVALID_ARGS;
        else {
            DBusMessageIter dict;
            if (!dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict))
                err = DBUS_ERROR_NO_MEMORY;
            else {
                static const char *const acc_props[] = {"Name", "Description", "Parent", "ChildCount", "Locale"};
                static const char *const app_props[] = {"ToolkitName", "Version", "AtspiVersion", "Id"};
                static const char *const act_props[] = {"NActions"};
                static const char *const txt_props[] = {"CharacterCount", "CaretOffset"};
                static const char *const val_props[] = {"MinimumValue", "MaximumValue", "MinimumIncrement",
                                                        "CurrentValue"};
                const char *const *list = NULL;
                size_t count = 0;
                if (!strcmp(iface, ATSPI_ACCESSIBLE)) { list = acc_props; count = LEN(acc_props); }
                else if (!strcmp(iface, ATSPI_APPLICATION) && node == A11Y_ROOT) { list = app_props; count = LEN(app_props); }
                else if (!strcmp(iface, ATSPI_ACTION) && has_action_iface(node)) { list = act_props; count = LEN(act_props); }
                else if (!strcmp(iface, ATSPI_TEXT) && has_text_iface(node)) { list = txt_props; count = LEN(txt_props); }
                else if (!strcmp(iface, ATSPI_VALUE) && has_value_iface(node)) { list = val_props; count = LEN(val_props); }
                for (size_t i = 0; i < count && !err; i++) {
                    DBusMessageIter entry;
                    if (!dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry) ||
                        !app_str(&entry, list[i]) ||
                        !append_prop_variant(a, node, bus, desktop_bus, desktop_path, iface, list[i], &entry) ||
                        !dbus_message_iter_close_container(&dict, &entry))
                        err = DBUS_ERROR_NO_MEMORY;
                }
                if (!err && !dbus_message_iter_close_container(&it, &dict)) err = DBUS_ERROR_NO_MEMORY;
            }
        }
    } else if (dbus_message_is_method_call(msg, ATSPI_ACCESSIBLE, "GetRole")) {
        dbus_uint32_t role = a11y_node_role(node);
        dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &role);
    } else if (dbus_message_is_method_call(msg, ATSPI_ACCESSIBLE, "GetRoleName") ||
               dbus_message_is_method_call(msg, ATSPI_ACCESSIBLE, "GetLocalizedRoleName")) {
        app_str(&it, a11y_node_role_name(node));
    } else if (dbus_message_is_method_call(msg, ATSPI_ACCESSIBLE, "GetChildAtIndex")) {
        dbus_int32_t idx = -1;
        if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_INT32, &idx, DBUS_TYPE_INVALID))
            err = DBUS_ERROR_INVALID_ARGS;
        else {
            int child = a11y_node_child_at(node, idx);
            app_ref(&it, child >= 0 ? bus : "", child >= 0 ? a11y_node_path((enum a11y_node)child) : "/org/a11y/atspi/null");
        }
    } else if (dbus_message_is_method_call(msg, ATSPI_ACCESSIBLE, "GetIndexInParent")) {
        dbus_int32_t idx = -1;
        if (node == A11Y_WINDOW) idx = 0;
        else if (node > A11Y_WINDOW) {
            for (int i = 0; i < (int)LEN(window_children); i++)
                if (window_children[i] == node) { idx = i; break; }
        }
        dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &idx);
    } else if (dbus_message_is_method_call(msg, ATSPI_ACCESSIBLE, "GetState")) {
        uint32_t bits[2];
        a11y_node_states(a, node, bits);
        DBusMessageIter arr;
        dbus_uint32_t s0 = bits[0], s1 = bits[1];
        if (!dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "u", &arr) ||
            !dbus_message_iter_append_basic(&arr, DBUS_TYPE_UINT32, &s0) ||
            !dbus_message_iter_append_basic(&arr, DBUS_TYPE_UINT32, &s1) ||
            !dbus_message_iter_close_container(&it, &arr))
            err = DBUS_ERROR_NO_MEMORY;
    } else if (dbus_message_is_method_call(msg, ATSPI_ACCESSIBLE, "GetInterfaces")) {
        if (!append_interfaces(node, &it)) err = DBUS_ERROR_NO_MEMORY;
    } else if (dbus_message_is_method_call(msg, ATSPI_ACCESSIBLE, "GetAttributes")) {
        DBusMessageIter dict;
        if (!dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{ss}", &dict) ||
            !dbus_message_iter_close_container(&it, &dict))
            err = DBUS_ERROR_NO_MEMORY;
    } else if (dbus_message_is_method_call(msg, ATSPI_ACCESSIBLE, "GetApplication")) {
        app_ref(&it, bus, a11y_node_path(A11Y_ROOT));
    } else if (dbus_message_is_method_call(msg, ATSPI_COMPONENT, "GetExtents")) {
        int ext[4];
        node_extents(a, node, ext);
        DBusMessageIter st;
        dbus_int32_t x = ext[0], y = ext[1], w = ext[2], h = ext[3];
        if (!dbus_message_iter_open_container(&it, DBUS_TYPE_STRUCT, NULL, &st) ||
            !dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &x) ||
            !dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &y) ||
            !dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &w) ||
            !dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &h) ||
            !dbus_message_iter_close_container(&it, &st))
            err = DBUS_ERROR_NO_MEMORY;
    } else if (dbus_message_is_method_call(msg, ATSPI_COMPONENT, "GetPosition")) {
        int ext[4];
        node_extents(a, node, ext);
        dbus_int32_t x = ext[0], y = ext[1];
        dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &x);
        dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &y);
    } else if (dbus_message_is_method_call(msg, ATSPI_COMPONENT, "GetSize")) {
        int ext[4];
        node_extents(a, node, ext);
        dbus_int32_t w = ext[2], h = ext[3];
        dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &w);
        dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &h);
    } else if (dbus_message_is_method_call(msg, ATSPI_COMPONENT, "Contains")) {
        dbus_int32_t x = 0, y = 0;
        dbus_uint32_t ct = 0;
        if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_INT32, &x, DBUS_TYPE_INT32, &y,
                                   DBUS_TYPE_UINT32, &ct, DBUS_TYPE_INVALID))
            err = DBUS_ERROR_INVALID_ARGS;
        else {
            int ext[4];
            node_extents(a, node, ext);
            dbus_bool_t hit = (x >= ext[0] && x < ext[0] + ext[2] && y >= ext[1] && y < ext[1] + ext[3])
                                  ? TRUE
                                  : FALSE;
            dbus_message_iter_append_basic(&it, DBUS_TYPE_BOOLEAN, &hit);
        }
    } else if (dbus_message_is_method_call(msg, ATSPI_COMPONENT, "GetLayer")) {
        dbus_uint32_t layer = 3; // ATSPI_LAYER_WIDGET
        dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &layer);
    } else if (dbus_message_is_method_call(msg, ATSPI_COMPONENT, "GrabFocus")) {
        dbus_bool_t ok = FALSE;
        if (a && node == A11Y_SEARCH) {
            a->typing = true;
            a->dirty = true;
            ok = TRUE;
        }
        dbus_message_iter_append_basic(&it, DBUS_TYPE_BOOLEAN, &ok);
    } else if (has_action_iface(node) && dbus_message_is_method_call(msg, ATSPI_ACTION, "GetName")) {
        dbus_int32_t idx = -1;
        dbus_message_get_args(msg, NULL, DBUS_TYPE_INT32, &idx, DBUS_TYPE_INVALID);
        app_str(&it, idx == 0 ? (node == A11Y_FOCUSED_ITEM ? "activate" : "press") : "");
    } else if (has_action_iface(node) && dbus_message_is_method_call(msg, ATSPI_ACTION, "GetDescription")) {
        dbus_int32_t idx = -1;
        dbus_message_get_args(msg, NULL, DBUS_TYPE_INT32, &idx, DBUS_TYPE_INVALID);
        char name[128] = "";
        if (idx == 0) a11y_node_name(a, node, name, sizeof name);
        app_str(&it, name);
    } else if (has_action_iface(node) && dbus_message_is_method_call(msg, ATSPI_ACTION, "GetKeyBinding")) {
        app_str(&it, "");
    } else if (has_action_iface(node) && dbus_message_is_method_call(msg, ATSPI_ACTION, "GetActions")) {
        DBusMessageIter arr, st;
        char name[128] = "";
        a11y_node_name(a, node, name, sizeof name);
        if (!dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "(sss)", &arr) ||
            !dbus_message_iter_open_container(&arr, DBUS_TYPE_STRUCT, NULL, &st) ||
            !app_str(&st, node == A11Y_FOCUSED_ITEM ? "activate" : "press") ||
            !app_str(&st, name) || !app_str(&st, "") ||
            !dbus_message_iter_close_container(&arr, &st) ||
            !dbus_message_iter_close_container(&it, &arr))
            err = DBUS_ERROR_NO_MEMORY;
    } else if (has_action_iface(node) && dbus_message_is_method_call(msg, ATSPI_ACTION, "DoAction")) {
        dbus_int32_t idx = -1;
        if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_INT32, &idx, DBUS_TYPE_INVALID))
            err = DBUS_ERROR_INVALID_ARGS;
        else {
            dbus_bool_t ok = a11y_node_do_action(a, node, idx) ? TRUE : FALSE;
            dbus_message_iter_append_basic(&it, DBUS_TYPE_BOOLEAN, &ok);
        }
    } else if (has_text_iface(node) && dbus_message_is_method_call(msg, ATSPI_TEXT, "GetText")) {
        dbus_int32_t s = 0, e = -1;
        if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_INT32, &s, DBUS_TYPE_INT32, &e, DBUS_TYPE_INVALID))
            err = DBUS_ERROR_INVALID_ARGS;
        else {
            char full[384], slice[384];
            a11y_node_text(a, node, full, sizeof full);
            utf8_slice(full, s, e, slice, sizeof slice);
            app_str(&it, slice);
        }
    } else if (has_text_iface(node) &&
               (dbus_message_is_method_call(msg, ATSPI_TEXT, "GetTextAtOffset") ||
                dbus_message_is_method_call(msg, ATSPI_TEXT, "GetStringAtOffset"))) {
        char full[384];
        a11y_node_text(a, node, full, sizeof full);
        dbus_int32_t start = 0, end = (dbus_int32_t)utf8_char_count(full);
        app_str(&it, full);
        dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &start);
        dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &end);
    } else {
        err = DBUS_ERROR_UNKNOWN_METHOD;
    }

    if (err) {
        dbus_message_unref(reply);
        reply = dbus_message_new_error(msg, err, "AT-SPI2 error");
    }
    return reply;
}

static bool send_on(DBusConnection *bus, DBusMessage *msg, dbus_uint32_t *serial) {
    if (!bus || !msg) {
        if (msg) dbus_message_unref(msg);
        return false;
    }
    bool ok = dbus_connection_send(bus, msg, serial);
    dbus_message_unref(msg);
    return ok;
}

static void emit_object_event(struct a11y *ax, enum a11y_node node, const char *member,
                              const char *detail, int detail1, const char *val_str) {
    if (!ax || !ax->atspi || !ax->a_registered || ax->a_failed) return;
    DBusMessage *sig = dbus_message_new_signal(a11y_node_path(node), ATSPI_EVENT_OBJ, member);
    if (!sig) return;
    DBusMessageIter it, var, dict;
    dbus_int32_t d1 = detail1, d2 = 0;
    dbus_message_iter_init_append(sig, &it);
    bool ok = app_str(&it, detail) &&
              dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &d1) &&
              dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &d2) &&
              dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "s", &var) &&
              app_str(&var, val_str ? val_str : "") &&
              dbus_message_iter_close_container(&it, &var) &&
              dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict) &&
              dbus_message_iter_close_container(&it, &dict);
    if (ok) send_on(ax->atspi, sig, NULL);
    else dbus_message_unref(sig);
}

static bool watch_update_group(struct a11y *ax, struct ax_watch *arr, unsigned slot, uint64_t base) {
    struct ax_watch *w = arr + slot;
    uint64_t tag = base + slot;
    if (w->armed && !dbus_watch_get_enabled(w->watch)) {
        ring_unwatch(ax->a->ring, tag);
        w->armed = false;
    } else if (!w->armed && dbus_watch_get_enabled(w->watch)) {
        unsigned flags = dbus_watch_get_flags(w->watch), mask = 0;
        if (flags & DBUS_WATCH_READABLE) mask |= POLLIN;
        if (flags & DBUS_WATCH_WRITABLE) mask |= POLLOUT;
        w->armed = ring_watch(ax->a->ring, dbus_watch_get_unix_fd(w->watch), mask, tag, !(mask & POLLOUT));
        if (!w->armed) return false;
    }
    return true;
}

static dbus_bool_t s_watch_add(DBusWatch *w, void *d) {
    struct a11y *ax = d;
    for (unsigned i = 0; i < SESSION_WATCHES; i++)
        if (!ax->s_watches[i].watch) {
            ax->s_watches[i].watch = w;
            if (watch_update_group(ax, ax->s_watches, i, A11Y_START)) return TRUE;
            ax->s_watches[i].watch = NULL;
            break;
        }
    return FALSE;
}
static void s_watch_remove(DBusWatch *w, void *d) {
    struct a11y *ax = d;
    for (unsigned i = 0; i < SESSION_WATCHES; i++)
        if (ax->s_watches[i].watch == w) {
            if (ax->s_watches[i].armed) ring_unwatch(ax->a->ring, A11Y_START + i);
            ax->s_watches[i] = (struct ax_watch){0};
            return;
        }
}
static void s_watch_toggle(DBusWatch *w, void *d) {
    struct a11y *ax = d;
    for (unsigned i = 0; i < SESSION_WATCHES; i++)
        if (ax->s_watches[i].watch == w && !watch_update_group(ax, ax->s_watches, i, A11Y_START))
            ax->s_failed = true;
}

static dbus_bool_t a_watch_add(DBusWatch *w, void *d) {
    struct a11y *ax = d;
    for (unsigned i = 0; i < ATSPI_WATCHES; i++)
        if (!ax->a_watches[i].watch) {
            ax->a_watches[i].watch = w;
            if (watch_update_group(ax, ax->a_watches, i, A11Y_START + SESSION_WATCHES)) return TRUE;
            ax->a_watches[i].watch = NULL;
            break;
        }
    return FALSE;
}
static void a_watch_remove(DBusWatch *w, void *d) {
    struct a11y *ax = d;
    for (unsigned i = 0; i < ATSPI_WATCHES; i++)
        if (ax->a_watches[i].watch == w) {
            if (ax->a_watches[i].armed) ring_unwatch(ax->a->ring, A11Y_START + SESSION_WATCHES + i);
            ax->a_watches[i] = (struct ax_watch){0};
            return;
        }
}
static void a_watch_toggle(DBusWatch *w, void *d) {
    struct a11y *ax = d;
    for (unsigned i = 0; i < ATSPI_WATCHES; i++)
        if (ax->a_watches[i].watch == w &&
            !watch_update_group(ax, ax->a_watches, i, A11Y_START + SESSION_WATCHES))
            ax->a_failed = true;
}

static void detach_atspi(struct a11y *ax) {
    if (!ax->atspi) return;
    dbus_connection_set_watch_functions(ax->atspi, NULL, NULL, NULL, NULL, NULL);
    dbus_connection_close(ax->atspi);
    dbus_connection_unref(ax->atspi);
    ax->atspi = NULL;
    ax->a_ready = ax->a_registered = false;
}

static void connect_atspi_bus(struct a11y *ax, const char *address) {
    if (!ax || ax->atspi || !address || strncmp(address, "unix:", 5) || strchr(address, ';')) return;
    ax->a_failed = false;
    ax->atspi = dbus_connection_open_private(address, NULL);
    if (!ax->atspi) { ax->a_failed = true; return; }
    dbus_connection_set_exit_on_disconnect(ax->atspi, FALSE);
    dbus_connection_set_max_message_size(ax->atspi, 65536);
    if (!dbus_connection_set_watch_functions(ax->atspi, a_watch_add, a_watch_remove, a_watch_toggle, ax, NULL) ||
        !send_on(ax->atspi, dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS,
                                                         DBUS_INTERFACE_DBUS, "Hello"), &ax->a_hello)) {
        ax->a_failed = true;
        detach_atspi(ax);
    }
}

static bool wants_a11y(const struct a11y *ax) {
    if (!ax) return false;
    const char *env = getenv("PEAR_A11Y");
    if (env && !strcmp(env, "1")) return true;
    if (ax->a && ax->a->controls && ax->a->controls->view.a11y_enabled) return true;
    return ax->status_enabled || ax->sr_enabled;
}

static void request_a11y_address(struct a11y *ax) {
    if (!ax || !ax->session || !ax->s_ready || ax->atspi || ax->addr_pending || !wants_a11y(ax)) return;
    DBusMessage *msg = dbus_message_new_method_call(A11Y_BUS_SVC, A11Y_BUS_PATH, A11Y_BUS_SVC, "GetAddress");
    if (send_on(ax->session, msg, &ax->s_addr_req)) ax->addr_pending = true;
}

static void query_status_prop(struct a11y *ax, const char *prop, dbus_uint32_t *serial) {
    DBusMessage *msg = dbus_message_new_method_call(A11Y_BUS_SVC, A11Y_BUS_PATH, PROPS_IFACE, "Get");
    const char *iface = A11Y_STATUS_IFACE;
    if (msg && dbus_message_append_args(msg, DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING, &prop,
                                        DBUS_TYPE_INVALID))
        send_on(ax->session, msg, serial);
    else if (msg)
        dbus_message_unref(msg);
}

static bool read_bool_variant(DBusMessage *msg, bool *out) {
    DBusMessageIter it, sub;
    if (!dbus_message_iter_init(msg, &it) || dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_VARIANT)
        return false;
    dbus_message_iter_recurse(&it, &sub);
    if (dbus_message_iter_get_arg_type(&sub) != DBUS_TYPE_BOOLEAN) return false;
    dbus_bool_t b = FALSE;
    dbus_message_iter_get_basic(&sub, &b);
    *out = b != FALSE;
    return true;
}

static void dispatch_session(struct a11y *ax, DBusMessage *msg) {
    dbus_uint32_t rserial = dbus_message_get_reply_serial(msg);
    if (!ax->s_ready) {
        if (rserial == ax->s_hello && dbus_message_has_sender(msg, DBUS_SERVICE_DBUS)) {
            const char *name;
            if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID) ||
                !dbus_bus_set_unique_name(ax->session, name)) {
                ax->s_failed = true;
                return;
            }
            ax->s_ready = true;
            const char *rule = "type='signal',interface='" PROPS_IFACE "',path='" A11Y_BUS_PATH "'";
            DBusMessage *m = dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS,
                                                          DBUS_INTERFACE_DBUS, "AddMatch");
            if (m && dbus_message_append_args(m, DBUS_TYPE_STRING, &rule, DBUS_TYPE_INVALID))
                send_on(ax->session, m, NULL);
            else if (m) dbus_message_unref(m);
            query_status_prop(ax, "IsEnabled", &ax->s_enabled_req);
            query_status_prop(ax, "ScreenReaderEnabled", &ax->s_sr_req);
            request_a11y_address(ax);
        }
        return;
    }
    if (rserial) {
        if (rserial == ax->s_enabled_req) {
            ax->s_enabled_req = 0;
            bool b = false;
            if (dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_METHOD_RETURN && read_bool_variant(msg, &b)) {
                ax->status_enabled = b;
                request_a11y_address(ax);
            }
        } else if (rserial == ax->s_sr_req) {
            ax->s_sr_req = 0;
            bool b = false;
            if (dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_METHOD_RETURN && read_bool_variant(msg, &b)) {
                ax->sr_enabled = b;
                request_a11y_address(ax);
            }
        } else if (rserial == ax->s_addr_req) {
            ax->s_addr_req = 0;
            ax->addr_pending = false;
            const char *addr = NULL;
            if (dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_METHOD_RETURN &&
                dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &addr, DBUS_TYPE_INVALID) && addr)
                connect_atspi_bus(ax, addr);
        }
        return;
    }
    if (dbus_message_is_signal(msg, PROPS_IFACE, "PropertiesChanged")) {
        DBusMessageIter it, arr;
        const char *iface = NULL;
        if (dbus_message_iter_init(msg, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&it, &iface);
            if (iface && !strcmp(iface, A11Y_STATUS_IFACE) && dbus_message_iter_next(&it) &&
                dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
                dbus_message_iter_recurse(&it, &arr);
                while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_DICT_ENTRY) {
                    DBusMessageIter ent, var;
                    const char *key = NULL;
                    dbus_message_iter_recurse(&arr, &ent);
                    dbus_message_iter_get_basic(&ent, &key);
                    if (key && dbus_message_iter_next(&ent) &&
                        dbus_message_iter_get_arg_type(&ent) == DBUS_TYPE_VARIANT) {
                        dbus_message_iter_recurse(&ent, &var);
                        if (dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_BOOLEAN) {
                            dbus_bool_t b = FALSE;
                            dbus_message_iter_get_basic(&var, &b);
                            if (!strcmp(key, "IsEnabled")) ax->status_enabled = b != FALSE;
                            else if (!strcmp(key, "ScreenReaderEnabled")) ax->sr_enabled = b != FALSE;
                        }
                    }
                    dbus_message_iter_next(&arr);
                }
                request_a11y_address(ax);
            }
        }
    }
}

static void dispatch_atspi(struct a11y *ax, DBusMessage *msg) {
    dbus_uint32_t rserial = dbus_message_get_reply_serial(msg);
    if (!ax->a_ready) {
        if (rserial == ax->a_hello && dbus_message_has_sender(msg, DBUS_SERVICE_DBUS)) {
            const char *name;
            if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID) ||
                !dbus_bus_set_unique_name(ax->atspi, name)) {
                ax->a_failed = true;
                return;
            }
            COPY(ax->unique, name);
            ax->a_ready = true;
            // Register application root with org.a11y.atspi.Registry.Socket.Embed.
            DBusMessage *emb = dbus_message_new_method_call(ATSPI_REGISTRY_SVC, ATSPI_REGISTRY_PATH,
                                                            ATSPI_SOCKET_IFACE, "Embed");
            if (emb) {
                DBusMessageIter it;
                dbus_message_iter_init_append(emb, &it);
                if (app_ref(&it, ax->unique, a11y_node_path(A11Y_ROOT)))
                    send_on(ax->atspi, emb, &ax->a_embed_req);
                else
                    dbus_message_unref(emb);
            }
        }
        return;
    }
    if (rserial && rserial == ax->a_embed_req) {
        ax->a_embed_req = 0;
        if (dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_METHOD_RETURN) {
            DBusMessageIter it, st;
            if (dbus_message_iter_init(msg, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRUCT) {
                dbus_message_iter_recurse(&it, &st);
                const char *db = NULL, *dp = NULL;
                if (dbus_message_iter_get_arg_type(&st) == DBUS_TYPE_STRING) {
                    dbus_message_iter_get_basic(&st, &db);
                    if (dbus_message_iter_next(&st) &&
                        dbus_message_iter_get_arg_type(&st) == DBUS_TYPE_OBJECT_PATH)
                        dbus_message_iter_get_basic(&st, &dp);
                }
                if (db) COPY(ax->desktop_bus, db);
                if (dp) COPY(ax->desktop_path, dp);
            }
            ax->a_registered = true;
        }
        return;
    }
    if (dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_METHOD_CALL) return;
    DBusMessage *reply = a11y_handle_message(ax->a, ax->unique, ax->desktop_bus, ax->desktop_path, msg);
    if (reply && !dbus_message_get_no_reply(msg)) send_on(ax->atspi, reply, NULL);
    else if (reply) dbus_message_unref(reply);
}

struct a11y *a11y_open(struct app *a) {
    const char *address = getenv("DBUS_SESSION_BUS_ADDRESS");
    if (!a || !a->ring || !address || strncmp(address, "unix:", 5) || strchr(address, ';')) return NULL;
    struct a11y *ax = mmap(NULL, sizeof *ax, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ax == MAP_FAILED) return NULL;
    ax->a = a;
    ax->last_focused = A11Y_NODE_COUNT;
    ax->session = dbus_connection_open_private(address, NULL);
    if (ax->session) {
        dbus_connection_set_exit_on_disconnect(ax->session, FALSE);
        dbus_connection_set_max_message_size(ax->session, 65536);
        if (dbus_connection_set_watch_functions(ax->session, s_watch_add, s_watch_remove, s_watch_toggle, ax, NULL) &&
            send_on(ax->session, dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS,
                                                              DBUS_INTERFACE_DBUS, "Hello"), &ax->s_hello))
            return ax;
    }
    a11y_close(ax);
    return NULL;
}

void a11y_event(struct a11y *ax, uint64_t tag, int res, bool more) {
    if (!ax || tag < A11Y_START || tag >= A11Y_START + SESSION_WATCHES + ATSPI_WATCHES) return;
    bool is_atspi = tag >= A11Y_START + SESSION_WATCHES;
    unsigned i = (unsigned)(is_atspi ? tag - (A11Y_START + SESSION_WATCHES) : tag - A11Y_START);
    struct ax_watch *arr = is_atspi ? ax->a_watches : ax->s_watches;
    DBusConnection *bus = is_atspi ? ax->atspi : ax->session;
    uint64_t base = is_atspi ? (A11Y_START + SESSION_WATCHES) : A11Y_START;
    bool *failed = is_atspi ? &ax->a_failed : &ax->s_failed;
    if (!bus || !arr[i].watch || !arr[i].armed) return;
    if (!more) arr[i].armed = false;
    if (res < 0) *failed = true;
    else {
        unsigned flags = 0;
        if (res & POLLIN) flags |= DBUS_WATCH_READABLE;
        if (res & POLLOUT) flags |= DBUS_WATCH_WRITABLE;
        if (res & POLLERR) flags |= DBUS_WATCH_ERROR;
        if (res & POLLHUP) flags |= DBUS_WATCH_HANGUP;
        if (!dbus_watch_handle(arr[i].watch, flags)) *failed = true;
        DBusMessage *msg;
        while (!*failed && (msg = dbus_connection_pop_message(bus))) {
            if (is_atspi) dispatch_atspi(ax, msg);
            else dispatch_session(ax, msg);
            dbus_message_unref(msg);
        }
        if (!dbus_connection_get_is_connected(bus) || (arr[i].watch && !watch_update_group(ax, arr, i, base)))
            *failed = true;
    }
    if (*failed) {
        if (is_atspi) detach_atspi(ax);
        else if (ax->session) {
            dbus_connection_set_watch_functions(ax->session, NULL, NULL, NULL, NULL, NULL);
            dbus_connection_close(ax->session);
            dbus_connection_unref(ax->session);
            ax->session = NULL;
        }
    }
}

void a11y_update(struct a11y *ax) {
    if (!ax || !ax->a) return;
    if (ax->s_ready && !ax->atspi && !ax->a_failed && wants_a11y(ax)) request_a11y_address(ax);
    if (!ax->atspi || !ax->a_registered || ax->a_failed) return;

    struct app *a = ax->a;
    enum a11y_node focused = a->typing ? A11Y_SEARCH : A11Y_FOCUSED_ITEM;
    if (a->focused && focused != ax->last_focused) {
        if (ax->last_focused < A11Y_NODE_COUNT)
            emit_object_event(ax, ax->last_focused, "StateChanged", "focused", 0, "");
        emit_object_event(ax, focused, "StateChanged", "focused", 1, "");
        ax->last_focused = focused;
    }

    char now_name[320], lyric_name[256], item_name[320];
    a11y_node_name(a, A11Y_NOW_PLAYING, now_name, sizeof now_name);
    if (strcmp(now_name, ax->last_now)) {
        COPY(ax->last_now, now_name);
        emit_object_event(ax, A11Y_NOW_PLAYING, "PropertyChange", "accessible-name", 0, now_name);
    }
    if (ax->last_playing != a->playing) {
        ax->last_playing = a->playing;
        emit_object_event(ax, A11Y_PLAY_PAUSE, "PropertyChange", "accessible-name", 0,
                          a->playing ? "Pause" : "Play");
    }
    a11y_node_name(a, A11Y_LYRIC, lyric_name, sizeof lyric_name);
    if (strcmp(lyric_name, ax->last_lyric)) {
        COPY(ax->last_lyric, lyric_name);
        emit_object_event(ax, A11Y_LYRIC, "PropertyChange", "accessible-name", 0, lyric_name);
    }
    a11y_node_name(a, A11Y_FOCUSED_ITEM, item_name, sizeof item_name);
    if (strcmp(item_name, ax->last_item)) {
        COPY(ax->last_item, item_name);
        emit_object_event(ax, A11Y_FOCUSED_ITEM, "PropertyChange", "accessible-name", 0, item_name);
    }
}

bool a11y_active(const struct a11y *ax) { return ax && ax->atspi && ax->a_registered && !ax->a_failed; }

const char *a11y_status(const struct a11y *ax) {
    if (!ax) return "Unavailable";
    if (ax->a_registered && !ax->a_failed) return "Active (AT-SPI2)";
    if (ax->atspi && !ax->a_failed) return "Registering with AT-SPI2…";
    if (ax->s_ready && !wants_a11y(ax)) return "Standby (screen reader off)";
    if (ax->s_failed || ax->a_failed) return "Disconnected";
    return "Connecting…";
}

void a11y_close(struct a11y *ax) {
    if (!ax) return;
    detach_atspi(ax);
    if (ax->session) {
        dbus_connection_set_watch_functions(ax->session, NULL, NULL, NULL, NULL, NULL);
        dbus_connection_close(ax->session);
        dbus_connection_unref(ax->session);
        ax->session = NULL;
    }
    munmap(ax, sizeof *ax);
}
#else
struct a11y *a11y_open(struct app *a) { (void)a; return NULL; }
void a11y_event(struct a11y *ax, uint64_t tag, int res, bool more) {
    (void)ax; (void)tag; (void)res; (void)more;
}
void a11y_update(struct a11y *ax) { (void)ax; }
void a11y_close(struct a11y *ax) { (void)ax; }
bool a11y_active(const struct a11y *ax) { (void)ax; return false; }
const char *a11y_status(const struct a11y *ax) { (void)ax; return "Unavailable (no D-Bus)"; }
#endif
