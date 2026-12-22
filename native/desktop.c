// SPDX-License-Identifier: GPL-3.0-only
// XDG Desktop integration dispatched on io_uring:
// - org.freedesktop.Notifications (track-change popups, replaces previous ID)
// - org.freedesktop.ScreenSaver (idle inhibitor while playing, 10 s pause grace)
// - org.freedesktop.portal.Settings (dark/light color-scheme signal)
// - org.freedesktop.portal.FileChooser (async native file/folder picker)
#include "desktop.h"
#include "app.h"
#include "controls.h"
#include "replay_panel.h"
#include "lyrics.h"
#include "theme.h"
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

bool desktop_parse_accent_rgb(double r, double g, double b, uint32_t *out_argb) {
    if (!out_argb) return false;
    if (isnan(r) || isnan(g) || isnan(b) || r < 0.0 || r > 1.0 || g < 0.0 || g > 1.0 || b < 0.0 || b > 1.0)
        return false;
    long ri = lround(r * 255.0);
    long gi = lround(g * 255.0);
    long bi = lround(b * 255.0);
    if (ri < 0) ri = 0; else if (ri > 255) ri = 255;
    if (gi < 0) gi = 0; else if (gi > 255) gi = 255;
    if (bi < 0) bi = 0; else if (bi > 255) bi = 255;
    *out_argb = 0xff000000u | ((uint32_t)ri << 16) | ((uint32_t)gi << 8) | (uint32_t)bi;
    return true;
}

#ifdef PEAR_DBUS
#include <dbus/dbus.h>

#define NOTIFY_SVC "org.freedesktop.Notifications"
#define NOTIFY_PATH "/org/freedesktop/Notifications"
#define NOTIFY_IFACE "org.freedesktop.Notifications"
#define SAVER_SVC "org.freedesktop.ScreenSaver"
#define SAVER_PATH "/org/freedesktop/ScreenSaver"
#define SAVER_IFACE "org.freedesktop.ScreenSaver"
#define PORTAL_SVC "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define SETTINGS_IFACE "org.freedesktop.portal.Settings"
#define CHOOSER_IFACE "org.freedesktop.portal.FileChooser"
#define REQUEST_IFACE "org.freedesktop.portal.Request"

enum { WATCHES = 8, INHIBIT_TIMER = DESKTOP_START + 20 };

struct dt_watch {
    DBusWatch *watch;
    bool armed;
};

struct desktop {
    struct app *a;
    DBusConnection *bus;
    struct dt_watch watches[WATCHES];
    dbus_uint32_t hello, notify_serial, inhibit_serial, uninhibit_serial, scheme_serial, accent_serial, picker_serial;
    dbus_uint32_t notify_id, inhibit_cookie;
    bool ready, failed, inhibiting, grace_timer, last_playing, have_accent;
    int color_scheme; // 0=unknown, 1=dark, 2=light
    uint32_t accent_argb; // 0xAARRGGBB from org.freedesktop.appearance accent-color
    char last_track[256], picker_path[256], picker_sender[256];
    enum desktop_pick_kind pick_kind;
    unsigned pick_nonce;
};

static bool send_msg(struct desktop *d, DBusMessage *msg, dbus_uint32_t *serial) {
    if (!msg) return false;
    bool ok = dbus_connection_send(d->bus, msg, serial);
    dbus_message_unref(msg);
    return ok;
}

static bool app_str(DBusMessageIter *it, const char *s) {
    if (!s || !dbus_validate_utf8(s, NULL)) s = "";
    return dbus_message_iter_append_basic(it, DBUS_TYPE_STRING, &s);
}

static void add_match(struct desktop *d, const char *rule) {
    DBusMessage *msg = dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS,
                                                    DBUS_INTERFACE_DBUS, "AddMatch");
    if (!msg) return;
    if (dbus_message_append_args(msg, DBUS_TYPE_STRING, &rule, DBUS_TYPE_INVALID))
        send_msg(d, msg, NULL);
    else
        dbus_message_unref(msg);
}

