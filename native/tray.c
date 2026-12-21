// SPDX-License-Identifier: GPL-3.0-only
// StatusNotifierItem + com.canonical.dbusmenu tray icon dispatched on io_uring.
#include "tray.h"
#include "app.h"
#include "controls.h"
#include "media.h"
#include "popover.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

#ifdef PEAR_DBUS
#include <dbus/dbus.h>
#include <png.h>

extern const unsigned char pear_logo[], pear_logo_end[];

#define SNI_IFACE "org.kde.StatusNotifierItem"
#define SNI_PATH "/StatusNotifierItem"
#define SNI_WATCHER "org.kde.StatusNotifierWatcher"
#define SNI_WATCHER_PATH "/StatusNotifierWatcher"
#define MENU_IFACE "com.canonical.dbusmenu"
#define MENU_PATH "/MenuBar"
#define PROPS "org.freedesktop.DBus.Properties"
#define INTRO "org.freedesktop.DBus.Introspectable"

enum { WATCHES = 8, ICON_DIM = 64 };
enum { MENU_ROOT = 0, MENU_PLAY = 1, MENU_NEXT = 2, MENU_PREV = 3, MENU_POPOVER = 4, MENU_SHOW = 5, MENU_QUIT = 6 };

static const char sni_xml[] =
    "<node><interface name='" INTRO "'><method name='Introspect'><arg type='s' direction='out'/></method></interface>"
    "<interface name='" PROPS "'>"
    "<method name='Get'><arg type='s'/><arg type='s'/><arg type='v' direction='out'/></method>"
    "<method name='GetAll'><arg type='s'/><arg type='a{sv}' direction='out'/></method></interface>"
    "<interface name='" SNI_IFACE "'>"
    "<method name='Activate'><arg type='i'/><arg type='i'/></method>"
    "<method name='SecondaryActivate'><arg type='i'/><arg type='i'/></method>"
    "<method name='Scroll'><arg type='i'/><arg type='s'/></method>"
    "<signal name='NewTitle'/><signal name='NewToolTip'/><signal name='NewIcon'/><signal name='NewStatus'><arg type='s'/></signal>"
    "<property name='Category' type='s' access='read'/>"
    "<property name='Id' type='s' access='read'/>"
    "<property name='Title' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/>"
    "<property name='IconName' type='s' access='read'/>"
    "<property name='IconPixmap' type='a(iiay)' access='read'/>"
    "<property name='ItemIsMenu' type='b' access='read'/>"
    "<property name='Menu' type='o' access='read'/>"
    "<property name='ToolTip' type='(sa(iiay)ss)' access='read'/>"
    "</interface></node>";

static const char menu_xml[] =
    "<node><interface name='" INTRO "'><method name='Introspect'><arg type='s' direction='out'/></method></interface>"
    "<interface name='" PROPS "'>"
    "<method name='Get'><arg type='s'/><arg type='s'/><arg type='v' direction='out'/></method>"
    "<method name='GetAll'><arg type='s'/><arg type='a{sv}' direction='out'/></method></interface>"
    "<interface name='" MENU_IFACE "'>"
    "<method name='GetLayout'><arg type='i'/><arg type='i'/><arg type='as'/><arg type='u' direction='out'/><arg type='(ia{sv}av)' direction='out'/></method>"
    "<method name='GetGroupProperties'><arg type='ai'/><arg type='as'/><arg type='a(ia{sv})' direction='out'/></method>"
    "<method name='Event'><arg type='i'/><arg type='s'/><arg type='v'/><arg type='u'/></method>"
    "<method name='AboutToShow'><arg type='i'/><arg type='b' direction='out'/></method>"
    "<signal name='LayoutUpdated'><arg type='u'/><arg type='i'/></signal>"
    "<property name='Version' type='u' access='read'/>"
    "<property name='Status' type='s' access='read'/>"
    "</interface></node>";

struct tray_watch {
    DBusWatch *watch;
    bool armed;
};

