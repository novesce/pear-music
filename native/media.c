// SPDX-License-Identifier: GPL-3.0-only
// Single-owner MPRIS endpoint. libdbus handles authentication and framing.
// io_uring is the only dispatcher. No blocking bus RPC or helper thread.
#include "app.h"
#include "controls.h"
#include "media.h"
#include "deeplink.h"
#include "firefox.h"
#include "queue.h"
#include "tools/desktop.h"
#include <dbus/dbus.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define ROOT "org.mpris.MediaPlayer2"
#define PLAYER ROOT ".Player"
#define SERVICE ROOT ".pear_native"
#define PATH "/org/mpris/MediaPlayer2"
#define PROPS "org.freedesktop.DBus.Properties"
#define INTRO "org.freedesktop.DBus.Introspectable"
// These lists generate the XML, property names and dispatch keys together.
// clang-format off
#define ROOT_PROPERTIES(X) \
    X(CanQuit, "b", read) X(CanRaise, "b", read) X(HasTrackList, "b", read) \
    X(Identity, "s", read) X(DesktopEntry, "s", read) X(SupportedUriSchemes, "as", read) \
    X(SupportedMimeTypes, "as", read)
#define PLAYER_PROPERTIES(X) \
    X(PlaybackStatus, "s", read) X(Metadata, "a{sv}", read) X(Position, "x", silent) \
    X(Shuffle, "b", readwrite) X(LoopStatus, "s", readwrite) \
    X(Volume, "d", readwrite) X(Rate, "d", readwrite) X(MinimumRate, "d", read) \
    X(MaximumRate, "d", read) X(CanGoNext, "b", read) X(CanGoPrevious, "b", read) \
    X(CanPlay, "b", read) X(CanPause, "b", read) X(CanSeek, "b", read) X(CanControl, "b", read)
#define ACCESS_read "access='read'/>"
#define ACCESS_readwrite "access='readwrite'/>"
#define ACCESS_silent "access='read'><annotation name='" PROPS ".EmitsChangedSignal' value='false'/></property>"
#define DECLARE(key, sig, mode) "<property name='" #key "' type='" sig "' " ACCESS_##mode
static const char xml[] =
    "<node><interface name='" INTRO "'>"
    "<method name='Introspect'><arg type='s' direction='out'/></method></interface>"
    "<interface name='" PROPS "'>"
    "<method name='Get'><arg type='s'/><arg type='s'/><arg type='v' direction='out'/></method>"
    "<method name='Set'><arg type='s'/><arg type='s'/><arg type='v'/></method>"
    "<method name='GetAll'><arg type='s'/><arg type='a{sv}' direction='out'/></method>"
    "<signal name='PropertiesChanged'><arg type='s'/><arg type='a{sv}'/><arg type='as'/></signal>"
    "</interface>"
    "<interface name='" ROOT "'><method name='Quit'/><method name='Raise'/>" ROOT_PROPERTIES(DECLARE) "</interface>"
    "<interface name='" PLAYER "'>"
    "<method name='Play'/><method name='Pause'/><method name='PlayPause'/>"
    "<method name='Stop'/><method name='Next'/><method name='Previous'/>"
    "<method name='Seek'><arg type='x'/></method>"
    "<method name='SetPosition'><arg type='o'/><arg type='x'/></method>"
    "<method name='OpenUri'><arg type='s'/></method>"
    "<signal name='Seeked'><arg type='x'/></signal>" PLAYER_PROPERTIES(DECLARE) "</interface></node>";
// clang-format on
#define ENUM(key, sig, mode) PROP_##key,
#define ITEM(key, sig, mode) {#key, sig},
enum property { ROOT_PROPERTIES(ENUM) PLAYER_PROPERTIES(ENUM) };
static const struct {
    const char *name, *type;
} properties[] = {ROOT_PROPERTIES(ITEM) PLAYER_PROPERTIES(ITEM)};
enum { WATCH_BASE = 400, WATCHES = 8 };

struct watch {
    DBusWatch *watch;
    bool armed;
};
struct state {
    bool song, playing, play, seek, next, previous, shuffle, live;
    enum repeat_mode repeat;
    double volume, rate;
    dbus_int64_t duration;
};
struct media {
    struct app *a;
    DBusConnection *bus;
    struct watch watches[WATCHES];
    bool ready, failed;
    dbus_uint32_t hello, claim, names;
    struct state last;
    char track[80], radio_id[24];
    uint64_t serial;
    struct song current;
};