static void query_color_scheme(struct desktop *d) {
    DBusMessage *msg = dbus_message_new_method_call(PORTAL_SVC, PORTAL_PATH, SETTINGS_IFACE, "Read");
    if (!msg) return;
    const char *ns = "org.freedesktop.appearance", *key = "color-scheme";
    if (dbus_message_append_args(msg, DBUS_TYPE_STRING, &ns, DBUS_TYPE_STRING, &key, DBUS_TYPE_INVALID))
        send_msg(d, msg, &d->scheme_serial);
    else
        dbus_message_unref(msg);
}

static void query_accent_color(struct desktop *d) {
    DBusMessage *msg = dbus_message_new_method_call(PORTAL_SVC, PORTAL_PATH, SETTINGS_IFACE, "Read");
    if (!msg) return;
    const char *ns = "org.freedesktop.appearance", *key = "accent-color";
    if (dbus_message_append_args(msg, DBUS_TYPE_STRING, &ns, DBUS_TYPE_STRING, &key, DBUS_TYPE_INVALID))
        send_msg(d, msg, &d->accent_serial);
    else
        dbus_message_unref(msg);
}

static void set_inhibit(struct desktop *d, bool on) {
    if (!d->bus || !d->ready || d->failed) return;
    if (on && !d->inhibiting && !d->inhibit_serial) {
        DBusMessage *msg = dbus_message_new_method_call(SAVER_SVC, SAVER_PATH, SAVER_IFACE, "Inhibit");
        const char *app = "Pear Music", *reason = "Playing audio";
        if (msg && dbus_message_append_args(msg, DBUS_TYPE_STRING, &app, DBUS_TYPE_STRING, &reason,
                                            DBUS_TYPE_INVALID))
            send_msg(d, msg, &d->inhibit_serial);
        else if (msg)
            dbus_message_unref(msg);
    } else if (!on && d->inhibiting && d->inhibit_cookie) {
        DBusMessage *msg = dbus_message_new_method_call(SAVER_SVC, SAVER_PATH, SAVER_IFACE, "UnInhibit");
        dbus_uint32_t cookie = d->inhibit_cookie;
        if (msg && dbus_message_append_args(msg, DBUS_TYPE_UINT32, &cookie, DBUS_TYPE_INVALID))
            send_msg(d, msg, &d->uninhibit_serial);
        else if (msg)
            dbus_message_unref(msg);
        d->inhibiting = false;
        d->inhibit_cookie = 0;
    }
}

void desktop_notify(struct desktop *d, const char *title, const char *body, const char *icon_hint) {
    if (!d || !d->bus || !d->ready || d->failed || !title || !*title) return;
    DBusMessage *msg = dbus_message_new_method_call(NOTIFY_SVC, NOTIFY_PATH, NOTIFY_IFACE, "Notify");
    if (!msg) return;
    DBusMessageIter it, actions, hints;
    dbus_message_iter_init_append(msg, &it);
    dbus_uint32_t replaces = d->notify_id;
    dbus_int32_t timeout = 4500;
    bool ok = app_str(&it, "Pear Music") &&
              dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &replaces) &&
              app_str(&it, "pear-music") &&
              app_str(&it, title) &&
              app_str(&it, body ? body : "") &&
              dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &actions) &&
              dbus_message_iter_close_container(&it, &actions) &&
              dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &hints);
    if (ok && icon_hint && !strncmp(icon_hint, "file://", 7)) {
        DBusMessageIter entry, var;
        ok = dbus_message_iter_open_container(&hints, DBUS_TYPE_DICT_ENTRY, NULL, &entry) &&
             app_str(&entry, "image-path") &&
             dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var) &&
             app_str(&var, icon_hint + 7) &&
             dbus_message_iter_close_container(&entry, &var) &&
             dbus_message_iter_close_container(&hints, &entry);
    }
    if (ok) {
        ok = dbus_message_iter_close_container(&it, &hints) &&
             dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &timeout);
    }
    if (ok) send_msg(d, msg, &d->notify_serial);
    else dbus_message_unref(msg);
}