struct tray {
    struct app *a;
    DBusConnection *bus;
    struct tray_watch watches[WATCHES];
    dbus_uint32_t hello, claim, reg_serial, revision;
    bool ready, registered, failed, last_playing, last_hidden;
    char unique[64], last_title[240], last_artist[192];
    unsigned char icon[ICON_DIM * ICON_DIM * 4]; // ARGB32 big-endian for SNI
    bool have_icon;
};

static bool send_msg(struct tray *t, DBusMessage *msg, dbus_uint32_t *serial) {
    if (!msg) return false;
    bool ok = dbus_connection_send(t->bus, msg, serial);
    dbus_message_unref(msg);
    return ok;
}

static bool app_str(DBusMessageIter *it, const char *s) {
    if (!s || !dbus_validate_utf8(s, NULL)) s = "";
    return dbus_message_iter_append_basic(it, DBUS_TYPE_STRING, &s);
}

static bool dict_str(DBusMessageIter *dict, const char *k, const char *v) {
    DBusMessageIter entry, var;
    if (!dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry) ||
        !app_str(&entry, k) ||
        !dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var) ||
        !app_str(&var, v) ||
        !dbus_message_iter_close_container(&entry, &var) ||
        !dbus_message_iter_close_container(dict, &entry))
        return false;
    return true;
}

static bool dict_bool(DBusMessageIter *dict, const char *k, dbus_bool_t v) {
    DBusMessageIter entry, var;
    if (!dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry) ||
        !app_str(&entry, k) ||
        !dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &var) ||
        !dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &v) ||
        !dbus_message_iter_close_container(&entry, &var) ||
        !dbus_message_iter_close_container(dict, &entry))
        return false;
    return true;
}

static bool dict_obj(DBusMessageIter *dict, const char *k, const char *v) {
    DBusMessageIter entry, var;
    if (!dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry) ||
        !app_str(&entry, k) ||
        !dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "o", &var) ||
        !dbus_message_iter_append_basic(&var, DBUS_TYPE_OBJECT_PATH, &v) ||
        !dbus_message_iter_close_container(&entry, &var) ||
        !dbus_message_iter_close_container(dict, &entry))
        return false;
    return true;
}

static bool dict_u32(DBusMessageIter *dict, const char *k, dbus_uint32_t v) {
    DBusMessageIter entry, var;
    if (!dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry) ||
        !app_str(&entry, k) ||
        !dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "u", &var) ||
        !dbus_message_iter_append_basic(&var, DBUS_TYPE_UINT32, &v) ||
        !dbus_message_iter_close_container(&entry, &var) ||
        !dbus_message_iter_close_container(dict, &entry))
        return false;
    return true;
}

static bool decode_logo(struct tray *t) {
    size_t len = (size_t)(pear_logo_end - pear_logo);
    if (!len) return false;
    png_image img = {.version = PNG_IMAGE_VERSION};
    if (!png_image_begin_read_from_memory(&img, pear_logo, len)) return false;
    img.format = PNG_FORMAT_RGBA;
    size_t size = PNG_IMAGE_SIZE(img);
    unsigned char *rgba = size <= 4 * 1024 * 1024 ? malloc(size) : NULL;
    if (!rgba || !png_image_finish_read(&img, NULL, rgba, 0, NULL)) {
        free(rgba);
        png_image_free(&img);
        return false;
    }
    for (unsigned y = 0; y < ICON_DIM; y++) {
        unsigned y0 = y * img.height / ICON_DIM;
        unsigned y1 = (y + 1) * img.height / ICON_DIM;
        if (y1 <= y0) y1 = y0 + 1;
        for (unsigned x = 0; x < ICON_DIM; x++) {
            unsigned x0 = x * img.width / ICON_DIM;
            unsigned x1 = (x + 1) * img.width / ICON_DIM;
            if (x1 <= x0) x1 = x0 + 1;
            unsigned sr = 0, sg = 0, sb = 0, sa = 0, cnt = 0;
            for (unsigned sy = y0; sy < y1 && sy < img.height; sy++) {
                for (unsigned sx = x0; sx < x1 && sx < img.width; sx++) {
                    const unsigned char *src = rgba + (sy * img.width + sx) * 4;
                    unsigned a = src[3];
                    sr += src[0] * a;
                    sg += src[1] * a;
                    sb += src[2] * a;
                    sa += a;
                    cnt++;
                }
            }
            unsigned char *dst = t->icon + (y * ICON_DIM + x) * 4;
            unsigned a = cnt ? (sa + cnt / 2) / cnt : 0;
            dst[0] = (unsigned char)a;
            if (sa > 0) {
                dst[1] = (unsigned char)((sr + sa / 2) / sa);
                dst[2] = (unsigned char)((sg + sa / 2) / sa);
                dst[3] = (unsigned char)((sb + sa / 2) / sa);
            } else {
                dst[1] = dst[2] = dst[3] = 0;
            }
        }
    }
    free(rgba);
    png_image_free(&img);
    t->have_icon = true;
    return true;
}