static dbus_int64_t usec(double x) { return x > 0 && x < 9e12 ? (dbus_int64_t)(x * 1e6) : 0; }

static const char *const loops[] = {"None", "Playlist", "Track"};
static struct state state_of(const struct app *a) {
    const struct list *view = &a->tabs[a->tabs[QUEUE].n ? QUEUE : a->page];
    bool live = a->have_song && !strncmp(a->current.id, "ra.", 3);
    bool seeded = live && a->ff && firefox_state(a->ff)->seeded;
    return (struct state){
        .song = a->have_song,
        .playing = a->playing,
        .play = a->have_song || (view->selected >= 0 && view->selected < view->n &&
                                 !view->songs[view->selected].collection[0] &&
                                 (view->songs[view->selected].path || (a->ff && !a->offline))),
        .seek = a->have_song && !a->pending && !live && !a->local.second[0] && usec(a->duration) > 0,
        .next = seeded || queue_step(a, 1, false) >= 0,
        .previous = seeded || queue_step(a, -1, false) >= 0,
        .shuffle = a->shuffle,
        .repeat = a->repeat,
        .volume = a->volume,
        .live = live,
        .rate = !live && a->speed >= .5 && a->speed <= 2 ? a->speed : 1,
        .duration = usec(a->duration)};
}

static bool send_message(struct media *m, DBusMessage *msg, dbus_uint32_t *serial) {
    if (!msg) return false;
    bool ok = dbus_connection_send(m->bus, msg, serial);
    dbus_message_unref(msg);
    return ok;
}

static bool append(DBusMessageIter *it, int type, const void *p) {
    return dbus_message_iter_append_basic(it, type, p);
}
static bool begin(DBusMessageIter *it, int type, const char *sig, DBusMessageIter *sub) {
    return dbus_message_iter_open_container(it, type, sig, sub);
}
static bool end(DBusMessageIter *it, DBusMessageIter *sub) {
    return dbus_message_iter_close_container(it, sub);
}
static bool string(DBusMessageIter *it, const char *s) {
    if (!dbus_validate_utf8(s, NULL)) s = "";
    return append(it, DBUS_TYPE_STRING, &s);
}

static bool meta(DBusMessageIter *array, const char *key, const char *sig, const void *value) {
    DBusMessageIter item, v, artists;
    if (!begin(array, DBUS_TYPE_DICT_ENTRY, NULL, &item) || !string(&item, key) ||
        !begin(&item, DBUS_TYPE_VARIANT, sig, &v))
        return false;
    bool ok;
    if (*sig == 'a')
        ok = begin(&v, DBUS_TYPE_ARRAY, "s", &artists) && string(&artists, value) && end(&v, &artists);
    else if (*sig == 's')
        ok = string(&v, value);
    else
        ok = append(&v, *sig, value);
    return ok && end(&item, &v) && end(array, &item);
}

static bool metadata(struct media *m, DBusMessageIter *it) {
    DBusMessageIter list;
    if (!begin(it, DBUS_TYPE_ARRAY, "{sv}", &list)) return false;
    if (m->last.song) {
        const char *id = m->track;
        if (!meta(&list, "mpris:trackid", "o", &id) ||
            !meta(&list, "xesam:title", "s", m->current.name) ||
            !meta(&list, "xesam:artist", "as", m->current.artist))
            return false;
        if (m->last.duration && !meta(&list, "mpris:length", "x", &m->last.duration)) return false;
        if (*m->current.album && !m->last.live && !meta(&list, "xesam:album", "s", m->current.album))
            return false;
        const char *catalog = m->last.live ? m->radio_id : m->current.id;
        if (!m->current.path && *catalog && strspn(catalog, "0123456789") == strlen(catalog) &&
            strlen(m->a->market) == 2 && strspn(m->a->market, "abcdefghijklmnopqrstuvwxyz") == 2) {
            char url[96];
            snprintf(url, sizeof url, "https://music.apple.com/%s/%s/%s", m->a->market,
                     m->current.video ? "music-video" : "song", catalog);
            if (!meta(&list, "xesam:url", "s", url)) return false;
        }
        if (!strncmp(m->current.art, "https://", 8) && !meta(&list, "mpris:artUrl", "s", m->current.art))
            return false;
    }
    return end(it, &list);
}

