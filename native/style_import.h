// SPDX-License-Identifier: GPL-3.0-only
// Read-only import of the Avalonia client's appearance. The source object
// can also contain account, audio, shortcut and plugin settings. Construct
// a new allowlisted projection rather than copying any of those fields.
#pragma once
#include "theme.h"
#include <errno.h>
#include <fcntl.h>
#include <jansson.h>
#include <limits.h>
#include <linux/openat2.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static const char *const style_looks[] = {"Default", "Clear", "Frosted", "Vivid", "Crystal"};
static const char *const style_fields[] = {"background", "sidebar", "panel", "player", "text", "muted"};

static inline int style_open(const char *path, bool create) {
    if (!path || path[0] != '/') return -1;
    struct open_how how = {.flags = O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY |
                                    (create ? O_CREAT | O_EXCL | O_WRONLY : O_RDONLY),
                           .mode = create ? 0600 : 0,
                           .resolve = RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS};
    return (int)syscall(SYS_openat2, AT_FDCWD, path, &how, sizeof how);
}

static inline json_t *style_read_file(const char *file, size_t limit) {
    int fd = style_open(file, false);
    if (fd < 0) return NULL;
    struct stat st;
    json_t *root = NULL;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == getuid() && !(st.st_mode & 0022) &&
        st.st_size > 0 && (uint64_t)st.st_size <= limit) {
        size_t size = (size_t)st.st_size;
        char *buf = malloc(size);
        if (buf) {
            size_t off = 0;
            while (off < size) {
                ssize_t count = read(fd, buf + off, size - off);
                if (count < 0 && errno == EINTR) continue;
                if (count <= 0) break;
                off += (size_t)count;
            }
            if (off == size) {
                size_t bom = size >= 3 && !memcmp(buf, "\xef\xbb\xbf", 3) ? 3 : 0;
                root = json_loadb(buf + bom, size - bom, JSON_REJECT_DUPLICATES, NULL);
            }
            free(buf);
        }
    }
    close(fd);
    return root;
}

static inline json_t *style_read_desktop(void) {
    const char *dir = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    char file[PATH_MAX];
    int n = dir && *dir == '/' ? snprintf(file, sizeof file, "%s/pear-music/preferences.json", dir)
            : home && *home == '/'
                ? snprintf(file, sizeof file, "%s/.config/pear-music/preferences.json", home)
                : -1;
    if (n < 0 || (size_t)n >= sizeof file) return NULL;
    return style_read_file(file, 1024 * 1024);
}

// C# uses #RRGGBB. Native palette entries are opaque ABGR words.
static inline uint32_t style_color(const json_t *src, const char *key) {
    const char *s = json_string_value(json_object_get(src, key));
    if (!s || *s != '#' || strlen(s) != 7 || strspn(s + 1, "0123456789abcdefABCDEF") != 6) return 0;
    uint32_t rgb = (uint32_t)strtoul(s + 1, NULL, 16);
    return 0xff000000u | (rgb & 255) << 16 | (rgb & 0xff00) | (rgb >> 16);
}

