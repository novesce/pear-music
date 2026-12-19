// SPDX-License-Identifier: GPL-3.0-only
// Read-only package validation and translation of static PluginKit commands.
// Runtime code is handed off separately on explicit request in cider_runtime.c.
#include "app.h"
#include "cider_internal.h"
#include <openssl/evp.h>
#include "tools/desktop.h"
#include <ctype.h>
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <zlib.h>

enum { OPEN = CIDER_START, READ, SCAN, MAX_JS = 4 * MIB, MAX_ZIP = 40 * MIB, MAX_MANIFEST = 65536 };
static bool suffix(const char *s, const char *ext) {
    size_t n = strlen(s), m = strlen(ext);
    return n >= m && !strcasecmp(s + n - m, ext);
}
static bool script(const char *name) {
    return suffix(name, ".js") || suffix(name, ".mjs");
}

// Lex one token at a time. String contents and comments cannot register
// actions. Unsupported expressions fail closed without hiding later menus.
struct token {
    const char *p;
    size_t len;
};
struct lexer {
    const char *p;
    struct token cur;
    struct token player_alias, menu_alias;
};
static bool eq(struct token t, const char *s) {
    return t.len == strlen(s) && !memcmp(t.p, s, t.len);
}
static bool ident(unsigned char c) {
    return isalnum(c) || c == '$' || c == '_';
}
static void advance(struct lexer *l) {
    const char *p = l->p;
    for (;;) {
        while (isspace((unsigned char)*p))
            p++;
        if (*p != '/') break;
        if (p[1] == '/')
            p += strcspn(p, "\r\n");
        else if (p[1] == '*') {
            const char *q = strstr(p + 2, "*/");
            p = q ? q + 2 : p + strlen(p);
        } else
            break;
    }
    const char *start = p;
    if (*p == '\'' || *p == '"' || *p == 96) {
        char quote = *p++;
        while (*p && *p != quote) {
            if (*p == '\\' && p[1]) ++p;
            ++p;
        }
        if (*p) ++p;
    } else if (ident(*p)) {
        while (ident(*p))
            ++p;
        if (isdigit((unsigned char)*start) && *p == '.' && isdigit((unsigned char)p[1])) {
            ++p;
            while (isdigit((unsigned char)*p))
                ++p;
        }
    } else if (*p)
        ++p;
    l->cur = (struct token){start, (size_t)(p - start)};
    l->p = p;
}
static bool accept(struct lexer *l, const char *s) {
    if (!eq(l->cur, s)) return false;
    advance(l);
    return true;
}
static bool alias(struct lexer *l, struct token name) {
    if (!name.len || name.len != l->cur.len || memcmp(l->cur.p, name.p, name.len)) return false;
    advance(l);
    return true;
}
static bool quoted(struct token t) {
    return t.len >= 2 && (*t.p == '\'' || *t.p == '"') && t.p[t.len - 1] == *t.p;
}
static bool key(struct lexer *l, const char *name) {
    struct token t = l->cur;
    if (quoted(t)) {
        t.p++;
        t.len -= 2;
    }
    if (!eq(t, name)) return false;
    advance(l);
    return true;
}
// Named imports may be shortened by the plugin's bundler. Only recognize
// explicit aliases from PluginKit. No module resolution or filesystem lookup.
static void imports(struct lexer *l) {
    struct lexer t = *l;
    if (!accept(&t, "{")) return;
    for (int i = 0; i < 64 && t.cur.len; ++i) {
        if (accept(&t, "}")) {
            if (accept(&t, "from") && key(&t, "@ciderapp/pluginkit")) *l = t;
            return;
        }
        struct token original = t.cur;
        advance(&t);
        if (accept(&t, "as") && t.cur.len && ident(*t.cur.p)) {
            if (eq(original, "AppleMusic")) t.player_alias = t.cur;
            if (eq(original, "addMainMenuEntry")) t.menu_alias = t.cur;
            advance(&t);
        }
        if (!accept(&t, ",") && !eq(t.cur, "}")) return;
    }
}
static bool number(struct lexer *l, double *v) {
    if (!l->cur.len || l->cur.len > 6 || !isdigit((unsigned char)*l->cur.p)) return false;
    char *end;
    *v = strtod(l->cur.p, &end);
    if (end != l->cur.p + l->cur.len || !isfinite(*v)) return false;
    advance(l);
    return true;
}
static bool dot(struct lexer *l) {
    accept(l, "?");
    return accept(l, ".");
}
static bool receiver(struct lexer *l) {
    if (accept(l, "useMusicKit")) return accept(l, "(") && accept(l, ")") && dot(l);
    if (accept(l, "window") && !dot(l)) return false;
    if (accept(l, "__PLUGINSYS__"))
        return dot(l) && accept(l, "Stores") && dot(l) && accept(l, "appleMusicStore") && dot(l);
    return (alias(l, l->player_alias) || accept(l, "player") || accept(l, "AppleMusic") ||
            accept(l, "appleMusicStore") || accept(l, "music") || accept(l, "store")) &&
           dot(l);
}
static bool attr(struct lexer *l) {
    return receiver(l) && accept(l, "nowPlayingItem") && dot(l) && accept(l, "attributes");
}
static int property(struct lexer *l, bool alias) {
    if (!(alias && accept(l, "song")) && !attr(l)) return -1;
    if (!dot(l)) return -1;
    if (accept(l, "name")) return 0;
    if (accept(l, "artistName")) return 1;
    if (accept(l, "albumName")) return 2;
    if (accept(l, "url")) return 3;
    return -1;
}
static bool clipboard(struct lexer *l, struct plugin_item *item, bool alias) {
    if (!dot(l) || !accept(l, "clipboard") || !dot(l) || !accept(l, "writeText") || !accept(l, "("))
        return false;
    int index = property(l, alias);
    if (index < 0) return false;
    static const char *const titles[] = {"Copy track title", "Copy artist", "Copy album",
                                         "Copy song link"};
    static const char *const templates[] = {"{title}", "{artist}", "{album}", "{url}"};
    COPY(item->action, "copy");
    COPY(item->title, titles[index]);
    COPY(item->text, templates[index]);
    if (accept(l, "+")) {
        if (!quoted(l->cur) || l->cur.len > 12 || index > 1) return false;
        advance(l);
        if (!accept(l, "+") || property(l, alias) != 1 - index) return false;
        COPY(item->title, index ? "Copy artist and track" : "Copy track and artist");
        COPY(item->text, index ? "{artist} — {title}" : "{title} · {artist}");
    }
    return accept(l, ")");
}
static bool method(struct lexer *l, struct plugin_item *item) {
    static const struct {
        const char *name, *action, *title;
    } methods[] = {{"play", "play", "Play"},
                   {"pause", "pause", "Pause"},
                   {"playpause", "toggle", "Play or pause"},
                   {"playPause", "toggle", "Play or pause"},
                   {"next", "next", "Next track"},
                   {"previous", "prev", "Previous track"},
                   {"skipToNext", "next", "Next track"},
                   {"skipToPrevious", "prev", "Previous track"},
                   {"skipToNextItem", "next", "Next track"},
                   {"skipToPreviousItem", "prev", "Previous track"}};
    for (size_t i = 0; i < LEN(methods); ++i)
        if (accept(l, methods[i].name)) {
            COPY(item->title, methods[i].title);
            COPY(item->action, methods[i].action);
            return accept(l, "(") && accept(l, ")");
        }
    bool call = accept(l, "setPlaybackRate");
    if (call || accept(l, "playbackRate")) {
        if (!accept(l, call ? "(" : "=") || !number(l, &item->value) || (call && !accept(l, ")")))
            return false;
        for (size_t i = 0; i < LEN(playback_rates); ++i)
            if (item->value == playback_rates[i]) {
                COPY(item->action, "speed");
                snprintf(item->title, sizeof item->title, "Set speed to %g×", item->value);
                return true;
            }
        return false;
    }
    bool seek = accept(l, "seekToTime");
    if (seek) {
        if (!accept(l, "(") || !receiver(l) ||
            !(accept(l, "currentPlaybackTime") || accept(l, "currentTime")))
            return false;
    } else if (!accept(l, "currentTime"))
        return false;
    bool clamped = !seek && accept(l, "=");
    if (clamped &&
        !(accept(l, "Math") && dot(l) && accept(l, "max") && accept(l, "(") && accept(l, "0") &&
          accept(l, ",") && accept(l, "audio") && dot(l) && accept(l, "currentTime")))
        return false;
    bool back = accept(l, "-");
    if ((!back && !accept(l, "+")) || (!clamped && !seek && !accept(l, "=")) ||
        !number(l, &item->value) || item->value < 1 || item->value > 120 ||
        trunc(item->value) != item->value || ((clamped || seek) && !accept(l, ")")))
        return false;
    COPY(item->action, "seek");
    snprintf(item->title, sizeof item->title, "%s %.0f seconds", back ? "Replay" : "Skip", item->value);
    if (back) item->value = -item->value;
    return true;
}
static bool callback(struct lexer *l, struct plugin_item *item) {
    bool arrow = accept(l, ":");
    accept(l, "async");
    if (arrow && accept(l, "function")) arrow = false;
    if (!accept(l, "(") || !accept(l, ")") || (arrow && !(accept(l, "=") && accept(l, ">"))))
        return false;
    bool block = accept(l, "{");
    if (!arrow && !block) return false;
    bool audio = false, song = false;
    if (block && accept(l, "const")) {
        if (accept(l, "audio")) {
            if (!accept(l, "=") || !receiver(l) || !accept(l, "audioElement")) return false;
            audio = true;
        } else if (accept(l, "song")) {
            if (!accept(l, "=") || !attr(l)) return false;
            song = true;
        } else
            return false;
        accept(l, ";");
        if (song && accept(l, "if") && !(accept(l, "(") && accept(l, "song") && accept(l, ")")))
            return false;
    }
    if (block) accept(l, "return");
    accept(l, "await");
    if (accept(l, "navigator")) {
        if (!clipboard(l, item, song)) return false;
    } else {
        if (audio) {
            if (!accept(l, "audio") || !dot(l)) return false;
        } else {
            if (!receiver(l)) return false;
            if (accept(l, "audioElement") && !dot(l)) return false;
        }
        if (!method(l, item)) return false;
    }
    if (!block) return true;
    accept(l, ";");
    return accept(l, "}");
}
static bool menu(struct lexer *l, struct plugin_item *item) {
    if (!accept(l, "(") || !accept(l, "{")) return false;
    bool label = false, click = false;
    for (int n = 0; n < 5; ++n) {
        if (accept(l, "}")) return click && label && accept(l, ")");
        if (key(l, "onClick")) {
            if (click || !callback(l, item)) return false;
            click = true;
        } else {
            if (key(l, "label")) {
                if (label) return false;
                label = true;
            } else if (!key(l, "icon") && !key(l, "id"))
                return false;
            if (!accept(l, ":") || !quoted(l->cur)) return false;
            advance(l);
        }
        if (!accept(l, ",") && !eq(l->cur, "}")) return false;
    }
    return false;
}
static bool translate(struct plugin_pack *pack, const char *js, size_t size) {
    if (!size || size > MAX_JS || memchr(js, 0, size)) return false;
    json_t *valid = json_stringn(js, size);
    if (!valid) return false;
    json_decref(valid);
    struct lexer l = {.p = js};
    advance(&l);
    for (int attempts = 0; l.cur.len && attempts < 128 && pack->count < (int)LEN(pack->commands);) {
        if (accept(&l, "import")) {
            imports(&l);
            continue;
        }
        if (!alias(&l, l.menu_alias) && !accept(&l, "addMainMenuEntry") && !accept(&l, "addMenuItem")) {
            advance(&l);
            continue;
        }
        ++attempts;
        struct plugin_item item = {0};
        if (!menu(&l, &item)) continue;
        int i = 0;
        while (i < pack->count && strcmp(pack->commands[i].title, item.title))
            ++i;
        if (i == pack->count) pack->commands[pack->count++] = item;
    }
    COPY(pack->id, "cider");
    COPY(pack->name, "Cider commands");
    COPY(pack->description, "Recognized native actions. No plugin code runs.");
    return pack->enabled = pack->count > 0;
}