static bool value(struct media *m, DBusMessageIter *it, enum property key) {
    const struct state *s = &m->last;
    dbus_bool_t v;
    dbus_int64_t position;
    DBusMessageIter list;
    double rate = 1;
    switch (key) {
    case PROP_Identity:
        return string(it, "Pear Music");
    case PROP_DesktopEntry:
        return string(it, "pear-music");
    case PROP_CanQuit:
    case PROP_CanRaise:
    case PROP_CanControl:
        v = true;
        break;
    case PROP_HasTrackList:
        v = false;
        break;
    case PROP_CanGoNext:
        v = s->next;
        break;
    case PROP_CanGoPrevious:
        v = s->previous;
        break;
    case PROP_Shuffle:
        v = s->shuffle;
        break;
    case PROP_LoopStatus:
        return string(it, loops[s->repeat]);
    case PROP_CanPlay:
        v = s->play;
        break;
    case PROP_CanPause:
        v = s->song;
        break;
    case PROP_CanSeek:
        v = s->seek;
        break;
    case PROP_Volume:
        return append(it, DBUS_TYPE_DOUBLE, &s->volume);
    case PROP_PlaybackStatus:
        return string(it, !s->song ? "Stopped" : s->playing ? "Playing" : "Paused");
    case PROP_Position:
        position = usec(m->a->position);
        return append(it, DBUS_TYPE_INT64, &position);
    case PROP_SupportedUriSchemes: {
        static const char *const schemes[] = {"pear", "cider", "music", "itms", "itmss", "itunes", "https"};
        if (!begin(it, DBUS_TYPE_ARRAY, "s", &list)) return false;
        for (size_t i = 0; i < LEN(schemes); i++)
            if (!string(&list, schemes[i])) return false;
        return end(it, &list);
    }
    case PROP_SupportedMimeTypes:
        return begin(it, DBUS_TYPE_ARRAY, "s", &list) && end(it, &list);
    case PROP_Metadata:
        return metadata(m, it);
    case PROP_Rate:
        return append(it, DBUS_TYPE_DOUBLE, &s->rate);
    case PROP_MinimumRate:
    case PROP_MaximumRate:
        if (!s->live)
            rate = key == PROP_MinimumRate ? playback_rates[0] : playback_rates[LEN(playback_rates) - 1];
        return append(it, DBUS_TYPE_DOUBLE, &rate);
    default:
        return false;
    }
    return append(it, DBUS_TYPE_BOOLEAN, &v);
}

static bool property(struct media *m, DBusMessageIter *it, unsigned key, bool dictionary) {
    DBusMessageIter entry, v;
    if (dictionary &&
        (!begin(it, DBUS_TYPE_DICT_ENTRY, NULL, &entry) || !string(&entry, properties[key].name)))
        return false;
    DBusMessageIter *target = dictionary ? &entry : it;
    if (!begin(target, DBUS_TYPE_VARIANT, properties[key].type, &v) || !value(m, &v, key) ||
        !end(target, &v))
        return false;
    return !dictionary || end(it, &entry);
}

static bool dictionary(struct media *m, DBusMessageIter *it, uint32_t mask) {
    DBusMessageIter list;
    if (!begin(it, DBUS_TYPE_ARRAY, "{sv}", &list)) return false;
    for (unsigned k = 0; k < LEN(properties); k++)
        if ((mask & (1u << k)) && !property(m, &list, k, true)) return false;
    return end(it, &list);
}