static inline json_t *style_project(const json_t *src, bool profile) {
    if (!json_is_object(src)) return NULL;
    static const struct {
        const char *key, *native;
        int low, high, fallback;
    } sliders[] = {
        {"glassAmount", "intensity", 0, 100, 70},         {"glassDiffusion", "diffusion", 0, 100, 50},
        {"glassRoundness", "roundness", 0, 100, 50},      {"glassTint", "tint", 0, 100, 0},
        {"sidebarOpacity", "sidebarOpacity", 0, 100, 50}, {"windowOpacity", "windowOpacity", 55, 100, 84},
        {"scalePercent", "scalePercent", 85, 125, 100}};
    static const char *const flags[] = {"compact", "translucent", "reduceMotion", "showHero", "showSide"};
    static const uint32_t dark[] = {0xff0f0b0c, 0xff31282a, 0xff1e1819,
                                    0xff161112, 0xfffbf4f8, 0xffc2b8bc};
    json_t *out = json_object();
    if (!out) return NULL;
    bool known = false;
    for (size_t i = 0; i < sizeof sliders / sizeof *sliders; i++) {
        const json_t *item = json_object_get(src, sliders[i].key);
        json_int_t n = json_integer_value(item);
        if (json_is_integer(item) && n >= sliders[i].low && n <= sliders[i].high &&
            (strcmp(sliders[i].key, "scalePercent") || n % 5 == 0))
            known = true;
        else
            n = sliders[i].fallback;
        if (json_object_set_new(out, sliders[i].native, json_integer(n))) goto fail;
    }
    for (size_t i = 0; i < sizeof flags / sizeof *flags; i++) {
        const json_t *item = json_object_get(src, flags[i]);
        bool side = !strcmp(flags[i], "showSide");
        known |= json_is_boolean(item);
        bool on = json_is_boolean(item) ? json_is_true(item) : side || !strcmp(flags[i], "showHero");
        if (json_object_set_new(out, side ? "hideSide" : flags[i], json_boolean(side ? !on : on)))
            goto fail;
    }

    const char *name = json_string_value(json_object_get(src, "glassLook"));
    int look = 2;
    for (size_t i = 0; name && i < sizeof style_looks / sizeof *style_looks; ++i)
        if (!strcmp(name, style_looks[i])) {
            known = true;
            look = (int)i + 2;
        }
    // Old named profiles predate the glass toggle and represent solid panes.
    const json_t *enabled = json_object_get(src, "liquidGlass");
    known |= json_is_boolean(enabled);
    bool glass = json_is_boolean(enabled) ? json_is_true(enabled) : !profile;
    if (json_object_set_new(out, "glass", json_integer(glass ? look : 0)) ||
        json_object_set_new(out, "savedLook", json_integer(look)))
        goto fail;

    // ThemeColors.Read in C# falls back to the entire default palette when
    // even one component is missing. Individual glass controls are independent.
    const json_t *theme = json_object_get(src, "themeColors");
    uint32_t colors[6];
    bool valid = true;
    for (size_t i = 0; i < 6; i++) {
        colors[i] = style_color(theme, style_fields[i]);
        valid &= colors[i] != 0;
    }
    uint32_t accent = style_color(src, "accent");
    if (!known && !valid && !accent) goto fail;
    if (!valid) memcpy(colors, dark, sizeof dark);
    // Match Settings.UpgradeAccent only for the legacy default palette.
    if (!accent || (!profile && !json_object_get(src, "accentVersion") && accent == 0xffd3adffu &&
                    !memcmp(colors, dark, sizeof dark)))
        accent = PORT_PEAR;
    if (json_object_set_new(out, "accent", json_integer(accent)) ||
        json_object_set_new(out, "colors", json_array()))
        goto fail;
    json_t *array = json_object_get(out, "colors");
    if (json_array_append_new(array, json_integer(accent))) goto fail;
    for (size_t i = 0; i < 6; ++i)
        if (json_array_append_new(array, json_integer(colors[i]))) goto fail;
    return out;
fail:
    json_decref(out);
    return NULL;
}

// Native settings store the accent twice. Only migrate the accent slots,
// never a background or text color that happens to be the same shade.
static inline bool style_upgrade_green(json_t *style) {
    const json_int_t previous = 0xff64ceb5; // #B5CE64
    json_t *colors = json_object_get(style, "colors");
    bool changed = false;
    if (json_integer_value(json_object_get(style, "accent")) == previous)
        changed = !json_object_set_new(style, "accent", json_integer(PORT_PEAR));
    if (json_integer_value(json_array_get(colors, ACCENT_INK)) == previous)
        changed |= !json_array_set_new(colors, ACCENT_INK, json_integer(PORT_PEAR));
    return changed;
}

static inline bool style_upgrade_accents(json_t *settings) {
    if (json_integer_value(json_object_get(settings, "pearAccentVersion")) >= 1) return false;
    bool changed = style_upgrade_green(settings);
    size_t i;
    json_t *profile;
    json_array_foreach(json_object_get(settings, "appearanceProfiles"), i, profile)
        changed |= style_upgrade_green(json_object_get(profile, "style"));
    return changed;
}

// Preserve native choices on migration, including the duplicated accent in
// the palette. Only explicit Restore replaces preexisting appearance fields.
static inline bool style_merge(json_t *native, const json_t *desktop) {
    if (!json_is_object(native)) return false;
    json_t *style = style_project(desktop, false);
    if (!style) return false;
    json_t *accent = json_object_get(native, "accent");
    json_t *colors = json_object_get(native, "colors");
    if (colors && !accent) accent = json_array_get(colors, 0);
    if (json_is_integer(accent) && json_integer_value(accent) >= 0xff000000LL &&
        json_integer_value(accent) <= 0xffffffffLL) {
        json_object_set(style, "accent", accent);
        json_array_set(json_object_get(style, "colors"), 0, accent);
    }
    json_t *glass = json_object_get(native, "glass");
    if (json_integer_value(glass) >= 2 && json_integer_value(glass) <= 6)
        json_object_set(style, "savedLook", glass);
    size_t before = json_object_size(native);
    bool added = !json_object_update_missing(native, style) && json_object_size(native) > before;
    json_decref(style);
    return added;
}