static void decode_file_uri(const char *uri, char *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0;
    if (!uri || strncmp(uri, "file://", 7)) return;
    const char *p = uri + 7;
    size_t n = 0;
    while (*p && n + 1 < cap) {
        if (*p == '%' && p[1] && p[2]) {
            unsigned v = 0;
            if (sscanf(p + 1, "%2x", &v) == 1 && v >= 32 && v != 127) {
                out[n++] = (char)v;
                p += 3;
                continue;
            }
        }
        out[n++] = *p++;
    }
    out[n] = 0;
}

bool desktop_pick_file(struct desktop *d, enum desktop_pick_kind kind) {
    if (!d || !d->bus || !d->ready || d->failed || kind == PICK_NONE || d->pick_kind != PICK_NONE)
        return false;
    const char *method = kind == PICK_SETTINGS_EXPORT || kind == PICK_REPLAY_CARD ? "SaveFile" : "OpenFile";
    const char *title = kind == PICK_MUSIC_FOLDER ? "Add Music Folder" :
                        kind == PICK_LYRICS_FILE ? "Load Lyrics (.lrc / .ttml)" :
                        kind == PICK_SETTINGS_IMPORT ? "Import Settings JSON" :
                        kind == PICK_REPLAY_CARD ? "Save Replay card" : "Export Settings JSON";
    DBusMessage *msg = dbus_message_new_method_call(PORTAL_SVC, PORTAL_PATH, CHOOSER_IFACE, method);
    if (!msg) return false;
    char token[32];
    snprintf(token, sizeof token, "pear_pick_%u", ++d->pick_nonce);
    DBusMessageIter it, opts, entry, var;
    dbus_message_iter_init_append(msg, &it);
    bool ok = app_str(&it, "") && app_str(&it, title) &&
              dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &opts);
    if (ok) {
        ok = dbus_message_iter_open_container(&opts, DBUS_TYPE_DICT_ENTRY, NULL, &entry) &&
             app_str(&entry, "handle_token") &&
             dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var) &&
             app_str(&var, token) &&
             dbus_message_iter_close_container(&entry, &var) &&
             dbus_message_iter_close_container(&opts, &entry);
    }
    if (ok && kind == PICK_REPLAY_CARD) {
        ok = dbus_message_iter_open_container(&opts, DBUS_TYPE_DICT_ENTRY, NULL, &entry) &&
             app_str(&entry, "current_name") &&
             dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var) &&
             app_str(&var, "Pear Replay.png") &&
             dbus_message_iter_close_container(&entry, &var) &&
             dbus_message_iter_close_container(&opts, &entry);
    }
    if (ok && kind == PICK_MUSIC_FOLDER) {
        dbus_bool_t dir = TRUE;
        ok = dbus_message_iter_open_container(&opts, DBUS_TYPE_DICT_ENTRY, NULL, &entry) &&
             app_str(&entry, "directory") &&
             dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &var) &&
             dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &dir) &&
             dbus_message_iter_close_container(&entry, &var) &&
             dbus_message_iter_close_container(&opts, &entry);
    }
    if (ok) ok = dbus_message_iter_close_container(&it, &opts);
    if (!ok) {
        dbus_message_unref(msg);
        return false;
    }
    d->pick_kind = kind;
    d->picker_path[0] = d->picker_sender[0] = 0;
    if (send_msg(d, msg, &d->picker_serial)) return true;
    d->pick_kind = PICK_NONE;
    return false;
}