// Read only a small, ordinary ZIP's manifest and declared script in memory.
// Asset paths are never extracted, opened or passed to another process.
struct entry {
    char name[513];
    const unsigned char *data;
    unsigned method, bytes, size, crc;
};
static unsigned u16(const unsigned char *p) {
    return p[0] | (unsigned)p[1] << 8;
}
static unsigned u32(const unsigned char *p) {
    return u16(p) | u16(p + 2) << 16;
}
static bool safe_path(const char *path) {
    unsigned depth = 0;
    for (const char *s = path; *s;) {
        size_t n = strcspn(s, "/");
        if (!n || n > 240 || ++depth > 16 || *s == '.' || *s == ' ' || s[n - 1] == '.' ||
            s[n - 1] == ' ')
            return false;
        for (size_t i = 0; i < n; ++i)
            if ((unsigned char)s[i] < 32 || (unsigned char)s[i] >= 127 || strchr("\\:?#%", s[i]))
                return false;
        s += n;
        if (*s) ++s;
    }
    return *path;
}
static bool unpack(const struct entry *f, char *dst, unsigned limit) {
    if (!f->size || f->size > limit) return false;
    if (!f->method)
        memcpy(dst, f->data, f->size);
    else {
        z_stream z = {.next_in = (unsigned char *)f->data,
                      .avail_in = f->bytes,
                      .next_out = (unsigned char *)dst,
                      .avail_out = f->size + 1};
        if (inflateInit2(&z, -MAX_WBITS) != Z_OK) return false;
        int result = inflate(&z, Z_FINISH);
        int end = inflateEnd(&z);
        if (end != Z_OK || result != Z_STREAM_END || z.total_in != f->bytes || z.total_out != f->size)
            return false;
    }
    dst[f->size] = 0;
    return !memchr(dst, 0, f->size) && crc32(0, (unsigned char *)dst, f->size) == f->crc;
}
static char *clean(char *s) {
    s += strspn(s, " \t\r");
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1]))
        s[--n] = 0;
    if (n > 1 && (*s == '\'' || *s == '"') && s[n - 1] == *s) {
        s[n - 1] = 0;
        ++s;
    }
    return s;
}
static bool label(char *dst, size_t cap, const char *s) {
    if (!s || !*s) return false;
    json_t *valid = json_string(s);
    if (!valid) return false;
    json_decref(valid);
    if (!cider_valid_text(s, 481)) return false;
    copy_text(dst, cap, s);
    return true;
}

