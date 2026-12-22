// SPDX-License-Identifier: GPL-3.0-only
#include "theme.h"
#include "app.h"
#include "controls.h"
#include "panels.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// Minimal UI stubs needed by theme.c menu helpers (not exercised here).
void open_menu(struct app *a, enum sheet s) { (void)a; (void)s; }
void button(struct app *a, enum icon_id ic, const char *t, int op, int arg) {
    (void)a; (void)ic; (void)t; (void)op; (void)arg;
}
void option(struct app *a, enum icon_id ic, const char *t, const char *d, int op, int arg) {
    (void)a; (void)ic; (void)t; (void)d; (void)op; (void)arg;
}

static uint32_t abgr(unsigned r, unsigned g, unsigned b) {
    return 0xff000000u | (b << 16) | (g << 8) | r;
}

int main(void) {
    // 1. Parse Cider CSS :root variables & Liquid Glass parameters.
    const char *css =
        "/* Cider theme comment */\n"
        ":root {\n"
        "  --keyColor: #ff3366 !important;\n"
        "  --bgColor: #10141c;\n"
        "  --sidebar-bg: #18202c;\n"
        "  --surface: rgb(32, 40, 56);\n"
        "  --player: rgba(20, 24, 34, 0.9);\n"
        "  --text: #fff;\n"
        "  --text-secondary: #aabbccdd;\n"
        "  --glassOpacity: 0.85;\n"
        "  --blur: 20px;\n"
        "  --glassIntensity: 72%;\n"
        "  --borderRadius: 16px;\n"
        "  --glassTint: 40;\n"
        "}\n";
    struct css_theme ct;
    memset(&ct, 0, sizeof ct);
    ct.opacity = ct.diffusion = ct.intensity = ct.roundness = ct.tint = -1;
    assert(theme_parse_css(css, &ct));
    assert(ct.has_colors);
    assert(ct.color_set[ACCENT_INK] && ct.colors[ACCENT_INK] == abgr(0xff, 0x33, 0x66));
    assert(ct.color_set[WINDOW_FILL] && ct.colors[WINDOW_FILL] == abgr(0x10, 0x14, 0x1c));
    assert(ct.color_set[SIDE_FILL] && ct.colors[SIDE_FILL] == abgr(0x18, 0x20, 0x2c));
    assert(ct.color_set[PANEL_FILL] && ct.colors[PANEL_FILL] == abgr(32, 40, 56));
    assert(ct.color_set[PLAYER_FILL] && ct.colors[PLAYER_FILL] == abgr(20, 24, 34));
    assert(ct.color_set[TEXT_INK] && ct.colors[TEXT_INK] == abgr(0xff, 0xff, 0xff));
    assert(ct.color_set[MUTED_INK] && ct.colors[MUTED_INK] == abgr(0xaa, 0xbb, 0xcc));
    assert(ct.opacity == 85);
    assert(ct.diffusion == 50); // 20px / 40px * 100
    assert(ct.intensity == 72);
    assert(ct.roundness == 50); // 16px / 32px * 100
    assert(ct.tint == 40);

    // 2. Parse Cider theme.yml metadata & stylesheet list.
    const char *yml =
        "identifier: midnight-glass\n"
        "name: \"Midnight Glass\"\n"
        "author: Cider Community\n"
        "version: 2.1.0\n"
        "stylesheets:\n"
        "  - theme.css\n";
    struct css_theme ym;
    assert(theme_parse_yml(yml, &ym));
    assert(!strcmp(ym.identifier, "midnight-glass"));
    assert(!strcmp(ym.name, "Midnight Glass"));
    assert(!strcmp(ym.author, "Cider Community"));
    assert(!strcmp(ym.version, "2.1.0"));
    assert(!strcmp(ym.stylesheet, "theme.css"));

    // 3. Apply CSS theme to app + controls, create/list/uninstall custom themes, live file watcher.
    char dir[] = "/tmp/pear-theme-XXXXXX";
    assert(mkdtemp(dir));
    struct controls ctrl = {0};
    struct app a = {0};
    a.controls = &ctrl;
    a.ring = ring_open(false);
    assert(a.ring);
    COPY(a.root, dir);

    theme_read(&a, NULL);
    assert(a.accent == abgr(0x76, 0xb9, 0x00));
    assert(theme_select_name(&a, "Default"));
    assert(ctrl.theme.original[ACCENT_INK] == a.accent && a.accent == PORT_PEAR);

    assert(theme_create_custom(&a, "midnight-glass", "Midnight Glass", css));
    assert(!theme_create_custom(&a, "../evil", "Bad", css));

    json_t *list = theme_list_json(&a);
    assert(json_is_array(list));
    bool found_custom = false;
    for (size_t i = 0; i < json_array_size(list); i++) {
        const char *id = json_string_value(json_object_get(json_array_get(list, i), "identifier"));
        if (id && !strcmp(id, "midnight-glass")) found_custom = true;
    }
    assert(found_custom);
    json_decref(list);

    char tdir[PATH_MAX];
    snprintf(tdir, sizeof tdir, "%s/themes/midnight-glass", dir);
    struct css_theme loaded;
    assert(theme_import_dir(&a, tdir, &loaded));
    assert(!strcmp(loaded.name, "Midnight Glass"));
    assert(ctrl.theme.original[ACCENT_INK] == abgr(0xff, 0x33, 0x66));
    assert(ctrl.view.opacity == 85);
    assert(a.diffusion == 50);

    // Live inotify watch reloads when theme.css inside subdir is rewritten.
    assert(theme_watch_open(&a));
    char css_path[PATH_MAX];
    snprintf(css_path, sizeof css_path, "%s/theme.css", tdir);
    const char *updated_css = ":root { --accent: #00cc88; --blur: 32px; }\n";
    int fd = open(css_path, O_WRONLY | O_TRUNC | O_CLOEXEC);
    assert(fd >= 0 && write(fd, updated_css, strlen(updated_css)) == (ssize_t)strlen(updated_css) && !close(fd));

    assert(ring_timeout(a.ring, 2000, TEST_END, false));
    uint64_t tag;
    int res;
    bool more;
    assert(ring_next(a.ring, &tag, &res, &more, true) == 1);
    assert(tag == THEME_WATCH_TAG);
    theme_watch_event(&a, tag, res);
    assert(ctrl.theme.original[ACCENT_INK] == abgr(0x00, 0xcc, 0x88));
    assert(a.diffusion == 80); // 32px / 40px * 100
    assert(ring_unwatch(a.ring, TEST_END));

    theme_watch_close(&a);
    ring_close(a.ring);

    // Theme install URL safety validation.
    char tid[64];
    assert(theme_request_install_url(&a, "cider-theme://aurora-glass/theme.css", tid, sizeof tid));
    assert(!strcmp(tid, "aurora-glass"));
    assert(theme_request_install_url(&a, "theme://tokyo-night", tid, sizeof tid));
    assert(!strcmp(tid, "tokyo-night"));
    assert(!theme_request_install_url(&a, "javascript:alert(1)", tid, sizeof tid));
    assert(!theme_request_install_url(&a, "cider-theme://../etc/passwd", tid, sizeof tid));

    assert(theme_uninstall_custom(&a, "midnight-glass"));
    assert(!theme_uninstall_custom(&a, "midnight-glass"));
    char themes_dir[PATH_MAX];
    snprintf(themes_dir, sizeof themes_dir, "%s/themes", dir);
    assert(rmdir(themes_dir) == 0 && rmdir(dir) == 0);

    puts("theme: ok");
    return 0;
}