static void handle_pick_response(struct desktop *d, DBusMessage *msg) {
    enum desktop_pick_kind kind = d->pick_kind;
    d->pick_kind = PICK_NONE;
    d->picker_path[0] = 0;
    DBusMessageIter it, results;
    if (!dbus_message_iter_init(msg, &it) || dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_UINT32)
        return;
    dbus_uint32_t code = 1;
    dbus_message_iter_get_basic(&it, &code);
    if (code != 0 || !dbus_message_iter_next(&it) ||
        dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_ARRAY)
        return;
    dbus_message_iter_recurse(&it, &results);
    while (dbus_message_iter_get_arg_type(&results) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter entry, var, uris;
        const char *key = NULL;
        dbus_message_iter_recurse(&results, &entry);
        dbus_message_iter_get_basic(&entry, &key);
        if (key && !strcmp(key, "uris") && dbus_message_iter_next(&entry)) {
            dbus_message_iter_recurse(&entry, &var);
            if (dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_ARRAY) {
                dbus_message_iter_recurse(&var, &uris);
                if (dbus_message_iter_get_arg_type(&uris) == DBUS_TYPE_STRING) {
                    const char *uri = NULL;
                    char path[PATH_MAX];
                    dbus_message_iter_get_basic(&uris, &uri);
                    decode_file_uri(uri, path, sizeof path);
                    if (path[0]) {
                        if (kind == PICK_MUSIC_FOLDER) add_local(d->a, path);
                        else if (kind == PICK_LYRICS_FILE) lyrics_load(d->a, path);
                        else if (kind == PICK_SETTINGS_IMPORT) controls_import(d->a, path);
                        else if (kind == PICK_SETTINGS_EXPORT) controls_export(d->a, path);
                        else if (kind == PICK_REPLAY_CARD && strlen(path) < sizeof path - 1)
                            replay_card_save(d->a, path, true);
                        d->a->dirty = true;
                    }
                    break;
                }
            }
        }
        dbus_message_iter_next(&results);
    }
}

static void parse_color_scheme(struct desktop *d, DBusMessageIter *it) {
    while (dbus_message_iter_get_arg_type(it) == DBUS_TYPE_VARIANT) {
        DBusMessageIter sub;
        dbus_message_iter_recurse(it, &sub);
        it = &sub;
        if (dbus_message_iter_get_arg_type(it) == DBUS_TYPE_UINT32) {
            dbus_uint32_t v = 0;
            dbus_message_iter_get_basic(it, &v);
            d->color_scheme = (v == 1 || v == 2) ? (int)v : 0;
            d->a->dirty = true;
            return;
        }
    }
    if (dbus_message_iter_get_arg_type(it) == DBUS_TYPE_UINT32) {
        dbus_uint32_t v = 0;
        dbus_message_iter_get_basic(it, &v);
        d->color_scheme = (v == 1 || v == 2) ? (int)v : 0;
        d->a->dirty = true;
    }
}

static void parse_accent_color(struct desktop *d, DBusMessageIter *it) {
    DBusMessageIter cur = *it;
    int depth = 0;
    while (dbus_message_iter_get_arg_type(&cur) == DBUS_TYPE_VARIANT && depth < 4) {
        DBusMessageIter sub;
        dbus_message_iter_recurse(&cur, &sub);
        cur = sub;
        depth++;
    }
    if (dbus_message_iter_get_arg_type(&cur) != DBUS_TYPE_STRUCT) return;
    DBusMessageIter st;
    dbus_message_iter_recurse(&cur, &st);
    double rgb[3] = {-1.0, -1.0, -1.0};
    for (int i = 0; i < 3; i++) {
        if (dbus_message_iter_get_arg_type(&st) != DBUS_TYPE_DOUBLE) return;
        dbus_message_iter_get_basic(&st, &rgb[i]);
        if (i < 2 && !dbus_message_iter_next(&st)) return;
    }
    uint32_t argb = 0;
    if (desktop_parse_accent_rgb(rgb[0], rgb[1], rgb[2], &argb)) {
        d->have_accent = true;
        d->accent_argb = argb;
    } else {
        d->have_accent = false;
        d->accent_argb = 0;
    }
    if (d->a && d->a->controls && d->a->controls->view.follow_system_accent)
        theme_apply(d->a);
    else if (d->a)
        d->a->dirty = true;
}

