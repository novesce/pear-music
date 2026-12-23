// SPDX-License-Identifier: GPL-3.0-only
#include "panels.h"
#include "desktop.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>
#include "tools/palettes.h"

enum { THEME_MAX_SUBWATCH = 8, THEME_MAX_BYTES = 262144 };
struct theme_subwatch {
    int wd;
    char dir[129];
};

static const char *fields[] = {"Accent", "Window", "Sidebar", "Panels", "Player", "Text", "Muted text"};
static int theme_watch_fd = -1;
static int theme_watch_wd = -1;
static struct theme_subwatch theme_subwatches[THEME_MAX_SUBWATCH];

static double luminance(uint32_t v) {
    return .2126 * linear_rgb(v & 255) + .7152 * linear_rgb(v >> 8 & 255) +
           .0722 * linear_rgb(v >> 16 & 255);
}
static uint32_t adjusted(uint32_t input, uint32_t target, double min, const uint32_t *surface, int n) {
    double lum[4];
    for (int i = 0; i < n; i++)
        lum[i] = luminance(surface[i]) + .05;
    for (int j = 0; j < 32; j++) {
        uint32_t color = 0xff000000;
        for (int k = 0; k < 24; k += 8) {
            int a = input >> k & 255, b = target >> k & 255;
            color |= (uint32_t)(a + (b - a) * j / 32) << k;
        }
        double ink = luminance(color) + .05;
        int i = 0;
        while (i < n && fmax(ink, lum[i]) >= min * fmin(ink, lum[i]))
            i++;
        if (i == n) return color;
    }
    return target;
}
void theme_apply(struct app *a) {
    struct colors *t = &a->controls->theme;
    uint32_t *v = t->value, *raw = t->original;
    t->light = luminance(raw[WINDOW_FILL]) > .179;
    uint32_t ink = t->light ? 0xff000000u : 0xffffffffu;
    v[WINDOW_FILL] = raw[WINDOW_FILL];
    for (int i = SIDE_FILL; i <= PLAYER_FILL; i++)
        v[i] = adjusted(raw[i], raw[WINDOW_FILL], 4.5, &ink, 1);
    v[TEXT_INK] = adjusted(raw[TEXT_INK], ink, 4.5, v + 1, 4);
    v[MUTED_INK] = adjusted(raw[MUTED_INK], ink, 3, v + 1, 4);
    uint32_t accent_src = raw[0];
    uint32_t sys_argb = 0;
    if (a->controls->view.follow_system_accent && desktop_accent_color(a->desktop, &sys_argb)) {
        accent_src = 0xff000000u | ((sys_argb & 0xffu) << 16) | (sys_argb & 0xff00u) |
                     ((sys_argb >> 16) & 0xffu);
    }
    a->accent = v[0] = adjusted(accent_src, ink, 3, v + 1, 4);
    a->dirty = true;
}
static bool parse_hex_color(const char *s, uint32_t *out) {
    if (!s || !out) return false;
    if (*s == '#') s++;
    size_t len = strlen(s);
    if (len == 3 && strspn(s, "0123456789abcdefABCDEF") == 3) {
        char buf[7] = {s[0], s[0], s[1], s[1], s[2], s[2], 0};
        unsigned long n = strtoul(buf, NULL, 16);
        *out = 0xff000000u | ((uint32_t)(n & 255) << 16) | (uint32_t)(n & 0xff00) | (uint32_t)(n >> 16);
        return true;
    }
    if ((len == 6 || len == 8) && strspn(s, "0123456789abcdefABCDEF") == len) {
        char buf[7];
        memcpy(buf, s, 6);
        buf[6] = 0;
        unsigned long n = strtoul(buf, NULL, 16);
        *out = 0xff000000u | ((uint32_t)(n & 255) << 16) | (uint32_t)(n & 0xff00) | (uint32_t)(n >> 16);
        return true;
    }
    return false;
}
static bool parse_css_color(const char *raw, uint32_t *out) {
    if (!raw || !out) return false;
    while (isspace((unsigned char)*raw)) raw++;
    char buf[128];
    size_t len = strlen(raw);
    while (len && (isspace((unsigned char)raw[len - 1]) || raw[len - 1] == ';')) len--;
    // Strip trailing !important
    if (len >= 10 && !strncasecmp(raw + len - 10, "!important", 10)) {
        len -= 10;
        while (len && isspace((unsigned char)raw[len - 1])) len--;
    }
    if (!len || len >= sizeof buf) return false;
    memcpy(buf, raw, len);
    buf[len] = 0;
    if (buf[0] == '#') return parse_hex_color(buf, out);
    if ((!strncasecmp(buf, "rgb(", 4) || !strncasecmp(buf, "rgba(", 5)) && buf[len - 1] == ')') {
        const char *p = strchr(buf, '(') + 1;
        int rgb[3] = {0, 0, 0};
        for (int i = 0; i < 3; i++) {
            while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
            char *end = NULL;
            double v = strtod(p, &end);
            if (end == p || !isfinite(v)) return false;
            if (*end == '%') {
                v = v * 255.0 / 100.0;
                end++;
            }
            if (v < 0) v = 0;
            if (v > 255) v = 255;
            rgb[i] = (int)lrint(v);
            p = end;
        }
        *out = 0xff000000u | ((uint32_t)rgb[2] << 16) | ((uint32_t)rgb[1] << 8) | (uint32_t)rgb[0];
        return true;
    }
    return false;
}
static bool parse_css_percent(const char *raw, int max_px, int *out) {
    if (!raw || !out) return false;
    while (isspace((unsigned char)*raw)) raw++;
    char *end = NULL;
    double v = strtod(raw, &end);
    if (end == raw || !isfinite(v) || v < 0) return false;
    while (isspace((unsigned char)*end)) end++;
    double pct;
    if (*end == '%') {
        pct = v;
    } else if (!strncasecmp(end, "px", 2)) {
        pct = max_px > 0 ? (v * 100.0 / (double)max_px) : v;
    } else if (!strncasecmp(end, "rem", 3) || !strncasecmp(end, "em", 2)) {
        pct = max_px > 0 ? (v * 16.0 * 100.0 / (double)max_px) : v * 16.0;
    } else if (v <= 1.0 && (*end == 0 || *end == ';' || *end == '!')) {
        pct = v * 100.0;
    } else {
        pct = v;
    }
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    *out = (int)lrint(pct);
    return true;
}
static void css_theme_init(struct css_theme *ct) {
    memset(ct, 0, sizeof *ct);
    ct->opacity = ct->diffusion = ct->intensity = ct->roundness = ct->tint = -1;
}
bool theme_valid_id(const char *id) {
    if (!id || !*id) return false;
    size_t n = strlen(id);
    if (n > 128 || *id == '.' || id[n - 1] == '.' || strstr(id, "..")) return false;
    return strspn(id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") == n;
}
static int map_css_var_to_paint(const char *var) {
    if (!strcasecmp(var, "--accent") || !strcasecmp(var, "--keyColor") ||
        !strcasecmp(var, "--key-color") || !strcasecmp(var, "--accent-color") ||
        !strcasecmp(var, "--systemAccent") || !strcasecmp(var, "--primary"))
        return ACCENT_INK;
    if (!strcasecmp(var, "--bgColor") || !strcasecmp(var, "--bg-color") ||
        !strcasecmp(var, "--background") || !strcasecmp(var, "--window-bg") ||
        !strcasecmp(var, "--pageBG") || !strcasecmp(var, "--app-bg"))
        return WINDOW_FILL;
    if (!strcasecmp(var, "--sidebar") || !strcasecmp(var, "--sidebar-bg") ||
        !strcasecmp(var, "--sidebarBg") || !strcasecmp(var, "--nav-bg"))
        return SIDE_FILL;
    if (!strcasecmp(var, "--surface") || !strcasecmp(var, "--surface-bg") ||
        !strcasecmp(var, "--panel") || !strcasecmp(var, "--panel-bg") ||
        !strcasecmp(var, "--card-bg") || !strcasecmp(var, "--chrome-bg"))
        return PANEL_FILL;
    if (!strcasecmp(var, "--player") || !strcasecmp(var, "--player-bg") ||
        !strcasecmp(var, "--playerBg") || !strcasecmp(var, "--chrome-player-bg"))
        return PLAYER_FILL;
    if (!strcasecmp(var, "--text") || !strcasecmp(var, "--text-primary") ||
        !strcasecmp(var, "--textColor") || !strcasecmp(var, "--text-color") ||
        !strcasecmp(var, "--fg") || !strcasecmp(var, "--foreground"))
        return TEXT_INK;
    if (!strcasecmp(var, "--text-secondary") || !strcasecmp(var, "--muted") ||
        !strcasecmp(var, "--muted-text") || !strcasecmp(var, "--textMuted") ||
        !strcasecmp(var, "--secondary-text"))
        return MUTED_INK;
    return -1;
}
bool theme_parse_css(const char *css, struct css_theme *out) {
    if (!css || !out) return false;
    bool preserve = out->identifier[0] || out->name[0] || out->has_colors ||
                    out->opacity >= 0 || out->diffusion >= 0 || out->intensity >= 0 ||
                    out->roundness >= 0 || out->tint >= 0;
    if (!preserve) css_theme_init(out);
    bool any = false;
    const char *p = css;
    while (*p) {
        if (p[0] == '/' && p[1] == '*') {
            const char *end = strstr(p + 2, "*/");
            if (!end) break;
            p = end + 2;
            continue;
        }
        if (p[0] == '-' && p[1] == '-') {
            const char *vstart = p;
            p += 2;
            while (*p && (isalnum((unsigned char)*p) || *p == '-' || *p == '_')) p++;
            size_t vlen = (size_t)(p - vstart);
            while (*p && isspace((unsigned char)*p)) p++;
            if (*p != ':' || vlen >= 64) continue;
            p++;
            while (*p && isspace((unsigned char)*p)) p++;
            const char *val_start = p;
            while (*p && *p != ';' && *p != '}' && *p != '\n' && *p != '\r') {
                if (p[0] == '/' && p[1] == '*') break;
                p++;
            }
            size_t val_len = (size_t)(p - val_start);
            while (val_len && isspace((unsigned char)val_start[val_len - 1])) val_len--;
            if (!val_len || val_len >= 128) continue;

            char var[64], val[128];
            memcpy(var, vstart, vlen);
            var[vlen] = 0;
            memcpy(val, val_start, val_len);
            val[val_len] = 0;

            int paint = map_css_var_to_paint(var);
            if (paint >= 0) {
                uint32_t c = 0;
                if (parse_css_color(val, &c)) {
                    out->colors[paint] = c;
                    out->color_set[paint] = true;
                    out->has_colors = true;
                    any = true;
                }
            } else if (!strcasecmp(var, "--glassOpacity") || !strcasecmp(var, "--glass-opacity") ||
                       !strcasecmp(var, "--window-opacity")) {
                if (parse_css_percent(val, 100, &out->opacity)) any = true;
            } else if (!strcasecmp(var, "--blur") || !strcasecmp(var, "--glass-blur") ||
                       !strcasecmp(var, "--backdrop-blur")) {
                if (parse_css_percent(val, 40, &out->diffusion)) any = true;
            } else if (!strcasecmp(var, "--glassIntensity") || !strcasecmp(var, "--glass-intensity") ||
                       !strcasecmp(var, "--glassAmount")) {
                if (parse_css_percent(val, 100, &out->intensity)) any = true;
            } else if (!strcasecmp(var, "--roundness") || !strcasecmp(var, "--borderRadius") ||
                       !strcasecmp(var, "--border-radius")) {
                if (parse_css_percent(val, 32, &out->roundness)) any = true;
            } else if (!strcasecmp(var, "--tint") || !strcasecmp(var, "--glassTint") ||
                       !strcasecmp(var, "--glass-tint")) {
                if (parse_css_percent(val, 100, &out->tint)) any = true;
            }
            continue;
        }
        p++;
    }
    return any;
}
static char *trim_yaml(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
    if (n >= 2 && ((*s == '"' && s[n - 1] == '"') || (*s == '\'' && s[n - 1] == '\''))) {
        s[n - 1] = 0;
        s++;
    }
    return s;
}
bool theme_parse_yml(const char *yml, struct css_theme *out) {
    if (!yml || !out) return false;
    css_theme_init(out);
    char copy[16384];
    size_t n = strlen(yml);
    if (!n || n >= sizeof copy) return false;
    memcpy(copy, yml, n + 1);
    bool in_sheets = false;
    bool got = false;
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        bool indented = (*line == ' ' || *line == '\t');
        char *s = line;
        while (*s == ' ' || *s == '\t' || *s == '\r') s++;
        if (!*s || *s == '#') continue;
        if (in_sheets && (indented || *s == '-')) {
            if (*s == '-') s++;
            char *v = trim_yaml(s);
            if (*v && !out->stylesheet[0] && !strstr(v, "..") && *v != '/') {
                COPY(out->stylesheet, v);
                got = true;
            }
            continue;
        }
        in_sheets = false;
        char *colon = strchr(s, ':');
        if (!colon) continue;
        *colon = 0;
        char *k = trim_yaml(s);
        char *v = trim_yaml(colon + 1);
        if (!strcasecmp(k, "identifier") && theme_valid_id(v)) {
            COPY(out->identifier, v);
            got = true;
        } else if (!strcasecmp(k, "name") && *v) {
            COPY(out->name, v);
            got = true;
        } else if (!strcasecmp(k, "author") && *v) {
            COPY(out->author, v);
            got = true;
        } else if (!strcasecmp(k, "version") && *v) {
            COPY(out->version, v);
            got = true;
        } else if (!strcasecmp(k, "stylesheet") && *v && !strstr(v, "..") && *v != '/') {
            COPY(out->stylesheet, v);
            got = true;
        } else if (!strcasecmp(k, "stylesheets")) {
            if (*v && *v != '[' && !strstr(v, "..") && *v != '/') {
                COPY(out->stylesheet, v);
                got = true;
            } else {
                in_sheets = true;
            }
        } else {
            char css_var[64];
            if (snprintf(css_var, sizeof css_var, "--%s", k) < (int)sizeof css_var) {
                int paint = map_css_var_to_paint(css_var);
                uint32_t c = 0;
                if (paint >= 0 && parse_css_color(v, &c)) {
                    out->colors[paint] = c;
                    out->color_set[paint] = true;
                    out->has_colors = true;
                    got = true;
                }
            }
        }
    }
    return got;
}
bool theme_apply_css_struct(struct app *a, const struct css_theme *ct) {
    if (!a || !a->controls || !ct) return false;
    bool applied = false;
    if (ct->has_colors) {
        struct colors *t = &a->controls->theme;
        for (int i = 0; i < PAINTS; i++) {
            if (ct->color_set[i]) {
                t->original[i] = ct->colors[i];
                a->controls->paint[i] = ct->colors[i];
                applied = true;
            }
        }
    }
    if (ct->opacity >= 0) {
        a->controls->view.opacity = ct->opacity;
        applied = true;
    }
    if (ct->diffusion >= 0) {
        a->diffusion = ct->diffusion;
        applied = true;
    }
    if (ct->intensity >= 0) {
        a->intensity = ct->intensity;
        applied = true;
    }
    if (ct->roundness >= 0) {
        a->roundness = ct->roundness;
        applied = true;
    }
    if (ct->tint >= 0) {
        a->tint = ct->tint;
        applied = true;
    }
    if (applied) {
        a->controls->changed = true;
        theme_apply(a);
    }
    return applied;
}
bool theme_import_css_string(struct app *a, const char *css, struct css_theme *parsed_out) {
    struct css_theme ct;
    css_theme_init(&ct);
    bool ok = theme_parse_css(css, &ct);
    if (parsed_out) *parsed_out = ct;
    if (!ok) return false;
    if (a && a->controls) {
        theme_apply_css_struct(a, &ct);
        COPY(a->status, "Applied CSS theme variables");
    }
    return true;
}
static bool read_small_file(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 || (size_t)st.st_size >= cap) {
        close(fd);
        return false;
    }
    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + got, (size_t)st.st_size - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            close(fd);
            return false;
        }
        got += (size_t)n;
    }
    close(fd);
    buf[got] = 0;
    return memchr(buf, 0, got) == NULL;
}
bool theme_import_dir(struct app *a, const char *theme_dir, struct css_theme *parsed_out) {
    if (!theme_dir || *theme_dir != '/') return false;
    struct css_theme ct;
    css_theme_init(&ct);
    char yml_path[PATH_MAX], css_path[PATH_MAX];
    char *buf = malloc(THEME_MAX_BYTES);
    if (!buf) return false;
    bool got = false;
    if (snprintf(yml_path, sizeof yml_path, "%s/theme.yml", theme_dir) < (int)sizeof yml_path &&
        read_small_file(yml_path, buf, THEME_MAX_BYTES)) {
        if (theme_parse_yml(buf, &ct)) got = true;
    }
    const char *sheet = ct.stylesheet[0] ? ct.stylesheet : "theme.css";
    if (!strstr(sheet, "..") && *sheet != '/' &&
        snprintf(css_path, sizeof css_path, "%s/%s", theme_dir, sheet) < (int)sizeof css_path &&
        read_small_file(css_path, buf, THEME_MAX_BYTES)) {
        if (theme_parse_css(buf, &ct)) got = true;
    }
    free(buf);
    if (parsed_out) *parsed_out = ct;
    if (!got) return false;
    if (a && a->controls) {
        theme_apply_css_struct(a, &ct);
        snprintf(a->status, sizeof a->status, "Reloaded theme · %s",
                 ct.name[0] ? ct.name : ct.identifier[0] ? ct.identifier : "CSS");
    }
    return true;
}
static bool themes_base_dir(const struct app *a, char out[PATH_MAX]) {
    if (a && a->root[0] == '/')
        return snprintf(out, PATH_MAX, "%s/themes", a->root) < PATH_MAX;
    const char *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    if (xdg && xdg[0] == '/')
        return snprintf(out, PATH_MAX, "%s/pear-music/themes", xdg) < PATH_MAX;
    if (home && home[0] == '/')
        return snprintf(out, PATH_MAX, "%s/.local/share/pear-music/themes", home) < PATH_MAX;
    return false;
}
json_t *theme_list_json(const struct app *a) {
    json_t *arr = json_array();
    if (!arr) return NULL;
    for (size_t i = 0; i < LEN(palette); i++) {
        json_array_append_new(arr, json_pack("{s:s,s:s,s:s}", "identifier", palette[i].name,
                                             "name", palette[i].name, "kind", "preset"));
    }
    char dir[PATH_MAX];
    if (!themes_base_dir(a, dir)) return arr;
    DIR *d = opendir(dir);
    if (!d) return arr;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.' || !theme_valid_id(de->d_name)) continue;
        char sub[PATH_MAX];
        if (snprintf(sub, sizeof sub, "%s/%s", dir, de->d_name) >= (int)sizeof sub) continue;
        struct stat st;
        if (lstat(sub, &st) || !S_ISDIR(st.st_mode)) continue;
        struct css_theme ct;
        css_theme_init(&ct);
        char yml[PATH_MAX], buf[16384];
        if (snprintf(yml, sizeof yml, "%s/theme.yml", sub) < (int)sizeof yml &&
            read_small_file(yml, buf, sizeof buf))
            theme_parse_yml(buf, &ct);
        json_array_append_new(arr, json_pack("{s:s,s:s,s:s,s:s,s:s}",
                                             "identifier", de->d_name,
                                             "name", ct.name[0] ? ct.name : de->d_name,
                                             "author", ct.author,
                                             "version", ct.version,
                                             "kind", "css"));
    }
    closedir(d);
    return arr;
}
static bool write_file_atomic_0600(const char *path, const char *data, size_t len) {
    char tmp[PATH_MAX];
    static unsigned seq;
    if (snprintf(tmp, sizeof tmp, "%s.tmp.%ld.%u", path, (long)getpid(), ++seq) >= (int)sizeof tmp)
        return false;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    (void)fchmod(fd, 0600);
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) {
            close(fd);
            unlink(tmp);
            return false;
        }
        off += (size_t)w;
    }
    bool ok = fsync(fd) == 0;
    if (close(fd) != 0 || !ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}