bool cider_valid_id(const char *id) {
    if (!id || !*id) return false;
    size_t len = strlen(id);
    if (len > 128 || *id == '.' || id[len - 1] == '.' || strstr(id, "..")) return false;
    return strspn(id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") == len;
}

static bool manifest(struct cider_slot *p, char *data, char *out) {
    const char *id = NULL, *name = NULL, *main = NULL, *version = NULL;
    json_t *root = NULL;
    if (!strncmp(data, "\xef\xbb\xbf", 3)) data += 3;
    data += strspn(data, " \t\r\n");
    if (*data == '{') {
        root = json_loads(data, JSON_REJECT_DUPLICATES, NULL);
        if (!json_is_object(root)) {
            json_decref(root);
            return false;
        }
        id = json_string_value(json_object_get(root, "identifier"));
        name = json_string_value(json_object_get(root, "name"));
        version = json_string_value(json_object_get(root, "version"));
        json_t *entry = json_object_get(root, "entry"), *single = json_object_get(root, "main");
        if (entry && single) goto fail;
        if (json_is_object(entry) && json_object_size(entry) == 1) {
            void *it = json_object_iter(entry);
            const char *type = json_string_value(json_object_get(json_object_iter_value(it), "type"));
            if (!type || strcmp(type, "main")) goto fail;
            main = json_object_iter_key(it);
        } else if (entry || single) {
            main = json_string_value(entry ? entry : single);
            if (!main) goto fail;
        }
    } else {
        // Shallow, literal PluginKit YAML only. No includes, tags or aliases.
        int nested = 0;
        char *save = NULL;
        for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            bool child = *line == ' ';
            char *s = clean(line);
            if (!*s || *s == '#') continue;
            if (child && !nested) continue;
            char *sep = strchr(s, ':');
            if (!sep || (*s == '\t')) goto fail;
            *sep = 0;
            char *key = clean(s), *value = clean(sep + 1);
            if (nested == 1 && child && !*value) {
                main = key;
                nested = 2;
            } else if (nested == 2 && child && !strcmp(key, "type") && !strcmp(value, "main"))
                nested = 3;
            else if (child || nested == 1 || nested == 2)
                goto fail;
            else if (!strcmp(key, "identifier")) {
                if (id) goto fail;
                id = value;
            } else if (!strcmp(key, "name")) {
                if (name) goto fail;
                name = value;
            } else if (!strcmp(key, "version")) {
                if (version) goto fail;
                version = value;
            } else if (!strcmp(key, "entry") || !strcmp(key, "main")) {
                if (main) goto fail;
                if (*value)
                    main = value;
                else if (!strcmp(key, "entry"))
                    nested = 1;
                else
                    goto fail;
            }
        }
        if (nested == 1 || nested == 2) goto fail;
    }
    if (!cider_valid_id(id) || !name || !*name || strlen(name) > 480)
        goto fail;
    if (!main) main = "plugin.js";
    if (!strncmp(main, "./", 2)) main += 2;
    if (strlen(main) > 512 || !script(main) || !safe_path(main)) goto fail;
    COPY(p->view.id, id);
    if (!label(p->view.name, sizeof p->view.name, name)) goto fail;
    if (version && !label(p->view.version, sizeof p->view.version, version)) goto fail;
    strcpy(out, main);
    json_decref(root);
    return true;
fail:
    json_decref(root);
    return false;
}

