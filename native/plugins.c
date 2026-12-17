// SPDX-License-Identifier: GPL-3.0-only
// Format 1 Pear commands are validated data, never executable scripts.
// A plugin pack cannot supply a URL, local file, executable or JavaScript.
#include "app.h"
#include "plugins.h"
#include "tools/desktop.h"
#include <errno.h>
#include <fcntl.h>
#include <jansson.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <wayland-client.h>

extern const char plugins_rehearsal[], plugins_liner[];
enum {
    OPEN_FILE = PLUGINS_START,
    READ_FILE,
    PASTE,
    TIMEOUT,
    WAIT_PASTE,
    SEND_FIRST,
    MAX_PACK = 16384,
    MAX_FILE = 512 * 1024
};
struct plugins {
    struct area memory;
    struct plugin_pack packs[14];
    int count, fd, file;
    size_t used;
    struct wl_data_device_manager *manager;
    struct wl_data_device *device;
    struct wl_data_source *source;
    struct wl_seat *seat;
    struct wl_data_offer *offer, *pending;
    const char *mime, *pending_mime;
    void (*completion)(struct app *, const char *);
    char paste[8193];
    bool json_paste;
    int input_fd;
    size_t pasted;
    bool reading, expired;
    uint32_t serial;
    char clipboard[4096];
    char input[MAX_FILE + 1];
};

static const char *field(json_t *obj, const char *key) {
    const char *s = json_string_value(json_object_get(obj, key));
    return s ? s : "";
}

static bool fields(json_t *object, const char *const names[], size_t count) {
    if (!json_is_object(object)) return false;
    const char *key;
    json_t *item;
    json_object_foreach(object, key, item) {
        size_t i = 0;
        while (i < count && strcmp(names[i], key))
            ++i;
        if (i == count) return false;
    }
    return true;
}

static bool space(unsigned c) {
    return c == 32 || c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200a) || c == 0x2028 ||
           c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000;
}

// Jansson has already checked UTF-8 structure. Count UTF-16 code units like
// the desktop parser, reject controls, formatting marks and bidi overrides.
static bool plain(const char *s, unsigned limit) {
    const unsigned char *p = (const unsigned char *)s;
    unsigned length = 0;
    bool trailing = false;
    while (*p) {
        unsigned c = *p++;
        if (c >= 128) {
            c &= c < 224 ? 31 : c < 240 ? 15 : 7;
            while ((*p & 192) == 128)
                c = c * 64 + (*p++ & 63);
        }
        trailing = space(c);
        if ((!length && trailing) || c < 32 || (c >= 127 && c <= 159) || c == 0xad ||
            (c >= 0x600 && c <= 0x605) || c == 0x61c || c == 0x6dd || c == 0x70f || c == 0x890 ||
            c == 0x891 || c == 0x8e2 || c == 0x180e || (c >= 0x200b && c <= 0x200f) ||
            (c >= 0x2028 && c <= 0x202e) || (c >= 0x2060 && c <= 0x206f) || c == 0xfeff ||
            (c >= 0xfff9 && c <= 0xfffb) || c == 0x110bd || c == 0x110cd ||
            (c >= 0x13430 && c <= 0x1343f) || (c >= 0x1bca0 && c <= 0x1bca3) ||
            (c >= 0x1d173 && c <= 0x1d17a) || c == 0xe0001 || (c >= 0xe0020 && c <= 0xe007f))
            return false;
        length += c >= 0x10000 ? 2 : 1;
        if (length > limit) return false;
    }
    return length && !trailing;
}

static const char *const keys[] = {"{title}", "{artist}", "{album}", "{time}", "{url}"};
static int token(const char *s) {
    for (size_t i = 0; i < LEN(keys); ++i)
        if (!strncmp(s, keys[i], strlen(keys[i]))) return (int)i;
    return -1;
}
static bool template_ok(const char *s) {
    if (!plain(s, 180)) return false;
    while (*s) {
        if (*s == '}') return false;
        if (*s == '{') {
            int id = token(s);
            if (id < 0) return false;
            s += strlen(keys[id]);
        } else
            ++s;
    }
    return true;
}