static void add_subwatch(const char *themes_dir, const char *subdir) {
    if (theme_watch_fd < 0 || !theme_valid_id(subdir)) return;
    for (int i = 0; i < THEME_MAX_SUBWATCH; i++)
        if (theme_subwatches[i].wd >= 0 && !strcmp(theme_subwatches[i].dir, subdir)) return;
    for (int i = 0; i < THEME_MAX_SUBWATCH; i++) {
        if (theme_subwatches[i].wd >= 0) continue;
        char path[PATH_MAX];
        if (snprintf(path, sizeof path, "%s/%s", themes_dir, subdir) >= (int)sizeof path) return;
        struct stat st;
        if (lstat(path, &st) || !S_ISDIR(st.st_mode)) return;
        int wd = inotify_add_watch(theme_watch_fd, path, IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
        if (wd >= 0) {
            theme_subwatches[i].wd = wd;
            COPY(theme_subwatches[i].dir, subdir);
        }
        return;
    }
}
bool theme_create_custom(struct app *a, const char *id, const char *name, const char *css) {
    if (!theme_valid_id(id)) return false;
    char base[PATH_MAX], dir[PATH_MAX], yml_path[PATH_MAX], css_path[PATH_MAX];
    if (!themes_base_dir(a, base)) return false;
    if (mkdir(base, 0700) < 0 && errno != EEXIST) return false;
    if (snprintf(dir, sizeof dir, "%s/%s", base, id) >= (int)sizeof dir) return false;
    if (mkdir(dir, 0700) < 0 && errno != EEXIST) return false;
    if (snprintf(yml_path, sizeof yml_path, "%s/theme.yml", dir) >= (int)sizeof yml_path ||
        snprintf(css_path, sizeof css_path, "%s/theme.css", dir) >= (int)sizeof css_path)
        return false;
    char yml[512];
    const char *label = (name && *name) ? name : id;
    int yn = snprintf(yml, sizeof yml,
                      "identifier: %s\nname: %s\nversion: 1.0.0\nstylesheets:\n  - theme.css\n",
                      id, label);
    if (yn <= 0 || (size_t)yn >= sizeof yml) return false;
    const char *css_text = (css && *css) ? css : ":root {\n  --accent: #fe119b;\n}\n";
    if (!write_file_atomic_0600(yml_path, yml, (size_t)yn) ||
        !write_file_atomic_0600(css_path, css_text, strlen(css_text)))
        return false;
    add_subwatch(base, id);
    return true;
}
bool theme_uninstall_custom(struct app *a, const char *id) {
    if (!theme_valid_id(id)) return false;
    char base[PATH_MAX], dir[PATH_MAX];
    if (!themes_base_dir(a, base)) return false;
    if (snprintf(dir, sizeof dir, "%s/%s", base, id) >= (int)sizeof dir) return false;
    struct stat st;
    if (lstat(dir, &st) || !S_ISDIR(st.st_mode)) return false;
    DIR *d = opendir(dir);
    if (!d) return false;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char child[PATH_MAX];
        if (snprintf(child, sizeof child, "%s/%s", dir, de->d_name) < (int)sizeof child)
            unlink(child);
    }
    closedir(d);
    return rmdir(dir) == 0;
}
bool theme_request_install_url(struct app *a, const char *url, char *out_id, size_t cap) {
    if (out_id && cap) out_id[0] = 0;
    if (!url || !*url || strlen(url) >= 512) return false;
    if (strstr(url, "..") || strchr(url, '\\')) return false;
    for (const unsigned char *q = (const unsigned char *)url; *q; q++)
        if (*q < 32 || *q == 127) return false;
    const char *rest = NULL;
    if (!strncasecmp(url, "cider-theme://", 14)) rest = url + 14;
    else if (!strncasecmp(url, "theme://", 8)) rest = url + 8;
    else if (!strncasecmp(url, "https://", 8)) rest = url + 8;
    else return false;
    while (*rest == '/') rest++;
    char id[129];
    size_t n = strcspn(rest, "/?#");
    if (!n || n >= sizeof id) return false;
    memcpy(id, rest, n);
    id[n] = 0;
    if (!theme_valid_id(id)) return false;
    if (out_id && cap) copy_text(out_id, cap, id);
    if (a) {
        snprintf(a->status, sizeof a->status, "Theme install pending consent · %s", id);
        a->dirty = true;
    }
    return true;
}
void theme_read(struct app *a, json_t *obj) {
    struct colors *t = &a->controls->theme;
    memcpy(t->original, palette[0].colors, sizeof t->original);
    if (a->accent) t->original[0] = a->accent;
    if (json_array_size(obj) == PAINTS)
        for (int i = 0; i < PAINTS; i++) {
            json_int_t x = json_integer_value(json_array_get(obj, i));
            if (x >= 0xff000000LL && x <= 0xffffffffLL) t->original[i] = x;
        }
    theme_apply(a);
}
json_t *theme_save(const struct app *a) {
    json_t *array = json_array();
    for (int i = 0; i < PAINTS; i++)
        json_array_append_new(array, json_integer(a->controls->theme.original[i]));
    return array;
}
const uint32_t *theme_preset_colors(int index) {
    return (unsigned)index < LEN(palette) ? palette[index].colors : NULL;
}
static const char *preset_detail(const char *name) {
    if (!strcmp(name, "Sumi")) return "Editorial dark · Vermilion";
    if (!strcmp(name, "Washi")) return "Editorial paper · Hanko red";
    return "Preset";
}
void theme_menu(struct app *a) {
    struct controls *c = a->controls;
    COPY(c->title, "Window and text colors");
    COPY(c->hint, "Press Apply to save. Pear adjusts contrast for readability.");
    button(a, ICON_CHECK, "Apply colors", THEME_SELECT, -1);
    for (int i = 0; i < PAINTS; i++) {
        uint32_t n = c->paint[i];
        char text[16];
        snprintf(text, sizeof text, "#%02X%02X%02X", n & 255, n >> 8 & 255, n >> 16 & 255);
        option(a, ICON_COUNT, fields[i], text, THEME_SELECT, i);
    }
    for (size_t i = 0; i < LEN(palette); i++)
        option(a, ICON_SETTINGS, palette[i].name, preset_detail(palette[i].name), THEME_SELECT, PAINTS + i);
}
void theme_choice(struct app *a, int which) {
    struct controls *c = a->controls;
    if (which == -2)
        memcpy(c->paint, c->theme.original, sizeof c->paint);
    else if (which == -1) {
        memcpy(c->theme.original, c->paint, sizeof c->paint);
        c->changed = true;
        theme_apply(a);
        return;
    } else if (which >= PAINTS)
        memcpy(c->paint, palette[which - PAINTS].colors, sizeof c->paint);
    else {
        c->swatch = which;
        open_menu(a, THEME_INPUT);
        COPY(c->title, fields[which]);
        return;
    }
    open_menu(a, THEME_PANEL);
}
bool theme_custom(struct app *a, const char *value) {
    uint32_t color;
    if (!parse_hex_color(value, &color)) return false;
    a->controls->paint[a->controls->swatch] = color;
    open_menu(a, THEME_PANEL);
    return true;
}