static inline bool style_import(json_t *native) {
    json_t *desktop = style_read_desktop();
    bool added = style_merge(native, desktop);
    json_decref(desktop);
    return added;
}

static inline bool style_restore(json_t *native) {
    json_t *desktop = style_read_desktop();
    json_t *style = style_project(desktop, false);
    json_decref(desktop);
    bool ok = style && json_is_object(native) && !json_object_update(native, style);
    json_decref(style);
    return ok;
}

// The caller owns the result. Each entry has just a name and a style map.
static inline json_t *style_profiles(void) {
    json_t *result = json_array();
    if (!result) return NULL;
    json_t *desktop = style_read_desktop();
    json_t *profiles = json_object_get(desktop, "profiles");
    size_t index;
    json_t *item;
    json_array_foreach(profiles, index, item) {
        // Match the desktop import menu's capacity, even for a file with
        // thousands of tiny entries that expand to full default palettes.
        if (json_array_size(result) == 50) break;
        const char *name = json_string_value(json_object_get(item, "name"));
        if (!name || !*name || strlen(name) > 144 || strpbrk(name, "\r\n\t")) continue;
        json_t *style = style_project(item, true);
        if (!style) continue;
        json_t *row = json_pack("{s:s,s:O}", "name", name, "style", style);
        json_decref(style);
        if (!row || json_array_append_new(result, row)) break;
    }
    json_decref(desktop);
    return result;
}

static inline bool style_profile(json_t *native, const char *name) {
    if (!name || !*name || !json_is_object(native)) return false;
    json_t *list = style_profiles(), *match = NULL;
    size_t index;
    json_t *item;
    json_array_foreach(list, index, item) {
        if (strcmp(name, json_string_value(json_object_get(item, "name")))) continue;
        if (match) {
            match = NULL;
            break;
        }
        match = json_object_get(item, "style");
    }
    bool ok = match && !json_object_update(native, match);
    json_decref(list);
    return ok;
}

// ThemePreset.cs uses a stricter schema for portable files than preferences.
// Each version adds a complete set of fields. Older versions may carry null
// values for optional fields but never unknown keys or partial palettes.
static inline bool style_between(const json_t *o, const char *key, int low, int high) {
    const json_t *v = json_object_get(o, key);
    return json_is_integer(v) && json_integer_value(v) >= low && json_integer_value(v) <= high;
}

static inline bool style_valid_theme(json_t *o) {
    static const char *const keys[] = {"version",     "accent",         "scalePercent", "sidebarOpacity",
                                       "showSide",    "showHero",       "compact",      "colors",
                                       "translucent", "windowOpacity",  "liquidGlass",  "glassAmount",
                                       "glassLook",   "glassDiffusion", "glassTint",    "glassRoundness"};
    static const size_t required[] = {0, 7, 10, 12, 16};
    if (!style_between(o, "version", 1, 4)) return false;
    int version = json_integer_value(json_object_get(o, "version"));
    size_t count = 0;
    for (size_t i = 0; i < sizeof keys / sizeof *keys; ++i) {
        const json_t *v = json_object_get(o, keys[i]);
        if (i < required[version] ? (!v || json_is_null(v)) : (v && !json_is_null(v))) return false;
        if (v) count++;
    }
    if (count != json_object_size(o) || !style_color(o, "accent") ||
        !style_between(o, "scalePercent", 85, 125) ||
        json_integer_value(json_object_get(o, "scalePercent")) % 5 ||
        !style_between(o, "sidebarOpacity", 0, 100) || !json_is_boolean(json_object_get(o, "showSide")) ||
        !json_is_boolean(json_object_get(o, "showHero")) ||
        !json_is_boolean(json_object_get(o, "compact")))
        return false;
    if (version == 1) return true;
    const json_t *colors = json_object_get(o, "colors");
    if (json_object_size(colors) != 6 || !json_is_boolean(json_object_get(o, "translucent")) ||
        !style_between(o, "windowOpacity", 55, 100))
        return false;
    for (size_t i = 0; i < 6; ++i)
        if (!style_color(colors, style_fields[i])) return false;
    if (version == 2) return true;
    if (!json_is_boolean(json_object_get(o, "liquidGlass")) || !style_between(o, "glassAmount", 0, 100))
        return false;
    if (version == 3) return true;
    if (!style_between(o, "glassDiffusion", 0, 100) || !style_between(o, "glassTint", 0, 100) ||
        !style_between(o, "glassRoundness", 0, 100))
        return false;
    const char *name = json_string_value(json_object_get(o, "glassLook"));
    for (size_t i = 0; name && i < sizeof style_looks / sizeof *style_looks; ++i)
        if (!strcmp(name, style_looks[i])) return true;
    return false;
}