static bool append_pixmap(struct tray *t, DBusMessageIter *it) {
    DBusMessageIter arr, st, bytes;
    if (!dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "(iiay)", &arr)) return false;
    if (t->have_icon) {
        dbus_int32_t w = ICON_DIM, h = ICON_DIM;
        const unsigned char *ptr = t->icon;
        if (!dbus_message_iter_open_container(&arr, DBUS_TYPE_STRUCT, NULL, &st) ||
            !dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &w) ||
            !dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &h) ||
            !dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, "y", &bytes) ||
            !dbus_message_iter_append_fixed_array(&bytes, DBUS_TYPE_BYTE, &ptr, (int)(sizeof t->icon)) ||
            !dbus_message_iter_close_container(&st, &bytes) ||
            !dbus_message_iter_close_container(&arr, &st))
            return false;
    }
    return dbus_message_iter_close_container(it, &arr);
}

static void tooltip_text(const struct tray *t, char title[240], char body[256]) {
    if (t->a->have_song && t->a->current.name[0]) {
        copy_text(title, 240, t->a->current.name);
        if (t->a->current.artist[0])
            snprintf(body, 256, "%s — %s", t->a->current.artist, t->a->playing ? "Playing" : "Paused");
        else
            copy_text(body, 256, t->a->playing ? "Playing" : "Paused");
    } else {
        copy_text(title, 240, "Pear Music");
        copy_text(body, 256, "Ready");
    }
}

static bool append_tooltip(struct tray *t, DBusMessageIter *it) {
    char title[240], body[256];
    tooltip_text(t, title, body);
    DBusMessageIter st;
    return dbus_message_iter_open_container(it, DBUS_TYPE_STRUCT, NULL, &st) &&
           app_str(&st, t->have_icon ? "" : "pear-music") &&
           append_pixmap(t, &st) &&
           app_str(&st, title) &&
           app_str(&st, body) &&
           dbus_message_iter_close_container(it, &st);
}

static bool sni_prop(struct tray *t, DBusMessageIter *it, const char *name) {
    if (!strcmp(name, "Category")) return app_str(it, "ApplicationStatus");
    if (!strcmp(name, "Id")) return app_str(it, "pear-music");
    if (!strcmp(name, "Title")) return app_str(it, t->a->have_song && t->a->current.name[0] ? t->a->current.name : "Pear Music");
    if (!strcmp(name, "Status")) return app_str(it, "Active");
    if (!strcmp(name, "IconName")) return app_str(it, t->have_icon ? "" : "pear-music");
    if (!strcmp(name, "IconPixmap")) return append_pixmap(t, it);
    if (!strcmp(name, "ItemIsMenu")) {
        int mode = (t->a && t->a->controls) ? t->a->controls->view.tray_icon_mode : 0;
        dbus_bool_t b = (mode == 2) ? TRUE : FALSE;
        return dbus_message_iter_append_basic(it, DBUS_TYPE_BOOLEAN, &b);
    }
    if (!strcmp(name, "Menu")) {
        const char *p = MENU_PATH;
        return dbus_message_iter_append_basic(it, DBUS_TYPE_OBJECT_PATH, &p);
    }
    if (!strcmp(name, "ToolTip")) return append_tooltip(t, it);
    return false;
}

