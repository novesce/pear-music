// SPDX-License-Identifier: GPL-3.0-only
// Host-libc helper only. Launched by cider_runtime.c in a fresh offline
// bubblewrap namespace. No browser profile, X display or plugin filesystem.
// Load WebKitGTK at runtime so the native player never links GUI toolkits.
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <unistd.h>

__asm__(".section .rodata\n"
        "pear_plugin_host:\n.incbin \"../src/Cider/host.js\"\n.byte 0\n.previous");
extern const char pear_plugin_host[];
static char channel[49];
static void *window, *view;
static bool loaded;
static void (*evaluate)(void *, const char *, long, void *, void *, void *, void *, void *);
static char *(*as_text)(void *);
static void (*release)(void *), (*deny)(void *), (*cancel)(void *);
static void (*present)(void *), (*visible)(void *, int), (*minimize)(void *), (*maximize)(void *),
    (*restore)(void *), (*set_title)(void *, const char *);
static int (*maximized)(void *);
static unsigned (*watch)(int, unsigned, int (*)(int, unsigned, void *), void *);
static int read_line(int, unsigned, void *);

static void bind_symbol(const char *name, void *dest) {
    void *fn = dlsym(RTLD_DEFAULT, name);
    if (!fn) _exit(4);
    memcpy(dest, &fn, sizeof fn);
}
#define RESOLVE(name, f) bind_symbol(#name, &(f))
#define USE(type, name, args)                                                                          \
    type(*name) args;                                                                                  \
    RESOLVE(name, name)