static bool parse_item(struct plugin_item *out, json_t *obj) {
    const char *const names[] = {"title", "action", "value", "text"};
    const char *title = field(obj, "title"), *action = field(obj, "action");
    if (!fields(obj, names, LEN(names)) || !plain(title, 48)) return false;
    json_t *value = json_object_get(obj, "value"), *text = json_object_get(obj, "text");
    if (json_is_null(value)) value = NULL;
    if (json_is_null(text)) text = NULL;
    if ((value && !json_is_number(value)) || (text && strcmp(action, "copy"))) return false;
    double n = json_number_value(value);
    if (!strcmp(action, "seek")) {
        if (n < -120 || n > 120 || !n || trunc(n) != n) return false;
    } else if (!strcmp(action, "sleep")) {
        if (n < 1 || n > 180 || trunc(n) != n) return false;
    } else if (!strcmp(action, "speed")) {
        size_t i = 0;
        while (i < LEN(playback_rates) && playback_rates[i] != n)
            ++i;
        if (i == LEN(playback_rates)) return false;
    } else if (value)
        return false;
    else if (!strcmp(action, "copy")) {
        if (!template_ok(field(obj, "text"))) return false;
    } else if (strcmp(action, "artist") && strcmp(action, "album") && strcmp(action, "mark") &&
               strcmp(action, "loop") && strcmp(action, "clear"))
        return false;
    COPY(out->title, title);
    COPY(out->action, action);
    COPY(out->text, field(obj, "text"));
    out->value = n;
    return true;
}

static bool append_pack(struct plugins *p, json_t *obj) {
    const char *const names[] = {"format", "id", "name", "description", "commands"};
    const char *id = field(obj, "id"), *name = field(obj, "name"), *desc = field(obj, "description");
    json_t *commands = json_object_get(obj, "commands");
    if (p->count >= (int)LEN(p->packs) || !fields(obj, names, LEN(names)) ||
        json_integer_value(json_object_get(obj, "format")) != 1 || *id < 'a' || *id > 'z' ||
        strlen(id) > 40 || strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789-") != strlen(id) ||
        !plain(name, 36) || !plain(desc, 150) || !json_array_size(commands) ||
        json_array_size(commands) > 12 || json_dumpb(obj, NULL, 0, JSON_COMPACT) > MAX_PACK)
        return false;
    for (int i = 0; i < p->count; ++i)
        if (!strcmp(id, p->packs[i].id)) return false;
    struct plugin_pack *pack = &p->packs[p->count];
    for (size_t i = 0; i < json_array_size(commands); ++i) {
        if (!parse_item(&pack->commands[i], json_array_get(commands, i))) return false;
        for (size_t j = 0; j < i; ++j)
            if (!strcasecmp(pack->commands[i].title, pack->commands[j].title)) return false;
    }
    COPY(pack->id, id);
    COPY(pack->name, name);
    COPY(pack->description, desc);
    pack->count = (int)json_array_size(commands);
    pack->enabled = true;
    ++p->count;
    return true;
}

static void parse(struct plugins *p, const char *data, size_t size, bool prefs) {
    if (size >= 3 && !memcmp(data, "\xef\xbb\xbf", 3)) {
        data += 3;
        size -= 3;
    }
    json_t *root = json_loadb(data, size, JSON_REJECT_DUPLICATES, NULL);
    json_t *array = prefs ? json_object_get(root, "commandPlugins") : root;
    if (!prefs && json_is_object(root) && size <= MAX_PACK) append_pack(p, root);
    for (size_t i = 0; i < json_array_size(array) && i < 12; ++i)
        append_pack(p, json_array_get(array, i));
    if (prefs) {
        json_t *flags = json_object_get(root, "pluginEnabled");
        for (int i = 0; i < p->count; ++i)
            if (json_is_false(json_object_get(flags, p->packs[i].id))) p->packs[i].enabled = false;
    }
    json_decref(root);
}

static void next_file(struct app *a) {
    struct plugins *p = a->plugins;
    if (p->fd >= 0) {
        if (!ring_close_fd(a->ring, p->fd)) close(p->fd);
        p->fd = -1;
    }
    memset(p->input, 0, p->used);
    p->used = 0;
    while (++p->file <= 2) {
        char path[PATH_MAX];
        int n;
        if (p->file == 1) {
            const char *cfg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
            if (cfg && *cfg == '/')
                n = snprintf(path, sizeof path, "%s/pear-music/preferences.json", cfg);
            else if (home && *home == '/')
                n = snprintf(path, sizeof path, "%s/.config/pear-music/preferences.json", home);
            else
                continue;
        } else {
            if (*a->root != '/') continue;
            n = snprintf(path, sizeof path, "%s/command-plugins.json", a->root);
        }
        if (n > 0 && (size_t)n < sizeof path && ring_open_local(a->ring, path, false, OPEN_FILE)) return;
    }
}