static bool append_sni_all(struct tray *t, DBusMessageIter *it) {
    DBusMessageIter dict;
    if (!dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "{sv}", &dict)) return false;
    int mode = (t->a && t->a->controls) ? t->a->controls->view.tray_icon_mode : 0;
    bool ok = dict_str(&dict, "Category", "ApplicationStatus") &&
              dict_str(&dict, "Id", "pear-music") &&
              dict_str(&dict, "Title", t->a->have_song && t->a->current.name[0] ? t->a->current.name : "Pear Music") &&
              dict_str(&dict, "Status", "Active") &&
              dict_str(&dict, "IconName", t->have_icon ? "" : "pear-music") &&
              dict_bool(&dict, "ItemIsMenu", mode == 2 ? TRUE : FALSE) &&
              dict_obj(&dict, "Menu", MENU_PATH);
    if (ok) {
        DBusMessageIter entry, var;
        ok = dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry) &&
             app_str(&entry, "IconPixmap") &&
             dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "a(iiay)", &var) &&
             append_pixmap(t, &var) &&
             dbus_message_iter_close_container(&entry, &var) &&
             dbus_message_iter_close_container(&dict, &entry);
    }
    if (ok) {
        DBusMessageIter entry, var;
        ok = dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry) &&
             app_str(&entry, "ToolTip") &&
             dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "(sa(iiay)ss)", &var) &&
             append_tooltip(t, &var) &&
             dbus_message_iter_close_container(&entry, &var) &&
             dbus_message_iter_close_container(&dict, &entry);
    }
    return ok && dbus_message_iter_close_container(it, &dict);
}

static bool menu_item_props(struct tray *t, DBusMessageIter *dict, int id) {
    bool hidden = pear_window_hidden(t->a);
    switch (id) {
    case MENU_ROOT:
        return dict_str(dict, "children-display", "submenu");
    case MENU_PLAY:
        return dict_str(dict, "label", t->a->playing ? "Pause" : "Play") &&
               dict_bool(dict, "enabled", TRUE);
    case MENU_NEXT:
        return dict_str(dict, "label", "Next Track") && dict_bool(dict, "enabled", TRUE);
    case MENU_PREV:
        return dict_str(dict, "label", "Previous Track") && dict_bool(dict, "enabled", TRUE);
    case MENU_POPOVER:
        return dict_str(dict, "label", popover_visible(t->a->popover) ? "Hide Mini Popover" : "Show Mini Popover") &&
               dict_bool(dict, "enabled", TRUE);
    case MENU_SHOW:
        return dict_str(dict, "label", hidden ? "Show Pear Music" : "Hide to Tray") &&
               dict_bool(dict, "enabled", TRUE);
    case MENU_QUIT:
        return dict_str(dict, "label", "Quit") && dict_bool(dict, "enabled", TRUE);
    default:
        return false;
    }
}

static bool append_menu_node(struct tray *t, DBusMessageIter *it, int id, int depth) {
    DBusMessageIter st, props, children;
    dbus_int32_t did = id;
    if (!dbus_message_iter_open_container(it, DBUS_TYPE_STRUCT, NULL, &st) ||
        !dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &did) ||
        !dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, "{sv}", &props) ||
        !menu_item_props(t, &props, id) ||
        !dbus_message_iter_close_container(&st, &props) ||
        !dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, "v", &children))
        return false;
    if (id == MENU_ROOT && depth != 0) {
        static const int ids[] = {MENU_PLAY, MENU_NEXT, MENU_PREV, MENU_POPOVER, MENU_SHOW, MENU_QUIT};
        for (size_t i = 0; i < LEN(ids); i++) {
            DBusMessageIter var;
            if (!dbus_message_iter_open_container(&children, DBUS_TYPE_VARIANT, "(ia{sv}av)", &var) ||
                !append_menu_node(t, &var, ids[i], depth > 0 ? depth - 1 : -1) ||
                !dbus_message_iter_close_container(&children, &var))
                return false;
        }
    }
    return dbus_message_iter_close_container(&st, &children) &&
           dbus_message_iter_close_container(it, &st);
}