void media_publish(struct media *m) {
    if (!m || m->failed) return;
    struct state now = state_of(m->a), old = m->last;
    const struct song *song = &m->a->current;
    const struct ff_state *ff = firefox_state(m->a->ff);
    const char *radio =
        ff && (now.playing || ff->seeded) && !strncmp(song->id, "ra.", 3) && *ff->radio_title ? ff->radio_id : "";
    bool change =
        now.song != old.song ||
        (now.song && (song->path != m->current.path || strcmp(song->id, m->current.id) ||
                      strcmp(radio, m->radio_id) || strcmp(song->name, m->current.name) ||
                      strcmp(song->artist, m->current.artist) || strcmp(song->art, m->current.art) ||
                      strcmp(song->album, m->current.album) || song->video != m->current.video));
    uint32_t mask = 0;
    if (change) {
        m->current = *song;
        COPY(m->radio_id, radio);
        snprintf(m->track, sizeof m->track, PATH "/track/%llu", (unsigned long long)++m->serial);
    }
#define CHANGED(key, expr)                                                                               \
    if (expr) mask |= 1u << PROP_##key
    CHANGED(Metadata, change || now.duration != old.duration);
    CHANGED(PlaybackStatus, now.song != old.song || now.playing != old.playing);
    CHANGED(Volume, now.volume != old.volume);
    CHANGED(Rate, now.rate != old.rate);
    CHANGED(MinimumRate, now.live != old.live);
    CHANGED(MaximumRate, now.live != old.live);
    CHANGED(Shuffle, now.shuffle != old.shuffle);
    CHANGED(LoopStatus, now.repeat != old.repeat);
    CHANGED(CanPlay, now.play != old.play);
    CHANGED(CanPause, now.song != old.song);
    CHANGED(CanSeek, now.seek != old.seek);
    CHANGED(CanGoNext, now.next != old.next);
    CHANGED(CanGoPrevious, now.previous != old.previous);
#undef CHANGED
    m->last = now;
    // The desktop sends headphone and media keys to the player that is
    // playing. Pausing the others when Pear starts keeps those keys here.
    if (now.playing && !old.playing && m->ready && m->a->controls && !m->a->controls->view.share_media_keys)
        send_message(m,
                     dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS,
                                                  "ListNames"),
                     &m->names);
    if (!mask || !m->ready) return;
    DBusMessage *sig = dbus_message_new_signal(PATH, PROPS, "PropertiesChanged");
    if (!sig) return;
    DBusMessageIter it, invalid;
    dbus_message_iter_init_append(sig, &it);
    if (!string(&it, PLAYER) || !dictionary(m, &it, mask) ||
        !begin(&it, DBUS_TYPE_ARRAY, "s", &invalid) || !end(&it, &invalid))
        dbus_message_unref(sig);
    else
        send_message(m, sig, NULL);
}

static const char *properties_call(struct media *m, DBusMessage *msg, DBusMessageIter *reply) {
    bool all = dbus_message_has_member(msg, "GetAll"), set = dbus_message_has_member(msg, "Set");
    if (!all && !set && !dbus_message_has_member(msg, "Get")) return DBUS_ERROR_UNKNOWN_METHOD;
    if (!dbus_message_has_signature(msg, all ? "s" : set ? "ssv" : "ss")) return DBUS_ERROR_INVALID_ARGS;
    DBusMessageIter it;
    const char *iface, *key;
    dbus_message_iter_init(msg, &it);
    dbus_message_iter_get_basic(&it, &iface);
    bool player = !strcmp(iface, PLAYER);
    if (!player && strcmp(iface, ROOT)) return DBUS_ERROR_UNKNOWN_INTERFACE;
    unsigned start = player ? PROP_PlaybackStatus : 0,
             stop = player ? LEN(properties) : PROP_PlaybackStatus;
    if (all) return dictionary(m, reply, (1u << stop) - (1u << start)) ? NULL : DBUS_ERROR_NO_MEMORY;
    dbus_message_iter_next(&it);
    dbus_message_iter_get_basic(&it, &key);
    unsigned index = start;
    while (index < stop && strcmp(properties[index].name, key))
        index++;
    if (index == stop) return DBUS_ERROR_UNKNOWN_PROPERTY;
    if (!set) return property(m, reply, index, false) ? NULL : DBUS_ERROR_NO_MEMORY;
    DBusMessageIter nested;
    dbus_message_iter_next(&it);
    dbus_message_iter_recurse(&it, &nested);
    if (index == PROP_Shuffle) {
        if (dbus_message_iter_get_arg_type(&nested) != DBUS_TYPE_BOOLEAN) return DBUS_ERROR_INVALID_ARGS;
        dbus_bool_t on;
        dbus_message_iter_get_basic(&nested, &on);
        if (!!on != m->a->shuffle) player_action(m->a, SHUFFLE, 0);
        return NULL;
    }
    if (index == PROP_LoopStatus) {
        if (dbus_message_iter_get_arg_type(&nested) != DBUS_TYPE_STRING) return DBUS_ERROR_INVALID_ARGS;
        const char *loop;
        dbus_message_iter_get_basic(&nested, &loop);
        for (unsigned i = 0; i < LEN(loops); ++i) {
            if (strcmp(loops[i], loop)) continue;
            while (m->a->repeat != i)
                player_action(m->a, REPEAT, 0);
            return NULL;
        }
        return DBUS_ERROR_INVALID_ARGS;
    }
    if (index != PROP_Volume && index != PROP_Rate) return DBUS_ERROR_PROPERTY_READ_ONLY;
    if (dbus_message_iter_get_arg_type(&nested) != DBUS_TYPE_DOUBLE) return DBUS_ERROR_INVALID_ARGS;
    double x;
    dbus_message_iter_get_basic(&nested, &x);
    if (!isfinite(x)) return DBUS_ERROR_INVALID_ARGS;
    if (index == PROP_Rate) {
        if (!x) {
            if (m->a->playing) player_action(m->a, PLAY, 0);
            return NULL;
        }
        if (m->last.live) return x == 1 ? NULL : DBUS_ERROR_NOT_SUPPORTED;
        size_t i = 0;
        while (i < LEN(playback_rates) && playback_rates[i] != x)
            ++i;
        if (i == LEN(playback_rates)) return DBUS_ERROR_NOT_SUPPORTED;
        m->a->speed = x;
        m->a->dirty = true;
        local_control(m->a, "speed", x);
        firefox_control(m->a->ff, "speed", x);
        return NULL;
    }
    player_action(m->a, VOLUME, x);
    return NULL;
}

