// SPDX-License-Identifier: GPL-3.0-only
#include "style_import.h"
#include <assert.h>

static int number(const json_t *o, const char *key) {
    json_t *n = json_object_get(o, key);
    assert(json_is_integer(n));
    return (int)json_integer_value(n);
}
static void save(const char *path, json_t *data) { assert(!json_dump_file(data, path, 0)); }
static void check_versions(const char *path, json_t *source) {
    json_t *v = style_portable(source);
    assert(v && json_object_size(v) == 16);
    for (int version = 4; version >= 1; --version) {
        json_object_set_new(v, "version", json_integer(version));
        if (version == 3) {
            json_object_del(v, "glassLook");
            json_object_del(v, "glassDiffusion");
            json_object_del(v, "glassTint");
            json_object_del(v, "glassRoundness");
        } else if (version == 2) {
            json_object_del(v, "glassAmount");
            json_object_del(v, "liquidGlass");
        } else if (version == 1) {
            json_object_del(v, "colors");
            json_object_del(v, "translucent");
            json_object_del(v, "windowOpacity");
        }
        save(path, v);
        json_t *out = style_read_theme(path);
        assert(out && number(out, "savedLook") == (version == 4 ? 6 : 2));
        assert(number(out, "glass") == (version >= 3 ? number(out, "savedLook") : 0));
        assert(number(out, "diffusion") == (version == 4 ? 0 : 50));
        assert(number(out, "intensity") == (version >= 3 ? 81 : 70));
        assert(number(out, "windowOpacity") == (version == 1 ? 84 : 77));
        assert(json_is_true(json_object_get(out, "hideSide")));
        assert(!json_object_get(out, "reduceMotion"));
        json_decref(out);
    }
    json_object_set_new(v, "account", json_string("invalid"));
    save(path, v);
    assert(!style_read_theme(path));
    json_object_del(v, "account");
    json_object_set_new(v, "scalePercent", json_integer(87));
    save(path, v);
    assert(!style_read_theme(path));
    json_decref(v);
}
static void green_migration(void) {
    const json_int_t old = 0xff64ceb5, custom = 0xff64ceb4;
    json_t *settings = json_pack("{s:I,s:[I,I],s:[{s:{s:I}},{s:{s:[I]}},{s:{s:I}}]}",
                                 "accent", old, "colors", old, old, "appearanceProfiles",
                                 "style", "accent", old, "style", "colors", old, "style", "accent", custom);
    assert(settings && style_upgrade_accents(settings));
    json_t *colors = json_object_get(settings, "colors");
    assert(json_integer_value(json_object_get(settings, "accent")) == PORT_PEAR);
    assert(json_integer_value(json_array_get(colors, 0)) == PORT_PEAR);
    assert(json_integer_value(json_array_get(colors, 1)) == old);
    json_t *profiles = json_object_get(settings, "appearanceProfiles");
    json_t *p = json_object_get(json_array_get(profiles, 0), "style");
    assert(json_integer_value(json_object_get(p, "accent")) == PORT_PEAR);
    p = json_object_get(json_array_get(profiles, 1), "style");
    assert(json_integer_value(json_array_get(json_object_get(p, "colors"), 0)) == PORT_PEAR);
    p = json_object_get(json_array_get(profiles, 2), "style");
    assert(json_integer_value(json_object_get(p, "accent")) == custom);
    assert(!style_upgrade_accents(settings));
    json_object_set_new(settings, "pearAccentVersion", json_integer(1));
    json_object_set_new(settings, "accent", json_integer(old));
    json_array_set_new(colors, 0, json_integer(old));
    assert(!style_upgrade_accents(settings));
    assert(json_integer_value(json_object_get(settings, "accent")) == old);
    assert(json_integer_value(json_array_get(colors, 0)) == old);
    json_decref(settings);
}

int main(void) {
    green_migration();
    char home[] = "/tmp/pear-style-XXXXXX";
    assert(mkdtemp(home) && !chdir(home));
    assert(!setenv("XDG_CONFIG_HOME", home, 1) && !setenv("HOME", home, 1));
    umask(0077);
    assert(!mkdir("pear-music", 0700));
    const char *settings = "pear-music/preferences.json";
    const char *example =
        "{\"liquidGlass\":true,\"glassLook\":\"Crystal\",\"glassAmount\":81,\"glassDiffusion\":0,"
        "\"glassRoundness\":100,\"glassTint\":27,\"accent\":\"#fe119b\",\"showSide\":false,"
        "\"windowOpacity\":77,\"themeColors\":{\"background\":\"#110022\",\"sidebar\":\"#331122\","
        "\"panel\":\"#000000\",\"player\":\"#111111\",\"text\":\"#ffffff\",\"muted\":\"#cccccc\"},"
        "\"account\":\"private\",\"profiles\":[{\"name\":\"Desk\",\"glassLook\":\"Vivid\",\"keys\":{}},"
        "{\"name\":\"Other\",\"glassTint\":100},{\"name\":\"Other\",\"glassTint\":1}]}";
    json_t *desktop = json_loads(example, 0, NULL);
    json_t *native =
        json_pack("{s:i,s:i,s:I}", "glass", 3, "roundness", 10, "accent", (json_int_t)0xff223344u);
    assert(!style_import(native));
    save(settings, desktop);
    assert(style_import(native) && !style_import(native));
    assert(!json_object_get(native, "account") && number(native, "glass") == 3 &&
           number(native, "savedLook") == 3);
    assert(number(native, "roundness") == 10 && number(native, "diffusion") == 0);
    assert(json_integer_value(json_array_get(json_object_get(native, "colors"), 0)) == 0xff223344LL);
    assert(style_restore(native) && number(native, "glass") == 6 && number(native, "roundness") == 100);
    assert(json_integer_value(json_object_get(native, "accent")) == 0xff9b11feLL);
    assert(json_integer_value(json_array_get(json_object_get(native, "colors"), 1)) == 0xff220011LL);
    json_object_set_new(native, "profile", json_string("private"));
    char file[128], link[128], linked_dir[128];
    snprintf(file, sizeof file, "%s/portable.json", home);
    snprintf(link, sizeof link, "%s/link", home);
    snprintf(linked_dir, sizeof linked_dir, "%s/alias/portable.json", home);
    assert(!style_write_theme("relative", native) && style_write_theme(file, native) &&
           !style_write_theme(file, native));
    assert(!symlink(file, link) && !symlink(home, "alias"));
    assert(!style_read_theme(link) && !style_write_theme(link, native) && !style_read_theme(linked_dir));
    json_t *raw = json_load_file(file, 0, NULL);
    assert(raw && number(raw, "version") == 4 && json_object_size(raw) == 16 &&
           !json_object_get(raw, "profile"));
    json_decref(raw);
    check_versions(file, native);
    assert(!truncate(file, 16385) && !style_read_theme(file));
    assert(!style_profile(native, "Other") && !style_profile(native, "Nonexistent"));
    assert(style_profile(native, "Desk") && number(native, "glass") == 0 &&
           number(native, "savedLook") == 5);
    assert(!json_object_get(native, "keys") && json_object_get(native, "profile"));
    json_decref(native);
    json_decref(desktop);
    assert(!unlink(link) && !unlink("alias") && !unlink(file) && !unlink(settings));
    assert(!rmdir("pear-music") && !chdir("/") && !rmdir(home));
    puts("Appearance migration, C# profiles, theme formats 1-4, privacy and safe path checks passed.");
}