static void register_watcher(struct tray *t) {
    DBusMessage *msg = dbus_message_new_method_call(SNI_WATCHER, SNI_WATCHER_PATH,
                                                    SNI_WATCHER, "RegisterStatusNotifierItem");
    if (!msg) return;
    const char *path = SNI_PATH;
    if (dbus_message_append_args(msg, DBUS_TYPE_STRING, &path, DBUS_TYPE_INVALID))
        send_msg(t, msg, &t->reg_serial);
    else
        dbus_message_unref(msg);
}

static void emit_signal(struct tray *t, const char *path, const char *iface, const char *member) {
    DBusMessage *sig = dbus_message_new_signal(path, iface, member);
    if (sig) send_msg(t, sig, NULL);
}

static void dispatch(struct tray *t, DBusMessage *msg) {
    if (!t->ready) {
        dbus_uint32_t serial = dbus_message_get_reply_serial(msg);
        if (!serial || !dbus_message_has_sender(msg, DBUS_SERVICE_DBUS)) return;
        if (serial == t->hello) {
            const char *name;
            if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID) ||
                !dbus_bus_set_unique_name(t->bus, name)) {
                t->failed = true;
                return;
            }
            COPY(t->unique, name);
            char bus_name[128];
            snprintf(bus_name, sizeof bus_name, "org.kde.StatusNotifierItem-%ld-1", (long)getpid());
            DBusMessage *req = dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS,
                                                            DBUS_INTERFACE_DBUS, "RequestName");
            const char *bn = bus_name;
            dbus_uint32_t flags = DBUS_NAME_FLAG_DO_NOT_QUEUE;
            if (req && dbus_message_append_args(req, DBUS_TYPE_STRING, &bn, DBUS_TYPE_UINT32, &flags,
                                                DBUS_TYPE_INVALID))
                send_msg(t, req, &t->claim);
            else {
                if (req) dbus_message_unref(req);
                t->failed = true;
            }
        } else if (serial == t->claim) {
            t->ready = true;
            register_watcher(t);
        }
        return;
    }
    if (t->reg_serial && dbus_message_get_reply_serial(msg) == t->reg_serial) {
        t->reg_serial = 0;
        t->registered = dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_METHOD_RETURN;
        return;
    }
    if (dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_METHOD_CALL) return;
    DBusMessage *reply = dbus_message_new_method_return(msg);
    if (!reply) return;
    DBusMessageIter it;
    dbus_message_iter_init_append(reply, &it);
    const char *err = NULL;

    if (dbus_message_has_path(msg, SNI_PATH)) {
        if (dbus_message_is_method_call(msg, INTRO, "Introspect")) {
            if (!app_str(&it, sni_xml)) err = DBUS_ERROR_NO_MEMORY;
        } else if (dbus_message_is_method_call(msg, PROPS, "GetAll")) {
            if (!append_sni_all(t, &it)) err = DBUS_ERROR_NO_MEMORY;
        } else if (dbus_message_is_method_call(msg, PROPS, "Get")) {
            const char *iface = NULL, *prop = NULL;
            if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING, &prop,
                                       DBUS_TYPE_INVALID))
                err = DBUS_ERROR_INVALID_ARGS;
            else {
                const char *sig = !strcmp(prop, "ItemIsMenu") ? "b" :
                                  !strcmp(prop, "Menu") ? "o" :
                                  !strcmp(prop, "IconPixmap") ? "a(iiay)" :
                                  !strcmp(prop, "ToolTip") ? "(sa(iiay)ss)" : "s";
                DBusMessageIter v;
                if (!dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, sig, &v) ||
                    !sni_prop(t, &v, prop) ||
                    !dbus_message_iter_close_container(&it, &v))
                    err = DBUS_ERROR_UNKNOWN_PROPERTY;
            }
        } else if (dbus_message_is_method_call(msg, SNI_IFACE, "Activate")) {
            int mode = (t->a && t->a->controls) ? t->a->controls->view.tray_icon_mode : 0;
            if (mode == 0 && t->a->popover) popover_toggle(t->a->popover);
            else pear_window_toggle(t->a);
        } else if (dbus_message_is_method_call(msg, SNI_IFACE, "SecondaryActivate")) {
            int mode = (t->a && t->a->controls) ? t->a->controls->view.tray_icon_mode : 0;
            if (mode == 1 && t->a->popover) popover_toggle(t->a->popover);
            else player_action(t->a, PLAY, 0);
        } else if (dbus_message_is_method_call(msg, SNI_IFACE, "Scroll")) {
            dbus_int32_t delta = 0;
            const char *orient = "";
            if (dbus_message_get_args(msg, NULL, DBUS_TYPE_INT32, &delta, DBUS_TYPE_STRING, &orient,
                                      DBUS_TYPE_INVALID) && delta) {
                double nv = t->a->volume + (delta > 0 ? 0.05 : -0.05);
                if (nv < 0) nv = 0;
                if (nv > 1) nv = 1;
                player_action(t->a, VOLUME, nv);
            }
        } else
            err = DBUS_ERROR_UNKNOWN_METHOD;
    } else if (dbus_message_has_path(msg, MENU_PATH)) {
        if (dbus_message_is_method_call(msg, INTRO, "Introspect")) {
            if (!app_str(&it, menu_xml)) err = DBUS_ERROR_NO_MEMORY;
        } else if (dbus_message_is_method_call(msg, PROPS, "GetAll")) {
            DBusMessageIter dict;
            if (!dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict) ||
                !dict_u32(&dict, "Version", 3) ||
                !dict_str(&dict, "Status", "normal") ||
                !dbus_message_iter_close_container(&it, &dict))
                err = DBUS_ERROR_NO_MEMORY;
        } else if (dbus_message_is_method_call(msg, PROPS, "Get")) {
            const char *iface = NULL, *prop = NULL;
            DBusMessageIter v;
            if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING, &prop,
                                       DBUS_TYPE_INVALID))
                err = DBUS_ERROR_INVALID_ARGS;
            else if (!strcmp(prop, "Version")) {
                dbus_uint32_t ver = 3;
                if (!dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "u", &v) ||
                    !dbus_message_iter_append_basic(&v, DBUS_TYPE_UINT32, &ver) ||
                    !dbus_message_iter_close_container(&it, &v))
                    err = DBUS_ERROR_NO_MEMORY;
            } else if (!strcmp(prop, "Status")) {
                if (!dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "s", &v) ||
                    !app_str(&v, "normal") ||
                    !dbus_message_iter_close_container(&it, &v))
                    err = DBUS_ERROR_NO_MEMORY;
            } else
                err = DBUS_ERROR_UNKNOWN_PROPERTY;
        } else if (dbus_message_is_method_call(msg, MENU_IFACE, "GetLayout")) {
            dbus_int32_t parent = 0, depth = -1;
            DBusMessageIter args;
            if (dbus_message_iter_init(msg, &args)) {
                dbus_message_iter_get_basic(&args, &parent);
                if (dbus_message_iter_next(&args)) dbus_message_iter_get_basic(&args, &depth);
            }
            dbus_uint32_t rev = t->revision ? t->revision : 1;
            if (!dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &rev) ||
                !append_menu_node(t, &it, parent, depth))
                err = DBUS_ERROR_NO_MEMORY;
        } else if (dbus_message_is_method_call(msg, MENU_IFACE, "GetGroupProperties")) {
            DBusMessageIter arr;
            if (!dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "(ia{sv})", &arr))
                err = DBUS_ERROR_NO_MEMORY;
            else {
                static const int all[] = {MENU_ROOT, MENU_PLAY, MENU_NEXT, MENU_PREV, MENU_POPOVER, MENU_SHOW, MENU_QUIT};
                for (size_t i = 0; i < LEN(all); i++) {
                    DBusMessageIter st, props;
                    dbus_int32_t id = all[i];
                    if (!dbus_message_iter_open_container(&arr, DBUS_TYPE_STRUCT, NULL, &st) ||
                        !dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &id) ||
                        !dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, "{sv}", &props) ||
                        !menu_item_props(t, &props, id) ||
                        !dbus_message_iter_close_container(&st, &props) ||
                        !dbus_message_iter_close_container(&arr, &st)) {
                        err = DBUS_ERROR_NO_MEMORY;
                        break;
                    }
                }
                if (!err && !dbus_message_iter_close_container(&it, &arr)) err = DBUS_ERROR_NO_MEMORY;
            }
        } else if (dbus_message_is_method_call(msg, MENU_IFACE, "AboutToShow")) {
            dbus_bool_t need = TRUE;
            dbus_message_iter_append_basic(&it, DBUS_TYPE_BOOLEAN, &need);
        } else if (dbus_message_is_method_call(msg, MENU_IFACE, "Event")) {
            dbus_int32_t id = 0;
            const char *ev = "";
            DBusMessageIter args;
            if (dbus_message_iter_init(msg, &args) && dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_INT32) {
                dbus_message_iter_get_basic(&args, &id);
                if (dbus_message_iter_next(&args) && dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_STRING)
                    dbus_message_iter_get_basic(&args, &ev);
            }
            if (!strcmp(ev, "clicked")) {
                if (id == MENU_PLAY) player_action(t->a, PLAY, 0);
                else if (id == MENU_NEXT) player_action(t->a, NEXT, 0);
                else if (id == MENU_PREV) player_action(t->a, PREV, 0);
                else if (id == MENU_POPOVER) popover_toggle(t->a->popover);
                else if (id == MENU_SHOW) pear_window_toggle(t->a);
                else if (id == MENU_QUIT) t->a->finished = true;
            }
        } else
            err = DBUS_ERROR_UNKNOWN_METHOD;
    } else
        err = DBUS_ERROR_UNKNOWN_OBJECT;

    if (err) {
        dbus_message_unref(reply);
        reply = dbus_message_new_error(msg, err, "Tray error");
    }
    if (reply && !dbus_message_get_no_reply(msg)) send_msg(t, reply, NULL);
    else if (reply) dbus_message_unref(reply);
}

