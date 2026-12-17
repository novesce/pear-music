// SPDX-License-Identifier: GPL-3.0-only
#include "keys.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

enum { CONTROL = 1, SHIFT = 2, ALT = 4, META = 8 };
// C# profile keys use stable command IDs. Keep labels and key defaults in
// the generated desktop table, so localization cannot break saved shortcuts.
static const char *const ids[CMD_COUNT] = {
    [CMD_FIND] = "find",
    [CMD_COMMANDS] = "commands",
    [CMD_SETTINGS] = "settings",
    [CMD_TOOLS] = "tools",
    [CMD_ATMOS] = "atmos",
    [CMD_MIX] = "mix",
    [CMD_STUDIO] = "studio",
    [CMD_LYRICEDITOR] = "lyricEditor",
    [CMD_IMMERSIVE] = "immersive",
    [CMD_PLUGIN_REHEARSAL_0] = "plugin:rehearsal:0",
    [CMD_PLUGIN_REHEARSAL_1] = "plugin:rehearsal:1",
    [CMD_PLUGIN_REHEARSAL_2] = "plugin:rehearsal:2",
    [CMD_PLUGINS] = "plugins",
    [CMD_CIDER] = "cider",
    [CMD_LASTFM] = "lastFm",
    [CMD_LYRICS] = "lyrics",
    [CMD_OUTPUTS] = "outputs",
    [CMD_SMART] = "smart",
    [CMD_STATS] = "stats",
    [CMD_ROOM] = "room",
    [CMD_API] = "api",
    [CMD_SAVEPLAYLIST] = "savePlaylist",
    [CMD_DETAILS] = "details",
    [CMD_TOGGLE] = "toggle",
    [CMD_NEXT] = "next",
    [CMD_PREVIOUS] = "previous",
    [CMD_FORWARD] = "forward",
    [CMD_REWIND] = "rewind",
    [CMD_UP] = "up",
    [CMD_DOWN] = "down",
    [CMD_MUTE] = "mute",
    [CMD_HEART] = "heart",
    [CMD_QUEUE] = "queue",
    [CMD_ADD] = "add",
    [CMD_MINI] = "mini",
    [CMD_DOWNLOADS] = "downloads",
    [CMD_LOCAL] = "local",
    [CMD_SIDE] = "side",
    [CMD_SHUFFLE] = "shuffle",
    [CMD_REPEAT] = "repeat",
    [CMD_BACKPAGE] = "backPage",
    [CMD_NEXTPAGE] = "nextPage",
    [CMD_ALBUMS] = "albums",
    [CMD_ARTISTS] = "artists",
    [CMD_APPLELISTS] = "appleLists",
    [CMD_WEB] = "web",
    [CMD_HOME] = "home",
    [CMD_FAVORITES] = "favorites",
    [CMD_APPLEFAVORITES] = "appleFavorites",
    [CMD_HISTORY] = "history",
    [CMD_CHART] = "chart",
    [CMD_RADIO] = "radio",
    [CMD_VIDEOS] = "videos",
};
static const struct {
    xkb_keysym_t key;
    const char *name, *label;
} special[] = {{XKB_KEY_Up, "Up", "Up"},
               {XKB_KEY_Down, "Down", "Down"},
               {XKB_KEY_Right, "Right", "Right"},
               {XKB_KEY_Left, "Left", "Left"},
               {XKB_KEY_Home, "Home", "Home"},
               {XKB_KEY_End, "End", "End"},
               {XKB_KEY_Page_Up, "PageUp", "PageUp"},
               {XKB_KEY_Page_Down, "PageDown", "PageDown"},
               {XKB_KEY_Insert, "Insert", "Insert"},
               {XKB_KEY_Delete, "Delete", "Delete"},
               {XKB_KEY_space, "Space", "Space"},
               {XKB_KEY_comma, "OemComma", ","},
               {XKB_KEY_period, "OemPeriod", "."},
               {XKB_KEY_semicolon, "OemSemicolon", ";"},
               {XKB_KEY_equal, "OemPlus", "="},
               {XKB_KEY_minus, "OemMinus", "-"},
               {XKB_KEY_slash, "OemQuestion", "/"},
               {XKB_KEY_backslash, "OemPipe", "\\"},
               {XKB_KEY_bracketleft, "OemOpenBrackets", "["},
               {XKB_KEY_bracketright, "OemCloseBrackets", "]"},
               {XKB_KEY_apostrophe, "OemQuotes", "'"},
               {XKB_KEY_grave, "OemTilde", "`"},
               {XKB_KEY_XF86AudioPlay, "MediaPlayPause", "MediaPlayPause"},
               {XKB_KEY_XF86AudioNext, "MediaNextTrack", "MediaNextTrack"},
               {XKB_KEY_XF86AudioPrev, "MediaPreviousTrack", "MediaPreviousTrack"},
               {XKB_KEY_XF86AudioStop, "MediaStop", "MediaStop"}};