static const char *seek(struct media *m, DBusMessage *msg, bool relative) {
    const char *id;
    dbus_int64_t us;
    if (!dbus_message_has_signature(msg, relative ? "x" : "ox")) return DBUS_ERROR_INVALID_ARGS;
    if (relative) {
        if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_INT64, &us, DBUS_TYPE_INVALID))
            return DBUS_ERROR_INVALID_ARGS;
    } else {
        if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_OBJECT_PATH, &id, DBUS_TYPE_INT64, &us,
                                   DBUS_TYPE_INVALID))
            return DBUS_ERROR_INVALID_ARGS;
        if (strcmp(id, m->track) || us < 0 || us > m->last.duration) return NULL;
    }
    if (!m->last.seek) return NULL;
    double t = (double)us / 1e6 + (relative ? m->a->position : 0);
    if (t > m->a->duration && m->last.next) {
        player_action(m->a, NEXT, 0);
        return NULL;
    }
    t = fmax(0, fmin(t, m->a->duration));
    player_action(m->a, SEEK, t / m->a->duration);
    us = usec(t);
    DBusMessage *sig = dbus_message_new_signal(PATH, PLAYER, "Seeked");
    if (sig) {
        if (dbus_message_append_args(sig, DBUS_TYPE_INT64, &us, DBUS_TYPE_INVALID))
            send_message(m, sig, NULL);
        else
            dbus_message_unref(sig);
    }
    return NULL;
}

static const char *method(struct media *m, DBusMessage *msg, DBusMessageIter *reply) {
    struct app *a = m->a;
    if (!dbus_message_has_path(msg, PATH)) return DBUS_ERROR_UNKNOWN_OBJECT;
    if (dbus_message_has_interface(msg, PROPS)) return properties_call(m, msg, reply);
    if (dbus_message_is_method_call(msg, PLAYER, "Seek")) return seek(m, msg, true);
    if (dbus_message_is_method_call(msg, PLAYER, "SetPosition")) return seek(m, msg, false);
    if (dbus_message_is_method_call(msg, PLAYER, "OpenUri")) {
        const char *uri = NULL;
        if (!dbus_message_has_signature(msg, "s") ||
            !dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &uri, DBUS_TYPE_INVALID))
            return DBUS_ERROR_INVALID_ARGS;
        return deeplink_open(a, uri) ? NULL : DBUS_ERROR_NOT_SUPPORTED;
    }
    if (!dbus_message_has_signature(msg, "")) return DBUS_ERROR_INVALID_ARGS;
    if (dbus_message_is_method_call(msg, INTRO, "Introspect"))
        return string(reply, xml) ? NULL : DBUS_ERROR_NO_MEMORY;
    if (dbus_message_is_method_call(msg, ROOT, "Quit"))
        a->finished = true;
    else if (dbus_message_is_method_call(msg, ROOT, "Raise"))
        pear_window_raise(a);
    else if (dbus_message_is_method_call(msg, PLAYER, "Stop"))
        player_action(a, STOP, 0);
    else if (dbus_message_is_method_call(msg, PLAYER, "Next"))
        player_action(a, NEXT, 0);
    else if (dbus_message_is_method_call(msg, PLAYER, "Previous"))
        player_action(a, PREV, 0);
    else if (dbus_message_is_method_call(msg, PLAYER, "PlayPause")) {
        if (!a->pending && m->last.play) player_action(a, PLAY, 0);
    } else if (dbus_message_is_method_call(msg, PLAYER, "Play")) {
        if (!a->playing && !a->pending && m->last.play) player_action(a, PLAY, 0);
    } else if (dbus_message_is_method_call(msg, PLAYER, "Pause")) {
        if (a->playing && !a->pending) player_action(a, PLAY, 0);
    } else
        return DBUS_ERROR_UNKNOWN_METHOD;
    return NULL;
}