#include "cider_assets.h"

static bool package(struct cider_slot *p, struct area *mem, struct entry *files, unsigned count,
                    struct entry *meta, size_t prefix, size_t remaining) {
    char *data = take(mem, MAX_MANIFEST + 1), main[513];
    if (!meta || !data || !unpack(meta, data, MAX_MANIFEST) || !manifest(p, data, main)) return false;
    const struct entry *js = NULL;
    for (unsigned i = 0; i < count; ++i) {
        const struct entry *f = files + i;
        if (strncmp(f->name, meta->name, prefix)) return false;
        if (!strcmp(f->name + prefix, main)) js = f;
    }
    if (!js || js->size > MAX_JS || 36 * MIB - remaining - js->size > 32 * MIB) return false;
    char *code = take(mem, js->size + 1);
    if (!code || !unpack(js, code, MAX_JS)) return false;
    translate(&p->pack, code, js->size);
    COPY(p->main, main);
    p->files = json_object();
    p->modules = json_object();
    if (!p->files || !p->modules) return false;
    for (unsigned i = 0; i < count; ++i) {
        const struct entry *e = files + i;
        const char *key = e->name + prefix;
        if (!*key || !e->size || key[strlen(key) - 1] == '/') continue;
        const char *mime = asset_type(key);
        if (!mime) continue;
        if (script(key) && e->size > MAX_JS) return false;
        struct area buf = area_new(e->size + 1, true);
        bool ok = buf.base && unpack(e, buf.base, e->size) &&
                  asset(p, key, buf.base, e->size, mime, files, count, prefix);
        area_free(&buf);
        if (!ok) return false;
    }
    return true;
}