static bool load_theme_file(struct app *a, const char *path, const char *name) {
    if (!a || !a->controls) return false;
    json_error_t err;
    json_t *root = json_load_file(path, JSON_REJECT_DUPLICATES, &err);
    if (!root) return false;
    struct colors *t = &a->controls->theme;
    uint32_t next[PAINTS];
    memcpy(next, t->original, sizeof next);
    bool updated = false;

    json_t *arr = json_is_array(root) ? root : json_object_get(root, "colors");
    if (json_is_array(arr) && json_array_size(arr) == PAINTS) {
        updated = true;
        for (int i = 0; i < PAINTS; i++) {
            json_t *item = json_array_get(arr, i);
            if (json_is_integer(item)) {
                json_int_t x = json_integer_value(item);
                if (x >= 0xff000000LL && x <= 0xffffffffLL) next[i] = (uint32_t)x;
                else { updated = false; break; }
            } else if (json_is_string(item)) {
                if (!parse_hex_color(json_string_value(item), &next[i])) { updated = false; break; }
            } else {
                updated = false;
                break;
            }
        }
    } else if (json_is_object(root)) {
        static const char *const keys[PAINTS] = {"accent", "window", "sidebar", "panels",
                                                 "player", "text",   "muted"};
        for (int i = 0; i < PAINTS; i++) {
            json_t *item = json_object_get(root, keys[i]);
            if (json_is_string(item) && parse_hex_color(json_string_value(item), &next[i]))
                updated = true;
        }
    }

    json_decref(root);
    if (!updated) return false;
    memcpy(t->original, next, sizeof t->original);
    memcpy(a->controls->paint, next, sizeof a->controls->paint);
    a->controls->changed = true;
    theme_apply(a);
    snprintf(a->status, sizeof a->status, "Reloaded theme · %s", name);
    return true;
}