#define COUNT(x) (sizeof(x) / sizeof *(x))
static xkb_keysym_t symbol(xkb_keysym_t key, unsigned mods) {
    if (key == XKB_KEY_XF86AudioPause) return XKB_KEY_XF86AudioPlay;
    if ((mods & SHIFT) && key > 0 && key < 128) {
        // Compare the underlying XKB key for Shift + punctuation.
        static const char shifted[] = "!@#$%^&*()_+{}|:\"<>?~";
        static const char base[] = "1234567890-=[]\\;',./`";
        _Static_assert(sizeof shifted == sizeof base, "shifted keys");
        const char *s = strchr(shifted, (int)key);
        if (s) return (unsigned)base[s - shifted];
    }
    return xkb_keysym_to_lower(key);
}
static xkb_keysym_t assigned(const struct pear_keys *k, int id) {
    return k->custom[id].key ? k->custom[id].key : shortcuts[id].key;
}
static unsigned modifiers(const struct pear_keys *k, int id) {
    return k->custom[id].key ? k->custom[id].mods : shortcuts[id].mods;
}
const char *keys_label(const struct pear_keys *k, int id) {
    if (id < 0 || id >= CMD_COUNT) return "";
    return k->custom[id].key ? k->custom[id].label : shortcuts[id].shortcut;
}
static bool functional(xkb_keysym_t key) {
    return (key >= XKB_KEY_F1 && key <= XKB_KEY_F24) || key == XKB_KEY_XF86AudioPlay ||
           key == XKB_KEY_XF86AudioStop || key == XKB_KEY_XF86AudioNext || key == XKB_KEY_XF86AudioPrev;
}
static bool valid(int id, xkb_keysym_t key, unsigned mods) {
    if (id < 0 || id >= CMD_COUNT || mods > 15) return false;
    if ((mods == CONTROL && key == XKB_KEY_v) || (mods == (CONTROL | SHIFT) && key == XKB_KEY_q) ||
        (mods == ALT && key == XKB_KEY_F4) || (mods == SHIFT && key == XKB_KEY_F10))
        return false;
    if (functional(key)) return true;
    return (mods & (CONTROL | ALT | META)) || (key == XKB_KEY_space && !mods && id == CMD_TOGGLE);
}
static bool format(char out[48], xkb_keysym_t key, unsigned mods, bool legacy) {
    char suffix[8];
    const char *name = suffix;
    if (key >= XKB_KEY_F1 && key <= XKB_KEY_F24)
        snprintf(suffix, sizeof suffix, "F%u", key - XKB_KEY_F1 + 1);
    else if (key >= XKB_KEY_0 && key <= XKB_KEY_9)
        snprintf(suffix, sizeof suffix, "%s%c", legacy ? "D" : "", (int)key);
    else if (key >= XKB_KEY_a && key <= XKB_KEY_z)
        snprintf(suffix, sizeof suffix, "%c", (int)xkb_keysym_to_upper(key));
    else {
        name = NULL;
        for (size_t i = 0; i < COUNT(special); i++)
            if (key == special[i].key) name = legacy ? special[i].name : special[i].label;
        if (!name) return false;
    }
    int n = snprintf(out, 48, "%s%s%s%s%s", mods & CONTROL ? "Ctrl+" : "", mods & SHIFT ? "Shift+" : "",
                     mods & ALT ? "Alt+" : "", mods & META ? "Meta+" : "", name);
    return n > 0 && n < 48;
}
int keys_match(const struct pear_keys *k, xkb_keysym_t key, unsigned mods, bool typing) {
    key = symbol(key, mods);
    if (typing) {
        if (!(mods & (CONTROL | ALT | META)) || key == XKB_KEY_space || key == XKB_KEY_Insert ||
            key == XKB_KEY_Delete || key == XKB_KEY_Home || key == XKB_KEY_End || key == XKB_KEY_Left ||
            key == XKB_KEY_Right || key == XKB_KEY_Up || key == XKB_KEY_Down ||
            key == XKB_KEY_Page_Up || key == XKB_KEY_Page_Down)
            return -1;
        if (mods == CONTROL && (key == XKB_KEY_a || key == XKB_KEY_c || key == XKB_KEY_x ||
                                key == XKB_KEY_v || key == XKB_KEY_z || key == XKB_KEY_y))
            return -1;
    }
    for (int i = 0; i < CMD_COUNT; i++)
        if (modifiers(k, i) == mods && assigned(k, i) == key) return i;
    return -1;
}
static int set(struct pear_keys *k, int id, xkb_keysym_t key, unsigned mods, bool resolving) {
    char label[48];
    if (!valid(id, key, mods) || !format(label, key, mods, false)) return KEYS_INVALID;
    if (!resolving) {
        int conflict = keys_match(k, key, mods, false);
        if (conflict >= 0 && conflict != id) return conflict;
    }
    if (key == shortcuts[id].key && mods == shortcuts[id].mods) {
        memset(k->custom + id, 0, sizeof k->custom[id]);
    } else {
        k->custom[id].mods = mods;
        k->custom[id].key = key;
        strcpy(k->custom[id].label, label);
    }
    return KEYS_SET;
}
int keys_assign(struct pear_keys *k, int id, xkb_keysym_t key, unsigned mods) {
    if (key == XKB_KEY_Escape) return KEYS_CANCEL;
    if ((key >= XKB_KEY_Shift_L && key <= XKB_KEY_Hyper_R) || key == XKB_KEY_ISO_Level3_Shift ||
        key == XKB_KEY_NoSymbol)
        return KEYS_WAIT;
    return set(k, id, symbol(key, mods), mods, false);
}
int keys_reset(struct pear_keys *k, int id) {
    if (id < 0 || id >= CMD_COUNT) return KEYS_INVALID;
    return set(k, id, shortcuts[id].key, shortcuts[id].mods, false);
}
static xkb_keysym_t decode(const char *name) {
    if (!*name) return 0;
    if ((name[0] == 'D' || name[0] == 'd') && name[1] >= '0' && name[1] <= '9' && !name[2])
        return name[1];
    if (!name[1] && (unsigned char)name[0] < 128) return (unsigned char)name[0];
    if (name[0] == 'F' || name[0] == 'f') {
        unsigned n = 0;
        for (const char *p = name + 1; *p; p++) {
            if (*p < '0' || *p > '9' || n > 2) return 0;
            n = n * 10 + (unsigned)(*p - '0');
        }
        if (n >= 1 && n <= 24) return XKB_KEY_F1 + n - 1;
    }
    for (size_t i = 0; i < COUNT(special); i++)
        if (!strcasecmp(name, special[i].name) || !strcasecmp(name, special[i].label))
            return special[i].key;
    return 0;
}
static void parse(struct pear_keys *k, int id, const char *s) {
    if (!s || !*s || strlen(s) >= 48) return;
    char buf[48];
    strcpy(buf, s);
    char *piece = buf, *sep;
    unsigned mods = 0;
    while ((sep = strchr(piece, '+'))) {
        *sep = 0;
        unsigned mod = 0;
        if (!strcasecmp(piece, "Ctrl") || !strcasecmp(piece, "Control"))
            mod = CONTROL;
        else if (!strcasecmp(piece, "Shift"))
            mod = SHIFT;
        else if (!strcasecmp(piece, "Alt"))
            mod = ALT;
        else if (!strcasecmp(piece, "Meta") || !strcasecmp(piece, "Super") || !strcasecmp(piece, "Win"))
            mod = META;
        if (!mod || (mods & mod)) return;
        mods |= mod;
        piece = sep + 1;
    }
    set(k, id, symbol(decode(piece), mods), mods, true);
}
void keys_load(struct pear_keys *k, json_t *raw) {
    memset(k, 0, sizeof *k);
    json_t *legacy = NULL;
    if (json_is_string(raw) && json_string_length(raw) <= 8192)
        raw = legacy =
            json_loadb(json_string_value(raw), json_string_length(raw), JSON_REJECT_DUPLICATES, NULL);
    if (json_is_object(raw)) {
        for (int i = 0; i < CMD_COUNT; i++)
            if (ids[i]) parse(k, i, json_string_value(json_object_get(raw, ids[i])));
        // Resolve as a batch so switching two keys works regardless of order.
        // Revert invalid collisions until every surviving assignment is unique.
        bool conflict;
        do {
            conflict = false;
            for (int i = 0; i < CMD_COUNT; i++)
                if (k->custom[i].key) {
                    for (int j = 0; j < CMD_COUNT; j++) {
                        if (i == j || assigned(k, i) != assigned(k, j) ||
                            modifiers(k, i) != modifiers(k, j))
                            continue;
                        memset(k->custom + i, 0, sizeof k->custom[i]);
                        memset(k->custom + j, 0, sizeof k->custom[j]);
                        conflict = true;
                        break;
                    }
                }
        } while (conflict);
    }
    json_decref(legacy);
}
json_t *keys_save(const struct pear_keys *k) {
    json_t *root = json_object();
    if (!root) return NULL;
    for (int i = 0; i < CMD_COUNT; i++)
        if (k->custom[i].key) {
            char seq[48];
            if (!ids[i] || !format(seq, k->custom[i].key, k->custom[i].mods, true) ||
                json_object_set_new(root, ids[i], json_string(seq))) {
                json_decref(root);
                return NULL;
            }
        }
    return root;
}