static bool watch_update(struct tray *t, unsigned slot) {
    struct tray_watch *w = t->watches + slot;
    uint64_t tag = TRAY_START + slot;
    if (w->armed && !dbus_watch_get_enabled(w->watch)) {
        ring_unwatch(t->a->ring, tag);
        w->armed = false;
    } else if (!w->armed && dbus_watch_get_enabled(w->watch)) {
        unsigned flags = dbus_watch_get_flags(w->watch), mask = 0;
        if (flags & DBUS_WATCH_READABLE) mask |= POLLIN;
        if (flags & DBUS_WATCH_WRITABLE) mask |= POLLOUT;
        w->armed = ring_watch(t->a->ring, dbus_watch_get_unix_fd(w->watch), mask, tag, !(mask & POLLOUT));
        if (!w->armed) return false;
    }
    return true;
}

static dbus_bool_t watch_add(DBusWatch *watch, void *data) {
    struct tray *t = data;
    for (unsigned i = 0; i < WATCHES; i++)
        if (!t->watches[i].watch) {
            t->watches[i].watch = watch;
            if (watch_update(t, i)) return TRUE;
            t->watches[i].watch = NULL;
            break;
        }
    return FALSE;
}

static void watch_remove(DBusWatch *watch, void *data) {
    struct tray *t = data;
    for (unsigned i = 0; i < WATCHES; i++)
        if (t->watches[i].watch == watch) {
            if (t->watches[i].armed) ring_unwatch(t->a->ring, TRAY_START + i);
            t->watches[i] = (struct tray_watch){0};
            return;
        }
}