// Hello and RequestName are asynchronous. A second instance never takes
// ownership from an existing player and never queues up to receive commands.
static bool claim_name(struct media *m) {
    DBusMessage *msg = dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS,
                                                    DBUS_INTERFACE_DBUS, "RequestName");
    const char *name = SERVICE;
    dbus_uint32_t flags = DBUS_NAME_FLAG_DO_NOT_QUEUE;
    if (!msg) return false;
    if (!dbus_message_append_args(msg, DBUS_TYPE_STRING, &name, DBUS_TYPE_UINT32, &flags,
                                  DBUS_TYPE_INVALID)) {
        dbus_message_unref(msg);
        return false;
    }
    return send_message(m, msg, &m->claim);
}

// MPRIS Pause leaves a paused or stopped player as it is. Nothing is read
// back, and only names in the MPRIS namespace are called.
static void pause_others(struct media *m, DBusMessage *reply) {
    DBusMessageIter it, list;
    if (!dbus_message_iter_init(reply, &it) || dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_ARRAY) return;
    dbus_message_iter_recurse(&it, &list);
    for (int n = 0; n < 256 && dbus_message_iter_get_arg_type(&list) == DBUS_TYPE_STRING; n++) {
        const char *name;
        dbus_message_iter_get_basic(&list, &name);
        if (!strncmp(name, ROOT ".", sizeof ROOT) && strcmp(name, SERVICE)) {
            DBusMessage *call = dbus_message_new_method_call(name, PATH, PLAYER, "Pause");
            if (call) {
                dbus_message_set_no_reply(call, TRUE);
                send_message(m, call, NULL);
            }
        }
        dbus_message_iter_next(&list);
    }
}
static void dispatch(struct media *m, DBusMessage *msg) {
    if (!m->ready) {
        dbus_uint32_t serial = dbus_message_get_reply_serial(msg);
        if (!serial || !dbus_message_has_sender(msg, DBUS_SERVICE_DBUS)) return;
        if (serial == m->hello) {
            const char *name;
            if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID) ||
                !dbus_bus_set_unique_name(m->bus, name) || !claim_name(m))
                m->failed = true;
        } else if (serial == m->claim) {
            dbus_uint32_t result;
            m->ready = dbus_message_get_args(msg, NULL, DBUS_TYPE_UINT32, &result, DBUS_TYPE_INVALID) &&
                       result == DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER;
            m->failed = !m->ready;
        }
        return;
    }
    if (m->names && dbus_message_get_reply_serial(msg) == m->names &&
        dbus_message_has_sender(msg, DBUS_SERVICE_DBUS)) {
        m->names = 0;
        pause_others(m, msg);
        return;
    }
    if (dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_METHOD_CALL) return;
    DBusMessage *reply = dbus_message_new_method_return(msg);
    if (!reply) return;
    DBusMessageIter it;
    dbus_message_iter_init_append(reply, &it);
    const char *err = method(m, msg, &it);
    if (err) {
        dbus_message_unref(reply);
        reply = dbus_message_new_error(msg, err, "Invalid or unsupported media command");
    }
    if (reply && dbus_message_get_no_reply(msg))
        dbus_message_unref(reply);
    else if (!send_message(m, reply, NULL))
        m->failed = true;
    media_publish(m);
}