static void dispatch(struct desktop *d, DBusMessage *msg) {
    dbus_uint32_t rserial = dbus_message_get_reply_serial(msg);
    if (!d->ready) {
        if (rserial == d->hello && dbus_message_has_sender(msg, DBUS_SERVICE_DBUS)) {
            const char *name;
            if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID) ||
                !dbus_bus_set_unique_name(d->bus, name)) {
                d->failed = true;
                return;
            }
            d->ready = true;
            add_match(d, "type='signal',interface='" SETTINGS_IFACE "',member='SettingChanged'");
            add_match(d, "type='signal',interface='" REQUEST_IFACE "',member='Response'");
            query_color_scheme(d);
            query_accent_color(d);
        }
        return;
    }
    if (rserial) {
        if (rserial == d->notify_serial) {
            d->notify_serial = 0;
            dbus_uint32_t id = 0;
            if (dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_METHOD_RETURN &&
                dbus_message_get_args(msg, NULL, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID))
                d->notify_id = id;
        } else if (rserial == d->inhibit_serial) {
            d->inhibit_serial = 0;
            dbus_uint32_t cookie = 0;
            if (dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_METHOD_RETURN &&
                dbus_message_get_args(msg, NULL, DBUS_TYPE_UINT32, &cookie, DBUS_TYPE_INVALID)) {
                d->inhibit_cookie = cookie;
                d->inhibiting = true;
            }
        } else if (rserial == d->uninhibit_serial) {
            d->uninhibit_serial = 0;
        } else if (rserial == d->scheme_serial) {
            d->scheme_serial = 0;
            DBusMessageIter it;
            if (dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_METHOD_RETURN &&
                dbus_message_iter_init(msg, &it))
                parse_color_scheme(d, &it);
        } else if (rserial == d->accent_serial) {
            d->accent_serial = 0;
            DBusMessageIter it;
            if (dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_METHOD_RETURN &&
                dbus_message_iter_init(msg, &it))
                parse_accent_color(d, &it);
        } else if (rserial == d->picker_serial) {
            d->picker_serial = 0;
            const char *path = NULL;
            if (dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_METHOD_RETURN &&
                dbus_message_get_args(msg, NULL, DBUS_TYPE_OBJECT_PATH, &path, DBUS_TYPE_INVALID) && path) {
                COPY(d->picker_path, path);
                COPY(d->picker_sender, dbus_message_get_sender(msg));
            } else
                d->pick_kind = PICK_NONE;
        }
        return;
    }
    if (dbus_message_is_signal(msg, SETTINGS_IFACE, "SettingChanged")) {
        DBusMessageIter it;
        const char *ns = NULL, *key = NULL;
        if (dbus_message_iter_init(msg, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&it, &ns);
            if (dbus_message_iter_next(&it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
                dbus_message_iter_get_basic(&it, &key);
                if (ns && key && !strcmp(ns, "org.freedesktop.appearance") &&
                    dbus_message_iter_next(&it)) {
                    if (!strcmp(key, "color-scheme")) parse_color_scheme(d, &it);
                    else if (!strcmp(key, "accent-color")) parse_accent_color(d, &it);
                }
            }
        }
    } else if (dbus_message_is_signal(msg, REQUEST_IFACE, "Response") && d->pick_kind != PICK_NONE) {
        // SaveFile can confirm a replacement. Only accept that decision
        // from the portal that returned the request object.
        if (d->pick_kind == PICK_REPLAY_CARD &&
            (!d->picker_path[0] || !d->picker_sender[0] || !dbus_message_has_sender(msg, d->picker_sender)))
            return;
        if (!d->picker_path[0] || dbus_message_has_path(msg, d->picker_path))
            handle_pick_response(d, msg);
    }
}