bool plugins_open(struct app *a) {
    if (a->plugins) return true;
    struct area mem = area_new(sizeof(struct plugins), true);
    if (!mem.base) return false;
    struct plugins *p = a->plugins = mem.base;
    p->memory = mem;
    p->fd = -1;
    p->input_fd = -1;
    parse(p, plugins_rehearsal, strlen(plugins_rehearsal), false);
    parse(p, plugins_liner, strlen(plugins_liner), false);
    if (!a->guest && !a->native_test && a->ring) next_file(a);
    return p->count == 2;
}

static void paste_event(struct app *, uint64_t, int);
void plugins_event(struct app *a, uint64_t tag, int result) {
    struct plugins *p = a->plugins;
    if (p && (tag == PASTE || tag == TIMEOUT || tag == WAIT_PASTE)) {
        paste_event(a, tag, result);
        return;
    }
    if (!p || (tag != READ_FILE && tag != OPEN_FILE)) return;
    if (tag == OPEN_FILE)
        p->fd = result;
    else if (result > 0)
        p->used += (size_t)result;
    else if (!result && p->used) {
        parse(p, p->input, p->used, p->file == 1);
        a->dirty = true;
    }
    if (result >= 0 && (tag == OPEN_FILE || result > 0) && p->used <= MAX_FILE &&
        ring_read_fd(a->ring, p->fd, p->input + p->used, sizeof p->input - p->used, READ_FILE))
        return;
    next_file(a);
}

int plugins_count(const struct app *a) { return a->plugins ? a->plugins->count : 0; }
const struct plugin_pack *plugins_get(const struct app *a, int i) {
    return i >= 0 && i < plugins_count(a) ? &a->plugins->packs[i] : NULL;
}

bool plugin_render(const struct app *a, const struct plugin_item *c, char *dst, size_t cap) {
    if (!a->have_song || !c || strcmp(c->action, "copy") || !dst || !cap || !*a->current.name)
        return false;
    const struct song *s = &a->current;
    char stamp[24], url[96] = "";
    int t = a->position >= 0 && a->position < 1e9 ? (int)a->position : 0;
    snprintf(stamp, sizeof stamp, "%d:%02d", t / 60, t % 60);
    if (!s->path && !s->video && *s->id && strspn(s->id, "0123456789") == strlen(s->id) &&
        strlen(a->market) == 2 && strspn(a->market, "abcdefghijklmnopqrstuvwxyz") == 2)
        snprintf(url, sizeof url, "https://music.apple.com/%s/song/%s", a->market, s->id);
    const char *values[] = {s->name, s->artist, s->album, stamp, url};
    size_t used = 0;
    for (const char *p = c->text; *p;) {
        if (*p != '{') {
            if (used + 1 >= cap) return false;
            dst[used++] = *p++;
        } else {
            int i = token(p);
            if (i < 0 || (i == 4 && !*url)) return false;
            size_t n = strlen(values[i]);
            if (n >= cap - used) return false;
            memcpy(dst + used, values[i], n);
            used += n;
            p += strlen(keys[i]);
        }
    }
    dst[used] = 0;
    return used > 0;
}