// Quote all text before embedding it as a string literal. No plugin code or
// plugin-supplied markup is evaluated in the privileged outer document.
static char *quoted(const char *s) {
    size_t n = strlen(s), need = n + 3;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = s[i];
        if (c == '"' || c == '\\' || c == '<' || c < 32) need += 5;
    }
    char *out = malloc(need);
    if (!out) _exit(5);
    char *p = out;
    *p++ = '"';
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = s[i];
        if (c == '"' || c == '\\' || c == '<' || c < 32) {
            snprintf(p, 7, "\\u%04x", c);
            p += 6;
        } else
            *p++ = c;
    }
    *p++ = '"';
    *p = 0;
    return out;
}
static char *page(void) {
    static const char inner[] =
        "<!doctype html><meta charset=utf-8><style>html{color-scheme:dark;font:16px "
        "system-ui;color:#f5edf4;background:#151318}body{margin:20px}button{padding:8px "
        "14px;background:#3b2c3d;color:inherit;border:0;border-radius:6px;cursor:pointer}</style>"
        "<body><script>addEventListener('message',function "
        "boot(e){if(e.source!==parent||e.data?.type!=='init')return;"
        "for(const event of ['copy','cut','paste','dragover','drop'])"
        "addEventListener(event,e=>{e.preventDefault();e.stopImmediatePropagation()},true);"
        "removeEventListener('message',boot);window.pear=e.data.pear;\n%s\n});</script>";
    static const char outer[] =
        "<!doctype html><meta charset=utf-8>"
        "<meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; script-src "
        "'unsafe-inline' blob: data:; style-src 'unsafe-inline' data:; img-src data: blob:; font-src "
        "data:; frame-src 'self' about:; connect-src 'none'; base-uri 'none'; form-action 'none'\">"
        "<style>*{margin:0;border:0}body{background:#151318}iframe{height:100vh;width:100vw;display:"
        "block}</style>"
        "<iframe sandbox=\"allow-scripts\" referrerpolicy=\"no-referrer\"></iframe>"
        "<script>(()=>{const "
        "frame=document.querySelector('iframe'),post=s=>webkit.messageHandlers.pear.postMessage('%s'+s)"
        ";"
        "window.deliver=data=>data.type==='ping'?post('pong'):frame.contentWindow.postMessage(data,'*')"
        ";"
        "frame.onload=()=>post('loaded');addEventListener('message',e=>{"
        "if(e.source!==frame.contentWindow||!e.data||typeof e.data!=='object')return;"
        "const "
        "line=JSON.stringify(e.data);if(line.length<65000)post(line);});frame.srcdoc=%s;})()</script>";
    char *frame, *html;
    if (asprintf(&frame, inner, pear_plugin_host) < 0) _exit(5);
    char *literal = quoted(frame);
    free(frame);
    if (asprintf(&html, outer, channel, literal) < 0) _exit(5);
    free(literal);
    return html;
}
static void message(void *mgr, void *result, void *arg) {
    (void)mgr;
    (void)arg;
    char *s = as_text(result);
    if (!s) return;
    if (!strncmp(s, channel, 48)) {
        const char *text = s + 48;
        if (!strcmp(text, "loaded")) {
            if (!loaded && !watch(0, 1 | 8 | 16, read_line, NULL)) _exit(5);
            loaded = true;
        } else if (*text && strlen(text) < 65536 && !strpbrk(text, "\r\n")) {
            if (puts(text) < 0 || fflush(stdout)) _exit(0);
        }
    }
    release(s);
}
// A trusted GTK event reaches us before the untrusted frame sees the click.
// Scripted DOM events never run through this GTK controller.
static void clicked(void *controller, int n, double x, double y, void *data) {
    (void)controller;
    (void)n;
    (void)x;
    (void)y;
    (void)data;
    if (puts("gesture") < 0 || fflush(stdout)) _exit(0);
}
static int key_pressed(void *controller, unsigned key, unsigned code, unsigned state, void *data) {
    (void)code;
    (void)state;
    if (key == 32 || key == 0xff0d || key == 0xff8d) clicked(controller, 1, 0, 0, data);
    return 0;
}
static int reject(void *w, void *request, void *data) {
    (void)w;
    (void)data;
    deny(request);
    return 1;
}
static int no_files(void *w, void *request, void *data) {
    (void)w;
    (void)data;
    cancel(request);
    return 1;
}
static int ignore(void *w, void *request, void *data) {
    (void)w;
    (void)request;
    (void)data;
    return 1;
}
static void deliver(const char *line) {
    if (!strcmp(line, "show"))
        present(window);
    else if (!strcmp(line, "hide"))
        visible(window, 0);
    else if (!strcmp(line, "minimize"))
        minimize(window);
    else if (!strcmp(line, "maximize"))
        (maximized(window) ? restore : maximize)(window);
    else if (!strncmp(line, "title:", 6) && set_title && line[6])
        set_title(window, line + 6);
    else if (*line == '{') {
        char *s = quoted(line), *js;
        if (asprintf(&js, "window.deliver(JSON.parse(%s))", s) < 0) _exit(5);
        free(s);
        evaluate(view, js, -1, NULL, NULL, NULL, NULL, NULL);
        free(js);
    }
}
static int read_line(int fd, unsigned events, void *data) {
    (void)data;
    (void)events;
    static size_t used, capacity;
    static char *line;
    char chunk[32768];
    ssize_t n = read(fd, chunk, sizeof chunk);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 1;
    if (n <= 0) _exit(0);
    if (capacity <= used + (size_t)n) {
        capacity = capacity ? capacity * 2 : 65536;
        if (capacity > 64u * 1024 * 1024 || !(line = realloc(line, capacity))) _exit(4);
    }
    for (ssize_t i = 0; i < n; i++) {
        if (chunk[i] == '\n') {
            line[used] = 0;
            deliver(line);
            used = 0;
            if (capacity > 262144) {
                capacity = 65536;
                if (!(line = realloc(line, capacity))) _exit(5);
            }
        } else
            line[used++] = chunk[i];
    }
    return 1;
}
int main(void) {
    if (!getenv("PEAR_PLUGIN_PROCESS") || strcmp(getenv("PEAR_PLUGIN_PROCESS"), "1") ||
        !getenv("WAYLAND_DISPLAY") || getenv("DISPLAY") || prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1)
        return 1;
    unsigned char key[24];
    if (getrandom(key, sizeof key, 0) != sizeof key) return 1;
    for (unsigned i = 0; i < sizeof key; i++)
        snprintf(channel + i * 2, 3, "%02x", key[i]);
    if (!dlopen("libwebkitgtk-6.0.so.4", RTLD_NOW | RTLD_GLOBAL)) return 2;
    USE(int, gtk_init_check, (void));
    USE(void *, gtk_window_new, (void));
    USE(void, gtk_window_set_default_size, (void *, int, int));
    USE(void, gtk_window_set_hide_on_close, (void *, int));
    USE(void, gtk_window_set_title, (void *, const char *));
    USE(void, gtk_window_set_child, (void *, void *));
    USE(unsigned long, g_signal_connect_data,
        (void *, const char *, void (*)(void), void *, void *, int));
    USE(int, g_main_context_iteration, (void *, int));
    USE(void *, webkit_web_view_new, (void));
    USE(void *, webkit_web_view_get_settings, (void *));
    USE(void *, webkit_web_view_get_user_content_manager, (void *));
    USE(int, webkit_user_content_manager_register_script_message_handler,
        (void *, const char *, void *));
    USE(void, webkit_web_view_load_html, (void *, const char *, const char *));
    RESOLVE(g_unix_fd_add, watch);
    RESOLVE(g_free, release);
    RESOLVE(gtk_window_present, present);
    RESOLVE(gtk_widget_set_visible, visible);
    RESOLVE(gtk_window_minimize, minimize);
    RESOLVE(gtk_window_maximize, maximize);
    RESOLVE(gtk_window_unmaximize, restore);
    RESOLVE(gtk_window_is_maximized, maximized);
    RESOLVE(gtk_window_set_title, set_title);
    RESOLVE(webkit_permission_request_deny, deny);
    RESOLVE(webkit_file_chooser_request_cancel, cancel);
    RESOLVE(webkit_web_view_evaluate_javascript, evaluate);
    RESOLVE(jsc_value_to_string, as_text);
    if (!gtk_init_check()) return 3;
    window = gtk_window_new();
    view = webkit_web_view_new();
    if (!window || !view) return 3;
    gtk_window_set_default_size(window, 780, 610);
    gtk_window_set_hide_on_close(window, 1);
    gtk_window_set_title(window, "Pear Music · Cider plugin");
    gtk_window_set_child(window, view);
    void *settings = webkit_web_view_get_settings(view);
#define DISABLE(setting)                                                                               \
    do {                                                                                               \
        USE(void, webkit_settings_set_##setting, (void *, int));                                       \
        webkit_settings_set_##setting(settings, 0);                                                    \
    } while (0)
    DISABLE(enable_media_stream);
    DISABLE(enable_webrtc);
    DISABLE(javascript_can_access_clipboard);
    DISABLE(javascript_can_open_windows_automatically);
    DISABLE(enable_media);
    void *mgr = webkit_web_view_get_user_content_manager(view);
#define SIGNAL(obj, name, fn) g_signal_connect_data(obj, name, (void (*)(void))fn, NULL, NULL, 0)
    USE(void *, gtk_gesture_click_new, (void));
    USE(void *, gtk_event_controller_key_new, (void));
    USE(void, gtk_event_controller_set_propagation_phase, (void *, int));
    USE(void, gtk_widget_add_controller, (void *, void *));
    void *click = gtk_gesture_click_new(), *keyboard = gtk_event_controller_key_new();
    SIGNAL(click, "pressed", clicked);
    SIGNAL(keyboard, "key-pressed", key_pressed);
    gtk_event_controller_set_propagation_phase(click, 1);
    gtk_event_controller_set_propagation_phase(keyboard, 1);
    gtk_widget_add_controller(view, click);
    gtk_widget_add_controller(view, keyboard);
    SIGNAL(mgr, "script-message-received::pear", message);
    SIGNAL(view, "permission-request", reject);
    SIGNAL(view, "run-file-chooser", no_files);
    SIGNAL(view, "context-menu", ignore);
    SIGNAL(view, "script-dialog", ignore);
    if (!webkit_user_content_manager_register_script_message_handler(mgr, "pear", NULL)) return 4;
    char *html = page();
    webkit_web_view_load_html(view, html, "https://pear.invalid/");
    free(html);
    for (;;)
        g_main_context_iteration(NULL, 1);
}