static bool watch_update(struct desktop *d, unsigned slot) {
    struct dt_watch *w = d->watches + slot;
    uint64_t tag = DESKTOP_START + slot;
    if (w->armed && !dbus_watch_get_enabled(w->watch)) {
        ring_unwatch(d->a->ring, tag);
        w->armed = false;
    } else if (!w->armed && dbus_watch_get_enabled(w->watch)) {
        unsigned flags = dbus_watch_get_flags(w->watch), mask = 0;
        if (flags & DBUS_WATCH_READABLE) mask |= POLLIN;
        if (flags & DBUS_WATCH_WRITABLE) mask |= POLLOUT;
        w->armed = ring_watch(d->a->ring, dbus_watch_get_unix_fd(w->watch), mask, tag, !(mask & POLLOUT));
        if (!w->armed) return false;
    }
    return true;
}

static dbus_bool_t watch_add(DBusWatch *watch, void *data) {
    struct desktop *d = data;
    for (unsigned i = 0; i < WATCHES; i++)
        if (!d->watches[i].watch) {
            d->watches[i].watch = watch;
            if (watch_update(d, i)) return TRUE;
            d->watches[i].watch = NULL;
            break;
        }
    return FALSE;
}

static void watch_remove(DBusWatch *watch, void *data) {
    struct desktop *d = data;
    for (unsigned i = 0; i < WATCHES; i++)
        if (d->watches[i].watch == watch) {
            if (d->watches[i].armed) ring_unwatch(d->a->ring, DESKTOP_START + i);
            d->watches[i] = (struct dt_watch){0};
            return;
        }
}

static void watch_toggle(DBusWatch *watch, void *data) {
    struct desktop *d = data;
    for (unsigned i = 0; i < WATCHES; i++)
        if (d->watches[i].watch == watch && !watch_update(d, i)) d->failed = true;
}

static void detach(struct desktop *d) {
    if (!d->bus) return;
    set_inhibit(d, false);
    dbus_connection_set_watch_functions(d->bus, NULL, NULL, NULL, NULL, NULL);
    dbus_connection_close(d->bus);
    dbus_connection_unref(d->bus);
    d->bus = NULL;
}

struct desktop *desktop_open(struct app *a) {
    const char *address = getenv("DBUS_SESSION_BUS_ADDRESS");
    if (!a || !a->ring || !address || strncmp(address, "unix:", 5) || strchr(address, ';')) return NULL;
    struct desktop *d = mmap(NULL, sizeof *d, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (d == MAP_FAILED) return NULL;
    d->a = a;
    d->bus = dbus_connection_open_private(address, NULL);
    if (d->bus) {
        dbus_connection_set_exit_on_disconnect(d->bus, FALSE);
        dbus_connection_set_max_message_size(d->bus, 65536);
        if (dbus_connection_set_watch_functions(d->bus, watch_add, watch_remove, watch_toggle, d, NULL) &&
            send_msg(d, dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS,
                                                     DBUS_INTERFACE_DBUS, "Hello"), &d->hello))
            return d;
    }
    desktop_close(d);
    return NULL;
}

void desktop_event(struct desktop *d, uint64_t tag, int res, bool more) {
    if (!d) return;
    if (tag == INHIBIT_TIMER) {
        d->grace_timer = false;
        if (!d->a->playing) set_inhibit(d, false);
        return;
    }
    if (!d->bus || tag < DESKTOP_START || tag >= DESKTOP_START + WATCHES) return;
    unsigned i = (unsigned)(tag - DESKTOP_START);
    struct dt_watch *w = d->watches + i;
    if (!w->watch || !w->armed) return;
    if (!more) w->armed = false;
    if (res < 0) d->failed = true;
    else {
        unsigned flags = 0;
        if (res & POLLIN) flags |= DBUS_WATCH_READABLE;
        if (res & POLLOUT) flags |= DBUS_WATCH_WRITABLE;
        if (res & POLLERR) flags |= DBUS_WATCH_ERROR;
        if (res & POLLHUP) flags |= DBUS_WATCH_HANGUP;
        if (!dbus_watch_handle(w->watch, flags)) d->failed = true;
        DBusMessage *msg;
        while (!d->failed && (msg = dbus_connection_pop_message(d->bus))) {
            dispatch(d, msg);
            dbus_message_unref(msg);
        }
        if (!dbus_connection_get_is_connected(d->bus) || (w->watch && !watch_update(d, i)))
            d->failed = true;
    }
    if (d->failed) detach(d);
}