// Bind version 2. Observe MIME names only until a user asks for a paste.
// This client never requests a file list, drag contents or HTML.
static const char utf8[] = "text/plain;charset=utf-8", plain_text[] = "text/plain";
static void offer_type(void *arg, struct wl_data_offer *offer, const char *mime) {
    struct plugins *p = arg;
    if (offer != p->pending) return;
    if (!strcmp(mime, utf8)) p->pending_mime = utf8;
    if (!p->pending_mime && !strcmp(mime, plain_text)) p->pending_mime = plain_text;
}
static const struct wl_data_offer_listener types = {.offer = offer_type};
static void offer_new(void *arg, struct wl_data_device *device, struct wl_data_offer *offer) {
    (void)device;
    struct plugins *p = arg;
    p->pending = offer;
    p->pending_mime = NULL;
    wl_data_offer_add_listener(offer, &types, p);
}
static void selection(void *arg, struct wl_data_device *device, struct wl_data_offer *offer) {
    (void)device;
    struct plugins *p = arg;
    if (p->offer) wl_data_offer_destroy(p->offer);
    p->offer = offer;
    p->mime = offer && offer == p->pending ? p->pending_mime : NULL;
    p->pending = NULL;
}
static void ignore_drag(void *arg, struct wl_data_device *device, uint32_t serial,
                        struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y,
                        struct wl_data_offer *offer) {
    (void)device;
    (void)serial;
    (void)surface;
    (void)x;
    (void)y;
    struct plugins *p = arg;
    if (offer) wl_data_offer_destroy(offer);
    p->pending = NULL;
}
static void ignore_move(void *arg, struct wl_data_device *device, uint32_t t, wl_fixed_t x,
                        wl_fixed_t y) {
    (void)arg;
    (void)device;
    (void)t;
    (void)x;
    (void)y;
}
static void ignore_device(void *arg, struct wl_data_device *device) {
    (void)arg;
    (void)device;
}
static const struct wl_data_device_listener device_listener = {.data_offer = offer_new,
                                                               .selection = selection,
                                                               .enter = ignore_drag,
                                                               .leave = ignore_device,
                                                               .motion = ignore_move,
                                                               .drop = ignore_device};

void plugins_global(struct app *a, struct wl_registry *r, uint32_t name, const char *type,
                    uint32_t version) {
    struct plugins *p = a->plugins;
    if (p && !p->manager && version >= 2 && !strcmp(type, "wl_data_device_manager"))
        p->manager = wl_registry_bind(r, name, &wl_data_device_manager_interface, 2);
}
void plugins_serial(struct app *a, struct wl_seat *seat, uint32_t serial) {
    struct plugins *p = a->plugins;
    if (!p || !p->manager || !seat || a->guest) return;
    p->serial = serial;
    if (!p->device) {
        p->seat = seat;
        p->device = wl_data_device_manager_get_data_device(p->manager, seat);
        if (p->device) wl_data_device_add_listener(p->device, &device_listener, p);
    }
}

static void target(void *arg, struct wl_data_source *source, const char *mime) {
    (void)arg;
    (void)source;
    (void)mime;
}
static void cancelled(void *arg, struct wl_data_source *source) {
    struct app *a = arg;
    struct plugins *p = a->plugins;
    if (p->source == source) {
        p->source = NULL;
        memset(p->clipboard, 0, sizeof p->clipboard);
    }
    wl_data_source_destroy(source);
}
static void send_text(void *arg, struct wl_data_source *source, const char *mime, int32_t fd) {
    struct app *a = arg;
    struct plugins *p = a->plugins;
    if (p->source == source && (!strcmp(mime, utf8) || !strcmp(mime, plain_text))) {
        // Each <= 4095-byte write fits in PIPE_BUF. The ring owns both a
        // copy and a fixed reference to the fd, including after close.
        for (unsigned tag = SEND_FIRST; tag < PLUGINS_END; ++tag)
            if (ring_write_fd(a->ring, fd, p->clipboard, strlen(p->clipboard), tag) || errno != EEXIST)
                break;
    }
    close(fd);
}
static const struct wl_data_source_listener source_listener = {
    .target = target, .send = send_text, .cancelled = cancelled};

bool plugin_copy(struct app *a, const struct plugin_item *item) {
    char out[sizeof a->plugins->clipboard];
    return plugin_render(a, item, out, sizeof out) && clipboard_copy(a, out);
}
bool clipboard_copy(struct app *a, const char *out) {
    struct plugins *p = a->plugins;
    if (!p || !p->device || !p->serial || a->guest || !out || !*out || strlen(out) >= sizeof p->clipboard)
        return false;
    struct wl_data_source *source = wl_data_device_manager_create_data_source(p->manager);
    if (!source) return false;
    wl_data_source_add_listener(source, &source_listener, a);
    wl_data_source_offer(source, utf8);
    wl_data_source_offer(source, plain_text);
    wl_data_device_set_selection(p->device, source, p->serial);
    if (p->source) wl_data_source_destroy(p->source);
    p->source = source;
    COPY(p->clipboard, out);
    return true;
}