#include "cider_folder.h"

static bool entries(struct cider_slot *p, struct area *mem, const unsigned char *b, size_t n) {
    if (n < 22 || n > MAX_ZIP) return false;
    size_t end = n - 22;
    while (u32(b + end) != 0x06054b50 || u16(b + end + 20) != n - end - 22) {
        if (end == 0 || n - end - 22 >= 65535) return false;
        --end;
    }
    const unsigned char *footer = b + end;
    unsigned count = u16(footer + 10), bytes = u32(footer + 12);
    size_t pos = u32(footer + 16);
    if (!count || count > 512 || u32(footer + 4) || u16(footer + 8) != count || bytes > MIB ||
        pos > end || bytes != end - pos)
        return false;
    size_t directory = pos, remaining = 36 * MIB;
    struct entry *files = take(mem, sizeof(*files) * count), *meta = NULL;
    if (!files) return false;
    size_t prefix = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (end - pos < 46) return false;
        const unsigned char *h = b + pos;
        unsigned len = u16(h + 28), flags = u16(h + 8), mode = u16(h + 40) & 0170000;
        size_t advance = 46 + len + u16(h + 30) + u16(h + 32);
        size_t offset = u32(h + 42);
        if (u32(h) != 0x02014b50 || !len || len > 512 || advance > end - pos || u16(h + 34) ||
            (flags & ~0x80eu) || (mode && mode != 0100000 && mode != 0040000) || offset > directory ||
            directory - offset < 30 || memchr(h + 46, 0, len))
            return false;
        const unsigned char *local = b + offset;
        size_t skip = 30 + len + u16(local + 28);
        if (skip > directory - offset || u32(local) != 0x04034b50 || flags != u16(local + 6) ||
            u16(local + 8) != u16(h + 10) || u16(local + 26) != len || memcmp(h + 46, local + 30, len))
            return false;
        struct entry *f = files + i;
        f->method = u16(h + 10);
        f->bytes = u32(h + 20);
        f->size = u32(h + 24);
        f->crc = u32(h + 16);
        if ((f->method && f->method != 8) || (!f->method && f->size != f->bytes) ||
            f->size > remaining || f->bytes > directory - offset - skip ||
            (!(flags & 8) &&
             (u32(local + 14) != f->crc || u32(local + 18) != f->bytes || u32(local + 22) != f->size)))
            return false;
        remaining -= f->size;
        f->data = local + skip;
        memcpy(f->name, h + 46, len);
        f->name[len] = 0;
        if (!safe_path(f->name)) return false;
        for (unsigned j = 0; j < i; ++j)
            if (!strcasecmp(files[j].name, f->name)) return false;
        const char *leaf = strrchr(f->name, '/');
        leaf = leaf ? leaf + 1 : f->name;
        if (!strcmp(leaf, "plugin.yml") || !strcmp(leaf, "plugin.yaml") ||
            !strcmp(leaf, "plugin.json")) {
            if (meta) return false;
            meta = f;
            prefix = (size_t)(leaf - f->name);
        }
        pos += advance;
    }
    return pos == end && package(p, mem, files, count, meta, prefix, remaining);
}