static void watch_toggle(DBusWatch *watch, void *data) {
    struct tray *t = data;
    for (unsigned i = 0; i < WATCHES; i++)
        if (t->watches[i].watch == watch && !watch_update(t, i)) t->failed = true;
}

static void detach(struct tray *t) {
    if (!t->bus) return;
    dbus_connection_set_watch_functions(t->bus, NULL, NULL, NULL, NULL, NULL);
    dbus_connection_close(t->bus);
    dbus_connection_unref(t->bus);
    t->bus = NULL;
}

struct tray *tray_open(struct app *a) {
    const char *address = getenv("DBUS_SESSION_BUS_ADDRESS");
    if (!a || !a->ring || !address || strncmp(address, "unix:", 5) || strchr(address, ';')) return NULL;
    struct tray *t = mmap(NULL, sizeof *t, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (t == MAP_FAILED) return NULL;
    t->a = a;
    t->revision = 1;
    decode_logo(t);
    t->bus = dbus_connection_open_private(address, NULL);
    if (t->bus) {
        dbus_connection_set_exit_on_disconnect(t->bus, FALSE);
        dbus_connection_set_max_message_size(t->bus, 65536);
        if (dbus_connection_set_watch_functions(t->bus, watch_add, watch_remove, watch_toggle, t, NULL) &&
            send_msg(t, dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS,
                                                     DBUS_INTERFACE_DBUS, "Hello"), &t->hello))
            return t;
    }
    tray_close(t);
    return NULL;
}