static bool paste_wait(struct app *a) {
    struct plugins *p = a->plugins;
    return p->pasted < sizeof p->paste && ring_watch(a->ring, p->input_fd, POLLIN, WAIT_PASTE, false);
}
bool plugin_paste(struct app *a, void (*completion)(struct app *, const char *)) {
    struct plugins *p = a->plugins;
    if (!p || !p->device || !p->serial || !p->offer || !p->mime || a->guest || !completion ||
        p->completion)
        return false;
    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC)) return false;
    p->input_fd = pipefd[0];
    p->pasted = 0;
    p->json_paste = false;
    p->reading = p->expired = false;
    if (!ring_timeout(a->ring, 3000, TIMEOUT, false) || !paste_wait(a)) {
        ring_unwatch(a->ring, TIMEOUT);
        close(pipefd[0]);
        close(pipefd[1]);
        p->input_fd = -1;
        return false;
    }
    p->completion = completion;
    wl_data_offer_receive(p->offer, p->mime, pipefd[1]);
    close(pipefd[1]);
    return true;
}
bool plugin_paste_json(struct app *a, void (*completion)(struct app *, const char *)) {
    if (!plugin_paste(a, completion)) return false;
    a->plugins->json_paste = true;
    return true;
}
static void paste_event(struct app *a, uint64_t tag, int result) {
    struct plugins *p = a->plugins;
    if (!p->completion) return;
    // We own the pipe's only read end. Once ready it can return data or EOF.
    // A timeout must not recycle a buffer that the kernel can still write.
    if (tag == TIMEOUT) {
        p->expired = true;
        if (p->reading) return;
        ring_unwatch(a->ring, WAIT_PASTE);
    } else if (tag == WAIT_PASTE && result > 0) {
        p->reading =
            ring_read_fd(a->ring, p->input_fd, p->paste + p->pasted, sizeof p->paste - p->pasted, PASTE);
        if (p->reading) return;
    } else if (tag == PASTE && !p->expired && result > 0) {
        p->reading = false;
        p->pasted += result;
        if (paste_wait(a)) return;
    }
    bool ok = !p->expired && tag == PASTE && !result && p->pasted && p->pasted < sizeof p->paste;
    if (!p->expired) ring_unwatch(a->ring, TIMEOUT);
    close(p->input_fd);
    p->input_fd = -1;
    if (ok && p->json_paste) {
        // Only explicit settings import accepts multiline clipboard JSON.
        json_t *root = json_loadb(p->paste, p->pasted, JSON_REJECT_DUPLICATES, NULL);
        p->pasted = json_is_object(root)
                        ? json_dumpb(root, p->paste, sizeof p->paste - 1, JSON_COMPACT)
                        : 0;
        ok = p->pasted && p->pasted < sizeof p->paste;
        json_decref(root);
    }
    if (ok) {
        p->paste[p->pasted] = 0;
        // A validated single line is inserted as text only, never submitted.
        json_t *s = json_stringn(p->paste, p->pasted);
        ok = s && strlen(p->paste) == p->pasted && plain(p->paste, sizeof p->paste - 1);
        json_decref(s);
    }
    void (*done)(struct app *, const char *) = p->completion;
    p->completion = NULL;
    done(a, ok ? p->paste : NULL);
    memset(p->paste, 0, sizeof p->paste);
}
void plugins_wayland_close(struct app *a) {
    struct plugins *p = a->plugins;
    if (!p) return;
    if (p->pending) wl_data_offer_destroy(p->pending);
    if (p->offer) wl_data_offer_destroy(p->offer);
    if (p->source) wl_data_source_destroy(p->source);
    if (p->device) wl_data_device_release(p->device);
    if (p->manager) wl_data_device_manager_destroy(p->manager);
    p->offer = p->pending = NULL;
    p->source = NULL;
    p->device = NULL;
    p->manager = NULL;
}
void plugins_close(struct app *a) {
    struct plugins *p = a->plugins;
    if (!p) return;
    if (p->fd >= 0) close(p->fd);
    if (p->input_fd >= 0) close(p->input_fd);
    struct area memory = p->memory;
    a->plugins = NULL;
    area_free(&memory);
}