static bool archive(struct cider_slot *p, const unsigned char *bytes, size_t n) {
    struct area scratch = area_new(MAX_JS + MIB, true);
    bool ok = scratch.base && entries(p, &scratch, bytes, n);
    area_free(&scratch);
    return ok;
}

static void discard_slot(struct cider_slot *p) {
    json_decref(p->files);
    json_decref(p->modules);
    json_decref(p->config);
    p->files = p->modules = p->config = NULL;
    memset(&p->view, 0, sizeof p->view);
    memset(&p->pack, 0, sizeof p->pack);
    p->main[0] = 0;
}
static struct cider *ensure_cider(struct app *a) {
    if (a->cider) return a->cider;
    struct area storage = area_new(sizeof(struct cider), true);
    if (!storage.base) return NULL;
    a->cider = storage.base;
    a->cider->storage = storage;
    a->cider->fd = -1;
    return a->cider;
}
const struct cider_view *cider_slot_view(const struct app *a, int slot) {
    if (!a || !a->cider || slot < 0 || slot >= CIDER_MAX_SLOTS) return NULL;
    return a->cider->slots[slot].files ? &a->cider->slots[slot].view : NULL;
}
const struct cider_view *cider_view(const struct app *a) {
    if (!a || !a->cider) return NULL;
    return cider_slot_view(a, a->cider->active);
}
int cider_slot_count(const struct app *a) {
    if (!a || !a->cider) return 0;
    int n = 0;
    for (int i = 0; i < CIDER_MAX_SLOTS; i++)
        if (a->cider->slots[i].files || a->cider->slots[i].pack.enabled) n++;
    return n;
}
int cider_active_slot(const struct app *a) {
    return a && a->cider ? a->cider->active : 0;
}
bool cider_select_slot(struct app *a, int slot) {
    if (!a || !a->cider || slot < 0 || slot >= CIDER_MAX_SLOTS) return false;
    a->cider->active = slot;
    a->dirty = true;
    return true;
}
int cider_find_slot(const struct app *a, const char *id) {
    if (!a || !a->cider || !cider_valid_id(id)) return -1;
    for (int i = 0; i < CIDER_MAX_SLOTS; i++)
        if (a->cider->slots[i].files && !strcmp(a->cider->slots[i].view.id, id)) return i;
    return -1;
}
void cider_forget_slot(struct app *a, int slot) {
    if (!a || !a->cider || a->cider->input.base || slot < 0 || slot >= CIDER_MAX_SLOTS) return;
    cider_stop_slot(a, slot);
    discard_slot(&a->cider->slots[slot]);
    a->dirty = true;
}
void cider_forget(struct app *a) {
    if (!a || !a->cider) return;
    cider_forget_slot(a, a->cider->active);
}
bool cider_unload_id(struct app *a, const char *id) {
    int slot = cider_find_slot(a, id);
    if (slot < 0) return false;
    cider_forget_slot(a, slot);
    return true;
}
bool cider_request_install(struct app *a, const char *source, char *out_id, size_t cap) {
    if (out_id && cap) out_id[0] = 0;
    if (!a || !source || !*source || strlen(source) >= 512) return false;
    if (strstr(source, "..") || strchr(source, '\\')) return false;
    for (const unsigned char *q = (const unsigned char *)source; *q; q++)
        if (*q < 32 || *q == 127) return false;
    const char *id = source;
    if (!strncasecmp(source, "cider-plugin://", 15)) id = source + 15;
    else if (!strncasecmp(source, "plugin://", 9)) id = source + 9;
    else if (strstr(source, "://")) return false; // reject arbitrary schemes like javascript:/file:
    while (*id == '/') id++;
    char clean_id[129];
    size_t n = strcspn(id, "/?#");
    if (!n || n >= sizeof clean_id) return false;
    memcpy(clean_id, id, n);
    clean_id[n] = 0;
    if (!cider_valid_id(clean_id)) return false;
    struct cider *p = ensure_cider(a);
    if (!p) return false;
    COPY(p->pending_install, source);
    if (out_id && cap) copy_text(out_id, cap, clean_id);
    snprintf(a->status, sizeof a->status, "Plugin install pending consent · %s", clean_id);
    a->dirty = true;
    return true;
}
const char *cider_pending_install(const struct app *a) {
    return a && a->cider ? a->cider->pending_install : "";
}