void desktop_update(struct desktop *d) {
    if (!d || !d->bus || !d->ready || d->failed || !d->a->controls) return;
    const struct preferences *p = &d->a->controls->view;
    // Track-change OS notification (opt-in via notify_tracks). The player
    // already shows the song while the window has focus.
    if (d->a->have_song && d->a->playing && d->a->current.name[0]) {
        char key[256];
        snprintf(key, sizeof key, "%s|%s", d->a->current.id, d->a->current.name);
        if (strcmp(key, d->last_track)) {
            COPY(d->last_track, key);
            if (p->notify_tracks && !d->a->focused) {
                char body[256];
                if (d->a->current.artist[0] && d->a->current.album[0])
                    snprintf(body, sizeof body, "%s — %s", d->a->current.artist, d->a->current.album);
                else
                    COPY(body, d->a->current.artist);
                desktop_notify(d, d->a->current.name, body, NULL);
            }
        }
    }
    // Idle inhibitor while playing, with Cider's 10 s pause grace.
    if (p->inhibit_idle) {
        if (d->a->playing && !d->last_playing) {
            if (d->grace_timer) {
                ring_unwatch(d->a->ring, INHIBIT_TIMER);
                d->grace_timer = false;
            }
            set_inhibit(d, true);
        } else if (!d->a->playing && d->last_playing && d->inhibiting && !d->grace_timer) {
            d->grace_timer = ring_timeout(d->a->ring, 10000, INHIBIT_TIMER, false);
        }
    } else if (d->inhibiting) {
        if (d->grace_timer) {
            ring_unwatch(d->a->ring, INHIBIT_TIMER);
            d->grace_timer = false;
        }
        set_inhibit(d, false);
    }
    d->last_playing = d->a->playing;
}

int desktop_color_scheme(const struct desktop *d) {
    return d ? d->color_scheme : 0;
}

bool desktop_accent_color(const struct desktop *d, uint32_t *out_argb) {
    if (!d || !d->have_accent) return false;
    if (out_argb) *out_argb = d->accent_argb;
    return true;
}

bool desktop_inhibiting(const struct desktop *d) {
    return d && d->inhibiting;
}

const char *desktop_status(const struct desktop *d) {
    if (!d) return "Unavailable";
    if (d->failed) return "Disconnected";
    if (!d->ready) return "Connecting…";
    return d->inhibiting ? "Connected (idle inhibited)" : "Connected";
}

void desktop_close(struct desktop *d) {
    if (!d) return;
    if (d->grace_timer) ring_unwatch(d->a->ring, INHIBIT_TIMER);
    detach(d);
    munmap(d, sizeof *d);
}
#else
struct desktop *desktop_open(struct app *a) { (void)a; return NULL; }
void desktop_event(struct desktop *d, uint64_t tag, int res, bool more) {
    (void)d; (void)tag; (void)res; (void)more;
}
void desktop_update(struct desktop *d) { (void)d; }
void desktop_close(struct desktop *d) { (void)d; }
void desktop_notify(struct desktop *d, const char *t, const char *b, const char *i) {
    (void)d; (void)t; (void)b; (void)i;
}
bool desktop_pick_file(struct desktop *d, enum desktop_pick_kind kind) {
    (void)d; (void)kind; return false;
}
int desktop_color_scheme(const struct desktop *d) { (void)d; return 0; }
bool desktop_accent_color(const struct desktop *d, uint32_t *out_argb) {
    (void)d; (void)out_argb; return false;
}
bool desktop_inhibiting(const struct desktop *d) { (void)d; return false; }
const char *desktop_status(const struct desktop *d) { (void)d; return "Unavailable (no D-Bus)"; }
#endif