// Watch callbacks may run under libdbus' connection lock. They only touch
// watch-local state and the submission ring, never the connection itself.
static bool watch_update(struct media *m, unsigned slot) {
    struct watch *w = m->watches + slot;
    uint64_t tag = WATCH_BASE + slot;
    if (w->armed && !dbus_watch_get_enabled(w->watch)) {
        ring_unwatch(m->a->ring, tag);
        w->armed = false;
    } else if (!w->armed && dbus_watch_get_enabled(w->watch)) {
        unsigned flags = dbus_watch_get_flags(w->watch), mask = 0;
        if (flags & DBUS_WATCH_READABLE) mask |= POLLIN;
        if (flags & DBUS_WATCH_WRITABLE) mask |= POLLOUT;
        // Writable readiness is level-triggered and would otherwise flood
        // the completion queue while the bus is idle.
        w->armed = ring_watch(m->a->ring, dbus_watch_get_unix_fd(w->watch), mask, tag, !(mask & POLLOUT));
        if (!w->armed) return false;
    }
    return true;
}
static dbus_bool_t watch_add(DBusWatch *watch, void *data) {
    struct media *m = data;
    for (unsigned i = 0; i < WATCHES; i++)
        if (!m->watches[i].watch) {
            m->watches[i].watch = watch;
            if (watch_update(m, i)) return TRUE;
            m->watches[i].watch = NULL;
            break;
        }
    return FALSE;
}
static void watch_remove(DBusWatch *watch, void *data) {
    struct media *m = data;
    for (unsigned i = 0; i < WATCHES; i++)
        if (m->watches[i].watch == watch) {
            if (m->watches[i].armed) ring_unwatch(m->a->ring, WATCH_BASE + i);
            m->watches[i] = (struct watch){0};
            return;
        }
}
static void watch_toggle(DBusWatch *watch, void *data) {
    struct media *m = data;
    for (unsigned i = 0; i < WATCHES; i++)
        if (m->watches[i].watch == watch)
            if (!watch_update(m, i)) m->failed = true;
}

static void detach(struct media *m) {
    if (!m->bus) return;
    dbus_connection_set_watch_functions(m->bus, NULL, NULL, NULL, NULL, NULL);
    dbus_connection_close(m->bus);
    dbus_connection_unref(m->bus);
    m->bus = NULL;
}

void media_event(struct media *m, uint64_t tag, int res, bool more) {
    if (!m || !m->bus || tag < WATCH_BASE || tag >= WATCH_BASE + WATCHES) return;
    unsigned i = (unsigned)tag - WATCH_BASE;
    struct watch *w = m->watches + i;
    if (!w->watch || !w->armed) return;
    if (!more) w->armed = false;
    if (res < 0)
        m->failed = true;
    else {
        unsigned flags = 0;
        if (res & POLLIN) flags |= DBUS_WATCH_READABLE;
        if (res & POLLOUT) flags |= DBUS_WATCH_WRITABLE;
        if (res & POLLERR) flags |= DBUS_WATCH_ERROR;
        if (res & POLLHUP) flags |= DBUS_WATCH_HANGUP;
        if (!dbus_watch_handle(w->watch, flags)) m->failed = true;
        DBusMessage *msg;
        while (!m->failed && (msg = dbus_connection_pop_message(m->bus))) {
            dispatch(m, msg);
            dbus_message_unref(msg);
        }
        if (!dbus_connection_get_is_connected(m->bus) || (w->watch && !watch_update(m, i)))
            m->failed = true;
    }
    if (m->failed) detach(m);
}

struct media *media_open(struct app *a) {
    // Never autolaunch a bus, run a subprocess or consult a system bus.
    const char *address = getenv("DBUS_SESSION_BUS_ADDRESS");
    if (!a || !a->ring || !address || strncmp(address, "unix:", 5) || strchr(address, ';')) return NULL;
    struct media *m = mmap(NULL, sizeof *m, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) return NULL;
    m->a = a;
    m->bus = dbus_connection_open_private(address, NULL);
    if (m->bus) {
        dbus_connection_set_exit_on_disconnect(m->bus, FALSE);
        dbus_connection_set_max_message_size(m->bus, 65536);
        dbus_connection_set_max_received_size(m->bus, 262144);
        if (dbus_connection_set_watch_functions(m->bus, watch_add, watch_remove, watch_toggle, m, NULL) &&
            send_message(m,
                         dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS,
                                                      DBUS_INTERFACE_DBUS, "Hello"),
                         &m->hello)) {
            media_publish(m);
            return m;
        }
    }
    media_free(m);
    return NULL;
}

void media_free(struct media *m) {
    if (!m) return;
    detach(m);
    munmap(m, sizeof *m);
}