bool theme_watch_open(struct app *a) {
    if (!a || !a->ring || !*a->root || theme_watch_fd >= 0) return false;
    char dir[PATH_MAX];
    int n = snprintf(dir, sizeof dir, "%s/themes", a->root);
    if (n <= 0 || n >= (int)sizeof dir) return false;
    if (mkdir(dir, 0700) < 0 && errno != EEXIST) return false;
    int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd < 0) return false;
    int wd = inotify_add_watch(fd, dir, IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
    if (wd < 0) {
        close(fd);
        return false;
    }
    if (!ring_watch(a->ring, fd, POLLIN, THEME_WATCH_TAG, true)) {
        inotify_rm_watch(fd, wd);
        close(fd);
        return false;
    }
    theme_watch_fd = fd;
    theme_watch_wd = wd;
    for (int i = 0; i < THEME_MAX_SUBWATCH; i++) {
        theme_subwatches[i].wd = -1;
        theme_subwatches[i].dir[0] = 0;
    }
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) {
            if (de->d_name[0] != '.' && theme_valid_id(de->d_name)) add_subwatch(dir, de->d_name);
        }
        closedir(d);
    }
    return true;
}

void theme_watch_event(struct app *a, uint64_t tag, int res) {
    if (!a || tag != THEME_WATCH_TAG || theme_watch_fd < 0) return;
    if (res < 0) {
        theme_watch_close(a);
        return;
    }
    char base[PATH_MAX];
    if (snprintf(base, sizeof base, "%s/themes", a->root) >= (int)sizeof base) return;
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    for (;;) {
        ssize_t got = read(theme_watch_fd, buf, sizeof buf);
        if (got <= 0) break;
        for (char *p = buf; p < buf + got;) {
            const struct inotify_event *ev = (const struct inotify_event *)p;
            if (ev->len > 0 && !strchr(ev->name, '/')) {
                if (ev->wd == theme_watch_wd) {
                    if (ev->mask & IN_ISDIR) {
                        add_subwatch(base, ev->name);
                    } else {
                        const char *dot = strrchr(ev->name, '.');
                        char path[PATH_MAX];
                        if (dot && !strcmp(dot, ".json") &&
                            snprintf(path, sizeof path, "%s/%s", base, ev->name) < (int)sizeof path) {
                            load_theme_file(a, path, ev->name);
                        } else if (dot && !strcmp(dot, ".css") &&
                                   snprintf(path, sizeof path, "%s/%s", base, ev->name) < (int)sizeof path) {
                            char *css = malloc(THEME_MAX_BYTES);
                            if (css && read_small_file(path, css, THEME_MAX_BYTES))
                                theme_import_css_string(a, css, NULL);
                            free(css);
                        }
                    }
                } else {
                    for (int i = 0; i < THEME_MAX_SUBWATCH; i++) {
                        if (theme_subwatches[i].wd == ev->wd) {
                            const char *dot = strrchr(ev->name, '.');
                            if (!strcmp(ev->name, "theme.yml") || (dot && !strcmp(dot, ".css"))) {
                                char sub[PATH_MAX];
                                if (snprintf(sub, sizeof sub, "%s/%s", base, theme_subwatches[i].dir) <
                                    (int)sizeof sub)
                                    theme_import_dir(a, sub, NULL);
                            }
                            break;
                        }
                    }
                }
            }
            p += sizeof(struct inotify_event) + ev->len;
        }
    }
}

void theme_watch_close(struct app *a) {
    if (theme_watch_fd < 0) return;
    if (a && a->ring) ring_unwatch(a->ring, THEME_WATCH_TAG);
    for (int i = 0; i < THEME_MAX_SUBWATCH; i++) {
        if (theme_subwatches[i].wd >= 0) {
            inotify_rm_watch(theme_watch_fd, theme_subwatches[i].wd);
            theme_subwatches[i].wd = -1;
            theme_subwatches[i].dir[0] = 0;
        }
    }
    if (theme_watch_wd >= 0) inotify_rm_watch(theme_watch_fd, theme_watch_wd);
    close(theme_watch_fd);
    theme_watch_fd = -1;
    theme_watch_wd = -1;
}

bool theme_select_name(struct app *a, const char *name) {
    if (!a || !a->controls || !name || !*name) return false;
    for (size_t i = 0; i < LEN(palette); i++) {
        if (!strcasecmp(palette[i].name, name)) {
            memcpy(a->controls->theme.original, palette[i].colors, sizeof a->controls->theme.original);
            memcpy(a->controls->paint, palette[i].colors, sizeof a->controls->paint);
            theme_apply(a);
            return true;
        }
    }
    return false;
}