static inline json_t *style_read_theme(const char *path) {
    json_t *source = style_read_file(path, 16 * 1024), *style = NULL;
    if (style_valid_theme(source)) {
        json_t *colors = json_object_get(source, "colors");
        if (!colors || !json_object_set(source, "themeColors", colors))
            style = style_project(source, true);
        // Portable files do not control accessibility preferences.
        if (style) json_object_del(style, "reduceMotion");
    }
    json_decref(source);
    return style;
}

static inline json_t *style_hex(const json_t *value) {
    json_int_t n = json_integer_value(value);
    if (n < 0xff000000LL || n > 0xffffffffLL) return NULL;
    char hex[8];
    snprintf(hex, sizeof hex, "#%02x%02x%02x", (unsigned)n & 255, ((unsigned)n >> 8) & 255,
             ((unsigned)n >> 16) & 255);
    return json_string(hex);
}

static inline json_t *style_portable(const json_t *native) {
    if (!json_is_object(native)) return NULL;
    const json_t *colors = json_object_get(native, "colors");
    if (json_array_size(colors) != 7) return NULL;
    // Prefer the original accent to the adjusted, contrast-safe display value.
    json_t *theme = json_pack("{s:i,s:{}}", "version", 4, "colors");
    if (!theme || json_object_set_new(theme, "accent", style_hex(json_array_get(colors, 0)))) goto fail;
    for (size_t i = 0; i < 6; i++)
        if (json_object_set_new(json_object_get(theme, "colors"), style_fields[i],
                                style_hex(json_array_get(colors, 1 + i))))
            goto fail;
    static const struct {
        const char *native, *key;
        int fallback;
    } numbers[] = {{"scalePercent", "scalePercent", 100},  {"sidebarOpacity", "sidebarOpacity", 50},
                   {"windowOpacity", "windowOpacity", 84}, {"intensity", "glassAmount", 70},
                   {"diffusion", "glassDiffusion", 50},    {"tint", "glassTint", 0},
                   {"roundness", "glassRoundness", 50}};
    for (size_t i = 0; i < sizeof numbers / sizeof *numbers; ++i) {
        json_t *v = json_object_get(native, numbers[i].native);
        if (v && !json_is_integer(v)) goto fail;
        json_int_t n = v ? json_integer_value(v) : numbers[i].fallback;
        if (json_object_set_new(theme, numbers[i].key, json_integer(n))) goto fail;
    }
    if (!style_between(native, "glass", 0, 6)) goto fail;
    int glass = json_integer_value(json_object_get(native, "glass"));
    int look = glass >= 2 ? glass
               : style_between(native, "savedLook", 2, 6)
                   ? (int)json_integer_value(json_object_get(native, "savedLook"))
                   : 2;
    json_object_set_new(theme, "showSide",
                        json_boolean(!json_is_true(json_object_get(native, "hideSide"))));
    json_object_set_new(theme, "showHero",
                        json_boolean(!json_is_false(json_object_get(native, "showHero"))));
    json_object_set_new(theme, "translucent",
                        json_boolean(json_is_true(json_object_get(native, "translucent"))));
    json_object_set_new(theme, "compact", json_boolean(json_is_true(json_object_get(native, "compact"))));
    json_object_set_new(theme, "liquidGlass", json_boolean(glass != 0));
    json_object_set_new(theme, "glassLook", json_string(style_looks[look - 2]));
    if (style_valid_theme(theme)) return theme;
fail:
    json_decref(theme);
    return NULL;
}

static inline bool style_write_theme(const char *path, const json_t *native) {
    json_t *theme = style_portable(native);
    if (!theme) return false;
    char data[2048];
    size_t size = json_dumpb(theme, data, sizeof data, JSON_INDENT(2));
    json_decref(theme);
    if (!size || size > sizeof data) return false;
    int fd = style_open(path, true);
    if (fd < 0) return false;
    size_t pos = 0;
    while (pos < size) {
        ssize_t n = write(fd, data + pos, size - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        pos += n;
    }
    return !close(fd) && pos == size;
}