static bool status(struct app *a, const char *message, bool ok) {
    COPY(a->status, message);
    a->dirty = true;
    return ok;
}
bool cider_load_slot(struct app *a, int slot, const char *path) {
    if (a->guest || !a->ring || !path || *path != '/' || strnlen(path, PATH_MAX) == PATH_MAX ||
        !path[1])
        return status(a, "Choose an absolute Cider ZIP, module or built folder path", false);
    struct cider *p = ensure_cider(a);
    if (!p) return status(a, "Could not reserve memory", false);
    if (p->input.base) return status(a, "Reading a Cider package", false);
    if (slot < 0) {
        if (!p->slots[p->active].live)
            slot = p->active;
        else {
            for (int i = 0; i < CIDER_MAX_SLOTS; i++)
                if (!p->slots[i].live && !p->slots[i].files && !p->slots[i].pack.enabled) {
                    slot = i;
                    break;
                }
            if (slot < 0)
                for (int i = 0; i < CIDER_MAX_SLOTS; i++)
                    if (!p->slots[i].live) {
                        slot = i;
                        break;
                    }
        }
    }
    if (slot < 0 || slot >= CIDER_MAX_SLOTS || p->slots[slot].live)
        return status(a, "Stop a running plugin slot before importing another", false);
    p->loading_slot = slot;
    p->active = slot;
    p->zip = suffix(path, ".zip") || suffix(path, ".ciderplugin");
    p->folder = !p->zip && !script(path);
    p->input = area_new((p->zip ? MAX_ZIP : p->folder ? MAX_JS + MIB : MAX_JS) + 1, true);
    if (!p->input.base || !ring_open_local(a->ring, path, p->folder, OPEN)) {
        area_free(&p->input);
        return status(a, "Could not open this plugin", false);
    }
    discard_slot(&p->slots[slot]);
    return status(a, "Checking Cider package…", true);
}
bool cider_load(struct app *a, const char *path) {
    return cider_load_slot(a, -1, path);
}
void cider_event(struct app *a, uint64_t tag, int result) {
    struct cider *p = a->cider;
    if (!p || !p->input.base || (tag != OPEN && tag != READ && tag != SCAN)) return;
    struct cider_slot *slot = &p->slots[p->loading_slot];
    if (p->folder) {
        if (tag == OPEN && result >= 0) {
            bool pending = scan(a, result);
            close(result);
            if (pending) return;
        }
        bool ok = finish_scan(p, tag != SCAN || result <= 0);
        area_free(&p->input);
        if (!ok) discard_slot(slot);
        else if (slot->view.id[0]) slot->config = cider_config_load(a, slot->view.id);
        status(a,
               ok ? "Imported plugin folder. Review before running."
                  : "Choose a built plugin folder without links.",
               ok);
        return;
    }
    size_t limit = p->zip ? MAX_ZIP : MAX_JS;
    if (tag == OPEN)
        p->fd = result;
    else if (result > 0)
        p->input.used += (size_t)result;
    char *data = p->input.base;
    size_t n = p->input.used;
    if (result >= 0 && (tag == OPEN || result > 0) && n <= limit &&
        ring_read_fd(a->ring, p->fd, data + n, (unsigned)(limit + 1 - n), READ))
        return;
    if (p->fd >= 0 && !ring_close_fd(a->ring, p->fd)) close(p->fd);
    p->fd = -1;
    if (result || tag != READ || n > limit)
        status(a, "Plugin is unreadable, linked or too large", false);
    else {
        data[n] = 0;
        bool ok = p->zip ? archive(slot, p->input.base, n) : standalone(slot, data, n);
        if (!ok) discard_slot(slot);
        else if (slot->view.id[0]) slot->config = cider_config_load(a, slot->view.id);
        status(a,
               ok ? "Imported. Open Cider plugins to review and run."
                  : "Unsupported package or no compatible menu commands",
               ok);
    }
    area_free(&p->input);
}
const struct plugin_pack *cider_pack(const struct app *a) {
    if (!a || !a->cider) return NULL;
    const struct cider_slot *s = &a->cider->slots[a->cider->active];
    return s->pack.enabled ? &s->pack : NULL;
}
void cider_close(struct app *a) {
    struct cider *p = a->cider;
    if (!p) return;
    if (p->fd >= 0) close(p->fd);
    finish_scan(p, true);
    area_free(&p->input);
    for (int i = 0; i < CIDER_MAX_SLOTS; i++)
        discard_slot(&p->slots[i]);
    struct area storage = p->storage;
    a->cider = NULL;
    area_free(&storage);
}