void tray_event(struct tray *t, uint64_t tag, int res, bool more) {
    if (!t || !t->bus || tag < TRAY_START || tag >= TRAY_START + WATCHES) return;
    unsigned i = (unsigned)(tag - TRAY_START);
    struct tray_watch *w = t->watches + i;
    if (!w->watch || !w->armed) return;
    if (!more) w->armed = false;
    if (res < 0) t->failed = true;
    else {
        unsigned flags = 0;
        if (res & POLLIN) flags |= DBUS_WATCH_READABLE;
        if (res & POLLOUT) flags |= DBUS_WATCH_WRITABLE;
        if (res & POLLERR) flags |= DBUS_WATCH_ERROR;
        if (res & POLLHUP) flags |= DBUS_WATCH_HANGUP;
        if (!dbus_watch_handle(w->watch, flags)) t->failed = true;
        DBusMessage *msg;
        while (!t->failed && (msg = dbus_connection_pop_message(t->bus))) {
            dispatch(t, msg);
            dbus_message_unref(msg);
        }
        if (!dbus_connection_get_is_connected(t->bus) || (w->watch && !watch_update(t, i)))
            t->failed = true;
    }
    if (t->failed) detach(t);
}

void tray_update(struct tray *t) {
    if (!t || !t->bus || !t->ready || t->failed) return;
    bool hidden = pear_window_hidden(t->a);
    bool title_changed = strcmp(t->last_title, t->a->current.name) || strcmp(t->last_artist, t->a->current.artist);
    bool state_changed = t->last_playing != t->a->playing || t->last_hidden != hidden;
    if (!title_changed && !state_changed) return;
    COPY(t->last_title, t->a->current.name);
    COPY(t->last_artist, t->a->current.artist);
    t->last_playing = t->a->playing;
    t->last_hidden = hidden;
    if (title_changed) {
        emit_signal(t, SNI_PATH, SNI_IFACE, "NewTitle");
        emit_signal(t, SNI_PATH, SNI_IFACE, "NewToolTip");
    }
    if (state_changed) {
        t->revision++;
        DBusMessage *sig = dbus_message_new_signal(MENU_PATH, MENU_IFACE, "LayoutUpdated");
        if (sig) {
            dbus_uint32_t rev = t->revision;
            dbus_int32_t parent = 0;
            if (dbus_message_append_args(sig, DBUS_TYPE_UINT32, &rev, DBUS_TYPE_INT32, &parent,
                                         DBUS_TYPE_INVALID))
                send_msg(t, sig, NULL);
            else
                dbus_message_unref(sig);
        }
    }
}

bool tray_active(const struct tray *t) {
    return t && t->bus && t->registered && !t->failed;
}

const char *tray_status(const struct tray *t) {
    if (!t) return "Disabled";
    if (t->failed) return "Disconnected";
    if (t->registered) return "Active (StatusNotifierItem)";
    if (t->ready) return "Waiting for watcher";
    return "Connecting…";
}

void tray_close(struct tray *t) {
    if (!t) return;
    detach(t);
    munmap(t, sizeof *t);
}
#else
struct tray *tray_open(struct app *a) { (void)a; return NULL; }
void tray_event(struct tray *t, uint64_t tag, int res, bool more) {
    (void)t; (void)tag; (void)res; (void)more;
}
void tray_update(struct tray *t) { (void)t; }
void tray_close(struct tray *t) { (void)t; }
bool tray_active(const struct tray *t) { (void)t; return false; }
const char *tray_status(const struct tray *t) { (void)t; return "Unavailable (no D-Bus)"; }
#endif
