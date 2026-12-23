// SPDX-License-Identifier: GPL-3.0-only
#include "panels.h"
#include "songinfo.h"
#include "airplay2.h"
#include "cast.h"
#include "cast_wire.h"
#include "cider.h"
#include "deeplink.h"
#include "desktop.h"
#include "a11y.h"
#include "popover.h"
#include "discord.h"
#include "remote.h"
#include "rpc.h"
#include "scrobble.h"
#include "studio.h"
#include "sing.h"
#include "gecko.h"
#include "library.h"
#include "room.h"
#include "fm.h"
#include "community.h"
#include "lyrics.h"
#include "firefox.h"
#include "apple_api.h"
#include "tray.h"
#include "updater.h"
#include <fontconfig/fontconfig.h>
#include <fribidi.h>
#include <hb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const presets[] = {"Flat", "Warm", "Clarity", "Deep bass", "Vocal"};
static const int8_t gains[][10] = {{0},
                                   {3, 3, 2, 1, 0, 0, 0, 0, -1, -1},
                                   {0, 0, -1, -2, 0, 1, 2, 2, 1, 0},
                                   {6, 5, 3, 0, -1, 0, 1, 0, 0, 0},
                                   {-3, -2, -1, 0, 2, 3, 3, 1, 0, -1}};
static const char *toggle(bool on) { return on ? "On" : "Off"; }
static const char *const frequency[] = {"31 Hz", "63 Hz", "125 Hz", "250 Hz", "500 Hz",
                                        "1 kHz", "2 kHz", "4 kHz",  "8 kHz",  "16 kHz"};

static bool *mix_switch(struct mix_options *m, int index) {
    bool *field[] = {&m->enabled, &m->apple,     &m->adaptive, &m->energy, &m->skips,
                     &m->albums,  &m->playlists, &m->live,     &m->dj, &m->autoplay};
    return field[index];
}
static void mix_settings(struct app *a, enum sheet page) {
    struct controls *c = a->controls;
    struct mix_options *m = &c->draft;
    const char *labels[] = {"Auto Mix",     "Apple Music crossfade", "Beat detection",
                            "Energy boost", "Mix on skip",           "Within an album",
                            "Playlists",    "Live albums",           "DJ mixes", "Autoplay suggestions"};
    char value[48];
    if (page == MIX_EXCLUSIONS) {
        COPY(c->title, "When to mix");
        COPY(c->hint, "Choose which transitions can overlap.");
        for (int i = 4; i < (int)LEN(labels); i++)
            option(a, ICON_MUSIC, labels[i], toggle(*mix_switch(m, i)), MIX_TOGGLE, i);
        button(a, ICON_LEFT, "Back to Auto Mix", OPEN, AUTO_MIX);
    } else if (page == AUTO_MIX) {
        COPY(c->title, "Auto Mix");
        COPY(c->hint, "Apple Music uses the available ending, up to 10 seconds.");
        option(a, ICON_CHECK, "Apply settings", "Next transition", MIX_SAVE, 0);
        for (int i = 0; i < 4; i++)
            option(a, ICON_SOUND, labels[i], toggle(*mix_switch(m, i)), MIX_TOGGLE, i);
        snprintf(value, sizeof value, "%d s", m->seconds);
        option(a, ICON_TIMER, "Transition length", value, OPEN, MIX_DURATION_PANEL);
        snprintf(value, sizeof value, "%d%%", m->tempo);
        option(a, ICON_MUSIC, "Tempo sensitivity", value, OPEN, MIX_TEMPO);
        snprintf(value, sizeof value, "%d%%", m->loudness);
        option(a, ICON_SOUND, "Loudness matching", value, OPEN, MIX_LEVEL);
        button(a, ICON_LIST, "When to mix", OPEN, MIX_EXCLUSIONS);
        button(a, ICON_OPEN, "Import Cider Auto Mix settings", OPEN, MIX_IMPORT);
        button(a, ICON_RELOAD, "Reset settings", MIX_RESET, 0);
        button(a, ICON_PLAY, "Preview selected local pair", RUN_MIX, 0);
        button(a, ICON_OPEN, "Choose local tracks", GO, FILES);
    } else {
        bool seconds = page == MIX_DURATION_PANEL;
        COPY(c->title, seconds             ? "Transition length"
                       : page == MIX_TEMPO ? "Tempo sensitivity"
                                           : "Loudness matching");
        int selected = seconds ? m->seconds : page == MIX_TEMPO ? m->tempo : m->loudness;
        for (int i = seconds ? 1 : 0; i <= 10; i++) {
            int amount = seconds ? i : i * 10;
            if (seconds)
                snprintf(value, sizeof value, "%d second%s", amount, amount == 1 ? "" : "s");
            else
                snprintf(value, sizeof value, "%d%%", amount);
            option(a, ICON_SOUND, value, amount == selected ? "Selected" : "", MIX_SET, amount);
        }
    }
}
void cider_commands(struct app *a, const char *query) {
    const struct cider_view *v = cider_view(a);
    if (!v || !v->ready) return;
    for (int i = 0; i < v->count; i++) {
        if (query && *query && !strcasestr(v->labels[i], query) && !strcasestr(v->name, query)) continue;
        option(a, ICON_COMMAND, v->labels[i], v->name, CIDER_INVOKE, i);
    }
}
// Show the exact clipboard payload in short chunks. Escape controls, backslashes
// and non-ASCII bytes so hidden line breaks and directional overrides are visible.
static void preview(struct app *a) {
    struct controls *c = a->controls;
    COPY(c->title, "Review plugin text");
    COPY(c->hint, "Escaped bytes are shown as backslash and hex digits.");
    const unsigned char *data = (const unsigned char *)c->copy_review;
    char line[25];
    int n = 0;
    button(a, ICON_CLOSE, "Discard", CIDER_DISCARD, 0);
    for (; *data; data++) {
        if (n > 19) {
            line[n] = 0;
            button(a, ICON_MUSIC, line, TEXT_ONLY, 0);
            n = 0;
        }
        if (*data < 32 || *data >= 127 || *data == 92)
            n += snprintf(line + n, sizeof line - n, "\\x%02x", *data);
        else
            line[n++] = *data;
        if (c->count + 2 >= (int)LEN(c->items)) {
            button(a, ICON_CLOSE, "Text too long to review safely", TEXT_ONLY, 0);
            return;
        }
    }
    line[n] = 0;
    if (n) button(a, ICON_MUSIC, line, TEXT_ONLY, 0);
    button(a, ICON_CHECK, "Copy original text", CIDER_WRITE, 0);
}
void panel_menu(struct app *a, enum sheet page) {
    struct controls *c = a->controls;
    const struct cider_view *v = cider_view(a);
    char label[80];
    switch (page) {
    case CLOUD_POSITION:
        cloud_menu(a, page);
        break;
    case MIX_IMPORT:
        text_entry(a, "Import Auto Mix", "Paste Cider settings JSON with Ctrl+V");
        break;
    case AUTO_MIX:
    case MIX_EXCLUSIONS:
    case MIX_DURATION_PANEL:
    case MIX_TEMPO:
    case MIX_LEVEL:
        mix_settings(a, page);
        break;
    case CAST_PANEL:
        COPY(c->title, "Google Cast");
        COPY(c->hint, *cast_status(a) ? cast_status(a) : "Choose a receiver on your trusted network.");
        if (cast_busy(a)) {
            button(a, ICON_CLOSE, cast_live(a) ? "Stop casting" : "Cancel", CAST_DISCONNECT, 0);
            option(a, ICON_MUSIC, "Synced receiver lyrics", toggle(cast_lyrics_visible(a)),
                   CAST_TOGGLE_LYRICS, 0);
        } else {
            button(a, ICON_RADIO, "Find receivers", CAST_SEARCH, 0);
            button(a, ICON_LINK, "Connect by address", OPEN, CAST_ADDRESS);
            option(a, ICON_MUSIC, "Synced receiver lyrics", toggle(cast_lyrics_visible(a)),
                   CAST_TOGGLE_LYRICS, 0);
            option(a, ICON_GLOBE, "Direct HTTPS/HLS pass-through", toggle(cast_direct_mode(a)),
                   CAST_TOGGLE_DIRECT, 0);
            option(a, ICON_SETTINGS, "Receiver App ID", cast_app_id(a), OPEN, CAST_APP_ID);
            for (int i = 0; i < cast_count(a); i++)
                option(a, ICON_SOUND, cast_name(a, i), cast_address(a, i), CAST_CHOOSE, i);
        }
        if (a->studio) button(a, ICON_CLOSE, "Stop Audio Studio and stream effects", STUDIO_OFF, 0);
        break;
    case CAST_APP_ID:
        text_entry(a, "Cast Receiver App ID",
                   "8-hex App ID (CC1AD845 default, 5D5BBED7 Cider; empty resets)");
        break;
    case AIRPLAY2_PANEL: {
        char info[160];
        COPY(c->title, "AirPlay 2 (Native HAP/PTP)");
        COPY(c->hint, *airplay2_status(a) ? airplay2_status(a)
                                          : "Discover _airplay._tcp speakers with PIN pairing & PTP.");
        if (airplay2_busy(a)) {
            button(a, ICON_CLOSE, airplay2_live(a) ? "Disconnect AirPlay 2" : "Cancel",
                   AP2_DISCONNECT, 0);
            if (airplay2_live(a)) {
                airplay2_status_summary(a, info, sizeof info);
                option(a, ICON_CHART, "Telemetry", info, TEXT_ONLY, 0);
            }
            if (airplay2_pairing(a))
                button(a, ICON_LINK, "Enter 4-digit PIN", OPEN, AIRPLAY2_PIN);
        } else {
            button(a, ICON_RADIO, "Scan AirPlay 2 speakers", AP2_SCAN, 0);
            button(a, ICON_LINK, "Connect by address", OPEN, AIRPLAY2_ADDRESS);
            option(a, ICON_TIMER, "Clock timing mode",
                   airplay2_timing_name(airplay2_timing_pref(a)), AP2_TIMING, 0);
            for (int i = 0; i < airplay2_count(a); i++) {
                const struct ap2_device *d = airplay2_device(a, i);
                if (!d) continue;
                snprintf(info, sizeof info, "%s · %s", d->address,
                         d->paired ? "Paired" : d->requires_pin ? "PIN" : "Open");
                option(a, ICON_SOUND, d->name, info, AP2_CONNECT, i);
                if (!d->paired)
                    option(a, ICON_LINK, "Pair with PIN", d->name, AP2_PAIR, i);
            }
        }
        button(a, ICON_LEFT, "Back to Audio output", OPEN, AUDIO_OUTPUTS);
        break;
    }
    case AIRPLAY2_PIN:
        text_entry(a, "AirPlay 2 Pairing PIN", "Enter the 4-digit code shown on the speaker");
        break;
    case AIRPLAY2_ADDRESS:
        text_entry(a, "AirPlay 2 Speaker Address", "Private IPv4 address, optionally followed by :7000");
        break;
    case CAST_ADDRESS:
        text_entry(a, "Receiver address", "IPv4 address, optionally followed by :8009");
        break;
    case CAST_CONFIRM:
        COPY(c->title, "Start casting?");
        COPY(c->hint, "Trusted LAN only · 320 kbps MP3 over HTTP");
        button(a, ICON_RADIO, c->address, TEXT_ONLY, 0);
        button(a, ICON_MUSIC, "Replaces playback on this receiver", TEXT_ONLY, 0);
        button(a, ICON_LEFT, "Cancel", OPEN, CAST_PANEL);
        button(a, ICON_PLAY, "Cast Pear audio", CAST_CONNECT, 0);
        break;
    case CIDER_COMMANDS:
        button(a, ICON_OPEN, "Import plugin or commands", OPEN, CIDER_PATH);
        if (cider_slot_count(a) > 1) {
            int active = cider_active_slot(a);
            for (int s = 0; s < CIDER_MAX_SLOTS; s++) {
                const struct cider_view *sv = cider_slot_view(a, s);
                if (!sv) continue;
                char sdetail[64];
                snprintf(sdetail, sizeof sdetail, "Slot %d · %s%s", s + 1,
                         sv->running ? "Running" : "Stopped", s == active ? " · Active" : "");
                option(a, ICON_COMMAND, sv->name[0] ? sv->name : sv->id, sdetail, CIDER_SLOT_SELECT, s);
            }
        }
        if (v) {
            COPY(c->hint, v->name);
            option(a, ICON_LINK, v->id, v->version, TEXT_ONLY, 0);
            if (v->running) {
                button(a, ICON_CLOSE, "Stop plugin", CIDER_EXIT, 0);
                if (v->ready) button(a, ICON_OPEN, "Show plugin", CIDER_SHOW, 0);
                if (*v->copy) button(a, ICON_COMMAND, "Review clipboard request", CIDER_PREVIEW, 0);
                cider_commands(a, NULL);
            } else {
                button(a, ICON_SETTINGS, "Review permissions and run", CIDER_PERMISSIONS, 0);
                button(a, ICON_CLOSE, "Unload plugin and clear settings", CIDER_UNLOAD, 0);
            }
        }
        break;
    case CIDER_REVIEW:
        if (!v) break;
        COPY(c->title, "Plugin permissions");
        COPY(c->hint, v->name);
        button(a, ICON_MUSIC, "Shares track details, playback state and lyrics", TEXT_ONLY, 0);
        option(a, ICON_PLAY, "Playback controls", toggle(c->playback_access), CIDER_PLAY, 0);
        option(a, ICON_QUEUE, "Queue access", toggle(c->queue_access), CIDER_QUEUE, 0);
        option(a, ICON_CHART, "Audio Studio spectrum", toggle(c->meter_access), CIDER_VISUAL, 0);
        button(a, ICON_OPEN, "Run in isolated WebKit window", CIDER_RUN, 0);
        break;
    case CIDER_COPY:
        preview(a);
        break;
    case GECKO_PANEL: {
        char profile[PATH_MAX];
        const struct ff_state *account = firefox_state(a->ff);
        if (account && !a->offline && !firefox_profile(a->ff, profile)) {
            const char *override = getenv("PEAR_FIREFOX");
            COPY(c->title, "Set up Apple Music");
            if (override && *override) {
                COPY(c->hint, "Fix or unset PEAR_FIREFOX, then restart Pear.");
                button(a, ICON_USER, "Retry sign-in", APPLY_PREF, PR_SIGN_IN);
                break;
            }
            COPY(c->hint, *gecko_status(a) ? gecko_status(a) :
                 "Pear uses its own Firefox Nightly for Apple Music.");
            if (gecko_busy(a)) {
                if (c->sign_in_after_install)
                    button(a, ICON_USER, "Apple sign-in will open when ready", TEXT_ONLY, 0);
                button(a, ICON_CLOSE, "Cancel installation", GECKO_CANCEL, 0);
            } else {
                button(a, ICON_USER, "Install Nightly and sign in", APPLY_PREF, PR_SIGN_IN);
                button(a, ICON_DOWNLOAD, "Install only", GECKO_INSTALL, 0);
            }
            break;
        }
        COPY(c->title, "Private Firefox");
        COPY(c->hint, *gecko_status(a) ? gecko_status(a) : "Nightly runs on demand for Apple Music.");
        const char *build = gecko_build(a);
        if (account && !a->offline && !gecko_busy(a) && account->account != FF_SIGNED_IN &&
            account->account != FF_SIGNING_IN)
            button(a, ICON_USER, "Sign in to Apple Music", APPLY_PREF, PR_SIGN_IN);
        option(a, ICON_GLOBE, "Installed build", *build ? build : "None", TEXT_ONLY, 0);
        option(a, ICON_TIMER, "Prepare Apple Music on launch", c->early_player ? "On · 2 min idle" : "Off",
               GECKO_EARLY, 0);
        if (gecko_busy(a))
            button(a, ICON_CLOSE, "Cancel update", GECKO_CANCEL, 0);
        else if (!a->offline)
            button(a, ICON_DOWNLOAD, *build ? "Check and update Nightly" : "Install Firefox Nightly",
                   GECKO_INSTALL, 0);
        option(a, ICON_TIMER, "Automatic updates", gecko_automatic(a) ? "Every 30 minutes" : "Off",
               GECKO_SCHEDULE, 0);
        break;
    }
    case LAN_CHOOSE: {
        COPY(c->title, "Share on a trusted network");
        COPY(c->hint, "Choose the local address a guest can reach.");
        char addresses[ROOM_LAN_MAX][16];
        int n = room_addresses(addresses);
        for (int i = 0; i < n; i++)
            button(a, ICON_RADIO, addresses[i], LAN_SELECT, 0);
        if (!n) button(a, ICON_CLOSE, "No private IPv4 addresses available", TEXT_ONLY, 0);
        break;
    }
    case LAN_CONFIRM:
        COPY(c->title, "Open a listening room?");
        COPY(c->hint, "Unencrypted HTTP · share only with someone you trust.");
        button(a, ICON_LEFT, "Cancel", OPEN, ROOM_PANEL);
        button(a, ICON_USER, "One guest can see catalog titles and request songs", TEXT_ONLY, 0);
        option(a, ICON_RADIO, "Start room", c->address, LAN_START, 0);
        break;
    case STUDIO_WAVE:
        text_entry(a, "Stereo impulse response", "Absolute path to a stereo WAV, up to 4 seconds");
        break;
    case STUDIO_SPECTRUM:
        COPY(c->title, "Live spectrum");
        COPY(c->hint,
             a->studio ? "31 Hz to 16 kHz · Pear input" : "Apply an effect in Audio Studio first.");
        break;
    case STUDIO_PRESETS:
        COPY(c->title, "Equalizer presets");
        for (size_t i = 0; i < LEN(presets); i++)
            option(a, ICON_SOUND, presets[i],
                   !memcmp(c->draft_bands, gains[i], 10) && !*c->draft_impulse ? "Selected" : "",
                   STUDIO_PRESET, i);
        break;
    case STUDIO:
        COPY(c->title, "Audio studio");
        COPY(c->hint, studio_status(a));
        button(a, ICON_CHECK, "Apply to Pear playback", STUDIO_SAVE, 0);
        option(a, ICON_SOUND, "Headphone scene", toggle(c->scene_draft), STUDIO_SCENE, 0);
        // Sing applies at once, like the microphone beside the lyrics. Both
        // rows are the Preferences switch and slider for vocal reduction.
        option(a, ICON_MIC, "Sing (vocal reduction)", toggle(c->view.cider_vocal_cancel), STUDIO_SING, 0);
        snprintf(label, sizeof label, "%d%%", c->view.cider_vocal_level);
        option(a, ICON_MIC, "Vocal reduction level", label, STUDIO_SING_LEVEL, 0);
        button(a, ICON_SOUND, "Equalizer presets", OPEN, STUDIO_PRESETS);
        option(a, ICON_OPEN, "Stereo WAV effect", *c->draft_impulse ? "Loaded" : "Choose file", OPEN,
               STUDIO_WAVE);
        if (a->studio) button(a, ICON_CHART, "Live spectrum", OPEN, STUDIO_SPECTRUM);
        button(a, ICON_RELOAD, "Reset EQ and WAV effect", STUDIO_RESET, 0);
        button(a, ICON_SETTINGS, "Adjust individual bands", OPEN, STUDIO_BANDS);
        button(a, ICON_MUSIC, "Local player presets", OPEN, LOCAL_EQ);
        if (a->studio) button(a, ICON_CLOSE, "Stop studio and stream effects", STUDIO_OFF, 0);
        break;
    case STUDIO_BANDS:
        COPY(c->title, "Equalizer bands");
        button(a, ICON_LEFT, "Back to Audio Studio", OPEN, STUDIO);
        for (size_t i = 0; i < LEN(frequency); i++) {
            snprintf(label, sizeof label, "%+d dB", c->draft_bands[i]);
            option(a, ICON_SOUND, frequency[i], label, STUDIO_PICK, i);
        }
        break;
    case STUDIO_BAND:
        COPY(c->title, frequency[c->band]);
        for (int n = 9; n >= -9; n--) {
            snprintf(label, sizeof label, "%+d dB", n);
            option(a, ICON_SOUND, label, c->draft_bands[c->band] == n ? "Selected" : "", STUDIO_GAIN, n);
        }
        move_choice(a, 9 - c->draft_bands[c->band]);
        break;
    case DIAGNOSTICS: {
        char buf[220];
        COPY(c->title, "Diagnostics & GPU Info");
        COPY(c->hint, "Runtime status, renderer, audio, shaping libraries, and desktop bridges.");
        option(a, ICON_SETTINGS, "Renderer", a->legacy ? "Legacy CPU" : "Vulkan GPU", TEXT_ONLY, 0);
        option(a, ICON_SETTINGS, "Vulkan GPU", a->gpu_summary[0] ? a->gpu_summary : "Unknown", TEXT_ONLY, 0);
        option(a, ICON_SOUND, "Audio backend",
               a->studio         ? "Audio Studio (PipeWire)"
               : airplay2_live(a) ? "AirPlay 2 (Native HAP/PTP)"
               : cast_live(a)     ? "Google Cast"
                                  : "PipeWire / mpv",
               TEXT_ONLY, 0);
        airplay2_status_summary(a, buf, sizeof buf);
        option(a, ICON_RADIO, "AirPlay 2 (HAP/PTP)", buf, TEXT_ONLY, 0);
        snprintf(buf, sizeof buf, "%s · App %s · Lyrics %s",
                 cast_live(a) ? "Live" : "Idle", cast_app_id(a), toggle(cast_lyrics_visible(a)));
        option(a, ICON_RADIO, "Google Cast", buf, TEXT_ONLY, 0);
        snprintf(buf, sizeof buf, "HarfBuzz %s · Fontconfig %d.%d.%d · FriBidi %s",
                 hb_version_string(), FC_MAJOR, FC_MINOR, FC_REVISION, fribidi_version_info);
        option(a, ICON_LIST, "Text shaping", buf, TEXT_ONLY, 0);
        option(a, ICON_LINK, "System tray", tray_status(a->tray), TEXT_ONLY, 0);
        option(a, ICON_LINK, "Desktop portals", desktop_status(a->desktop), TEXT_ONLY, 0);
        int scheme = desktop_color_scheme(a->desktop);
        option(a, ICON_SETTINGS, "OS color scheme",
               scheme == 1 ? "Prefer dark" : scheme == 2 ? "Prefer light" : "No preference", TEXT_ONLY, 0);
        uint32_t sys_acc = 0;
        if (desktop_accent_color(a->desktop, &sys_acc))
            snprintf(buf, sizeof buf, "#%02X%02X%02X (%s)", (sys_acc >> 16) & 255u,
                     (sys_acc >> 8) & 255u, sys_acc & 255u,
                     c->view.follow_system_accent ? "following" : "available");
        else
            COPY(buf, "Not reported by portal");
        option(a, ICON_SETTINGS, "OS accent color", buf, TEXT_ONLY, 0);
        option(a, ICON_SETTINGS, "Tray mini popover",
               popover_available(a->popover) ? "Wayland layer-shell ready" : "Mini-player fallback",
               TEXT_ONLY, 0);
        option(a, ICON_SETTINGS, "Accessibility (AT-SPI2)", a11y_status(a->a11y), TEXT_ONLY, 0);
        option(a, ICON_LINK, "Local RPC (127.0.0.1:10767)", rpc_status(a->rpc), TEXT_ONLY, 0);
        option(a, ICON_LINK, "Discord RPC", discord_status(a), TEXT_ONLY, 0);
        option(a, ICON_LINK, "Proxy", c->view.proxy_url[0] ? c->view.proxy_url : "None (direct)", TEXT_ONLY, 0);
        option(a, ICON_DOWNLOAD, "App updates", updater_status(a), TEXT_ONLY, 0);
        option(a, ICON_TIMER, "Update channel",
               c->view.update_channel ? "Nightly (GitHub Releases)" : "Stable (GitHub Releases)",
               UPDATER_CHANNEL, 0);
        if (updater_busy(a))
            button(a, ICON_CLOSE, "Cancel update check", UPDATER_CANCEL, 0);
        else {
            button(a, ICON_DOWNLOAD, "Check for updates", UPDATER_CHECK, 0);
            if (updater_available(a))
                option(a, ICON_DOWNLOAD, "Download & verify update", updater_latest_version(a),
                       UPDATER_DOWNLOAD, 0);
        }
        button(a, ICON_LEFT, "Back to Preferences", GO, PREFS_PAGE);
        break;
    }
    case RPC_TOKEN_EDIT:
        text_entry(a, "Change API token", "Paste a new token or leave blank to generate one");
        break;
    case PROXY_URL_EDIT:
        text_entry(a, "Proxy URL", "http://, https://, socks5:// or socks5h:// (empty for direct)");
        break;
    case DISCORD_CID_EDIT:
        text_entry(a, "Discord Client ID", "Numeric Discord Application ID (empty for Pear default)");
        break;
    case ROOM_RELAY_EDIT:
        text_entry(a, "Listening room relay URL",
                   "Optional https:// or wss:// self-hosted relay (empty for local/LAN only)");
        COPY(c->input, room_relay_url(a));
        break;
    case FM_PANEL: {
        COPY(c->title, "Community FM & Radio");
        int listeners = fm_active_listener_count(a);
        const struct fm_station *active = a->fm ? fm_active_station(a->fm) : NULL;
        snprintf(c->hint, sizeof c->hint, "%d active listener%s%s%s", listeners,
                 listeners == 1 ? "" : "s", active ? " · Tuned: " : "",
                 active ? active->name : "");
        button(a, ICON_PLUS, "Add custom FM station", OPEN, FM_ADD_STATION);
        if (active) {
            option(a, ICON_RADIO,
                   fm_is_broadcasting(a->fm) ? "Stop FM broadcast presence"
                                             : "Broadcast live FM presence",
                   active->name, FM_BROADCAST, 0);
        }
        int n = a->fm ? fm_station_count(a->fm) : 0;
        for (int i = 0; i < n; i++) {
            const struct fm_station *st = fm_station_at(a->fm, i);
            if (!st) continue;
            char sub[96];
            snprintf(sub, sizeof sub, "%s · %s%s", st->genre[0] ? st->genre : "Radio",
                     fm_stream_kind_name(st->kind),
                     active && !strcmp(active->id, st->id) ? " · Active" : "");
            option(a, ICON_RADIO, st->name, sub, FM_TUNE, i);
        }
        button(a, ICON_RADIO, "Open Radio tab", GO, RADIO);
        break;
    }
    case FM_ADD_STATION:
        text_entry(a, "Add FM station",
                   "Paste station JSON manifest or Name|https://stream-url");
        break;
    case COMMUNITY_PANEL: {
        COPY(c->title, "Community Catalog & Widget");
        COPY(c->hint, "Verified starter themes/plugins & self-hosted Discord/OBS widgets.");
        button(a, ICON_LINK, "Copy Discord/OBS widget JSON", WIDGET_COPY_JSON, 0);
        button(a, ICON_LINK, "Copy OBS now-playing SVG badge", WIDGET_COPY_SVG, 0);
        struct community_item items[16];
        int n = community_starter_catalog(items, 16);
        for (int i = 0; i < n; i++) {
            char detail[96];
            snprintf(detail, sizeof detail, "%s · v%s · %s",
                     community_kind_name(items[i].kind), items[i].version, items[i].author);
            option(a, items[i].kind == COMMUNITY_THEME ? ICON_SETTINGS : ICON_LINK, items[i].name,
                   detail, COMMUNITY_PICK, i);
        }
        break;
    }
    case COMMUNITY_CONFIRM: {
        COPY(c->title, "Install verified package?");
        struct community_item items[16];
        int n = community_starter_catalog(items, 16);
        const struct community_item *found = NULL;
        for (int i = 0; i < n; i++)
            if (!strcmp(items[i].id, c->community_install_id)) found = &items[i];
        if (!found) {
            button(a, ICON_LEFT, "Back to catalog", OPEN, COMMUNITY_PANEL);
            break;
        }
        COPY(c->hint, found->description);
        option(a, ICON_LIST, "Package", found->name, TEXT_ONLY, 0);
        option(a, ICON_USER, "Author & license", found->license, TEXT_ONLY, 0);
        char fp[32];
        snprintf(fp, sizeof fp, "%.16s…", found->sha256);
        option(a, ICON_CHECK, "SHA-256", fp, TEXT_ONLY, 0);
        button(a, ICON_LEFT, "Cancel", OPEN, COMMUNITY_PANEL);
        button(a, ICON_DOWNLOAD, "Verify SHA-256 and install", COMMUNITY_INSTALL, 0);
        break;
    }
    case LYRIC_PUBLISH_CONFIRM:
        COPY(c->title, "Publish lyrics to LRCLIB?");
        COPY(c->hint, "Solves LRCLIB proof-of-work and submits track metadata & lyrics publicly.");
        button(a, ICON_LEFT, "Cancel", OPEN, LYRIC_MENU);
        button(a, ICON_GLOBE, "Confirm and publish to LRCLIB", LYRIC_PUBLISH, 0);
        break;
    case REMOTE_PANEL:
    case REMOTE_ADDRESS:
        remote_menu(a, page);
        break;
    default:
        break;
    }
}
void sing_apply(struct app *a) {
    if (studio_sing(a)) return;
    a->controls->view.cider_vocal_cancel = false;
    if (a->guest) COPY(a->status, "Vocal reduction needs an audio session.");
}
void sing_toggle(struct app *a) {
    preferences_action(a, PR_CO_VOCAL_CANCEL);
}
bool sing_nudge(struct app *a, int step) {
    struct controls *c = a->controls;
    if (c->sheet != STUDIO || c->cursor < 0 || c->cursor >= c->count ||
        c->items[c->cursor].op != STUDIO_SING_LEVEL) return false;
    int n = c->view.cider_vocal_level + step;
    c->view.cider_vocal_level = n < 0 ? 0 : n > 100 ? 100 : n;
    c->changed = true;
    return true;
}
static void after_edit(struct app *a, enum sheet sheet, int index) {
    int top = a->controls->top;
    open_menu(a, sheet);
    a->controls->top = top;
    move_choice(a, index);
}
void panel_choose(struct app *a, const struct choice *choice, enum sheet origin, int index) {
    struct controls *c = a->controls;
    int x = choice->argument;
    const struct cider_view *v = cider_view(a);
    switch (choice->op) {
    case MIX_TOGGLE: {
        bool *field = mix_switch(&c->draft, x);
        *field = !*field;
        after_edit(a, origin, index);
        break;
    }
    case MIX_SET:
        if (origin == MIX_DURATION_PANEL)
            c->draft.seconds = x;
        else if (origin == MIX_TEMPO)
            c->draft.tempo = x;
        else
            c->draft.loudness = x;
        open_menu(a, AUTO_MIX);
        break;
    case MIX_SAVE:
        local_apply_mix(a, c->draft);
        c->changed = true;
        COPY(a->status, c->draft.enabled ? "Auto Mix enabled for new tracks" : "Auto Mix off");
        studio_sync(a);
        break;
    case MIX_RESET:
        c->draft = MIX_DEFAULTS;
        open_menu(a, AUTO_MIX);
        break;
    case CAST_SEARCH:
        cast_scan(a);
        open_menu(a, CAST_PANEL);
        break;
    case CAST_CHOOSE:
        if (x < cast_count(a) && !strcmp(choice->detail, cast_address(a, x))) {
            COPY(c->address, choice->detail);
            open_menu(a, CAST_CONFIRM);
        } else
            open_menu(a, CAST_PANEL);
        break;
    case CAST_CONNECT:
        if (a->studio) {
            COPY(a->status, "Stop Audio Studio before casting");
            break;
        }
        cast_start(a, c->address);
        open_menu(a, CAST_PANEL);
        break;
    case CAST_DISCONNECT:
        cast_stop(a);
        open_menu(a, CAST_PANEL);
        break;
    case CAST_TOGGLE_LYRICS:
        cast_set_lyrics_visible(a, !cast_lyrics_visible(a));
        open_menu(a, CAST_PANEL);
        break;
    case CAST_TOGGLE_DIRECT:
        cast_set_direct_mode(a, !cast_direct_mode(a));
        open_menu(a, CAST_PANEL);
        break;
    case AP2_SCAN:
        airplay2_scan(a);
        open_menu(a, AIRPLAY2_PANEL);
        break;
    case AP2_CONNECT:
        if (a->studio) {
            COPY(a->status, "Stop Audio Studio before connecting AirPlay 2");
            break;
        }
        airplay2_connect(a, x, airplay2_timing_pref(a));
        open_menu(a, AIRPLAY2_PANEL);
        break;
    case AP2_PAIR:
        airplay2_pair_begin(a, x);
        open_menu(a, AIRPLAY2_PANEL);
        break;
    case AP2_DISCONNECT:
        if (airplay2_pairing(a))
            airplay2_pair_abort(a);
        else
            airplay2_disconnect(a);
        open_menu(a, AIRPLAY2_PANEL);
        break;
    case AP2_TIMING: {
        enum ap2_timing_mode next = (enum ap2_timing_mode)((airplay2_timing_pref(a) + 1) % 4);
        airplay2_set_timing_pref(a, next);
        open_menu(a, AIRPLAY2_PANEL);
        break;
    }
    case CIDER_PERMISSIONS:
        c->playback_access = c->queue_access = c->meter_access = false;
        open_menu(a, CIDER_REVIEW);
        break;
    case CIDER_PLAY:
    case CIDER_QUEUE:
    case CIDER_VISUAL:
        if (choice->op == CIDER_PLAY)
            c->playback_access = !c->playback_access;
        else if (choice->op == CIDER_QUEUE)
            c->queue_access = !c->queue_access;
        else
            c->meter_access = !c->meter_access;
        after_edit(a, origin, index);
        break;
    case CIDER_RUN:
        if (cider_start_granted(a, c->playback_access, c->queue_access, c->meter_access))
            open_menu(a, CIDER_COMMANDS);
        c->playback_access = c->queue_access = c->meter_access = false;
        break;
    case CIDER_EXIT:
        cider_stop(a);
        open_menu(a, CIDER_COMMANDS);
        break;
    case CIDER_SHOW:
        cider_show(a);
        break;
    case CIDER_INVOKE:
        if (v && v->ready && x < v->count) cider_run(a, x);
        break;
    case CIDER_UNLOAD:
        cider_forget(a);
        open_menu(a, CIDER_COMMANDS);
        break;
    case CIDER_PREVIEW:
        if (v && *v->copy) {
            COPY(c->copy_review, v->copy);
            open_menu(a, CIDER_COPY);
        }
        break;
    case CIDER_WRITE:
        if (v && !strcmp(v->copy, c->copy_review))
            COPY(a->status, clipboard_copy(a, c->copy_review) ? "Text copied" : "Clipboard unavailable");
        else
            COPY(a->status, "Plugin text changed. Review the request again.");
        // fall through
    case CIDER_DISCARD:
        if (v && !strcmp(v->copy, c->copy_review)) cider_clear_copy(a);
        memset(c->copy_review, 0, sizeof c->copy_review);
        break;
    case GECKO_INSTALL:
        gecko_install(a);
        open_menu(a, GECKO_PANEL);
        break;
    case GECKO_CANCEL:
        gecko_cancel(a);
        open_menu(a, GECKO_PANEL);
        break;
    case GECKO_SCHEDULE:
        gecko_schedule(a, !gecko_automatic(a));
        open_menu(a, GECKO_PANEL);
        break;
    case GECKO_EARLY:
        c->early_player = !c->early_player;
        c->changed = true;
        firefox_idle_policy(a->ff, c->early_player);
        if (c->early_player && !a->have_song && !a->offline && !a->guest) firefox_prepare(a->ff);
        open_menu(a, GECKO_PANEL);
        break;
    case LAN_SELECT:
        COPY(c->address, choice->title);
        open_menu(a, LAN_CONFIRM);
        break;
    case LAN_START:
        if (room_start_lan(a, c->address))
            open_menu(a, ROOM_PANEL);
        else
            COPY(a->status, "Listening room could not bind to this address");
        break;
    case CLOUD_BEGIN:
    case CLOUD_ABORT:
    case CLOUD_ADD:
    case CLOUD_RENAME:
    case CLOUD_REMOVE_TRACK:
    case CLOUD_MOVE_UP:
    case CLOUD_MOVE_DOWN:
    case CLOUD_MOVE_TO:
        cloud_action(a, origin, choice->op, x);
        break;
    case STUDIO_PRESET:
        c->draft_impulse[0] = 0;
        memcpy(c->draft_bands, gains[x], sizeof c->draft_bands);
        open_menu(a, STUDIO);
        break;
    case STUDIO_SCENE:
        c->scene_draft = !c->scene_draft;
        after_edit(a, origin, index);
        break;
    case STUDIO_SING:
        sing_toggle(a);
        after_edit(a, origin, index);
        break;
    case STUDIO_SING_LEVEL:
        // The slider sets it; Left and Right step it from the keyboard.
        after_edit(a, origin, index);
        break;
    case STUDIO_PICK:
        c->band = x;
        open_menu(a, STUDIO_BAND);
        break;
    case STUDIO_GAIN:
        c->draft_impulse[0] = 0;
        c->draft_bands[c->band] = x;
        open_menu(a, STUDIO);
        break;
    case STUDIO_RESET:
        c->draft_impulse[0] = 0;
        memset(c->draft_bands, 0, sizeof c->draft_bands);
        open_menu(a, STUDIO);
        break;
    case STUDIO_SAVE:
        studio_apply(a);
        break;
    case STUDIO_OFF:
        c->impulse[0] = c->draft_impulse[0] = 0;
        c->scene = c->scene_draft = c->view.cider_vocal_cancel = false;
        memset(c->bands, 0, sizeof c->bands);
        memset(c->draft_bands, 0, sizeof c->draft_bands);
        a->local.automix.apple = false;
        c->changed = true;
        studio_close(a);
        open_menu(a, origin);
        break;
    case COPY_APPLE_LINK: {
        char url[128];
        extern bool deeplink_format_apple_url(const struct app *, const char *, bool, char *, size_t);
        if (deeplink_format_apple_url(a, c->target.id, c->target.video, url, sizeof url))
            COPY(a->status, clipboard_copy(a, url) ? "Copied Apple Music link" : "Clipboard unavailable");
        else
            COPY(a->status, "No Apple Music link for this track");
        break;
    }
    case SUGGEST_LESS:
        if (!song_id(c->target.id) || c->target.video || c->target.path)
            COPY(a->status, "Choose an Apple Music song to rate");
        else if (a->offline || !a->ff)
            COPY(a->status, "Connect to Apple Music to rate songs");
        else if (firefox_rate(a->ff, c->target.id, -1)) {
            a->favorite_target = c->target;
            COPY(a->status, "Marking Suggest Less on Apple Music…");
        } else
            COPY(a->status, "Sign in or wait for the previous rating to finish");
        break;
    case CLEAR_RATING:
        if (!song_id(c->target.id) || c->target.video || c->target.path)
            COPY(a->status, "Choose an Apple Music song to clear rating");
        else if (a->offline || !a->ff)
            COPY(a->status, "Connect to Apple Music to clear ratings");
        else if (firefox_rate(a->ff, c->target.id, 0)) {
            a->favorite_target = c->target;
            COPY(a->status, "Clearing Apple Music rating…");
        } else
            COPY(a->status, "Sign in or wait for the previous rating to finish");
        break;
    case ADD_APPLE_LIB:
        COPY(a->status, firefox_save(a->ff, c->target.id, c->target.video)
                            ? "Adding to Apple Library…"
                            : "Sign in to Apple Music to add to library");
        break;
    case CREATE_STATION:
        if (x) {
            const struct songinfo *s = songinfo_cached(c->target.id);
            if (s) player_station(a, s->artist_id, *s->artist_name ? s->artist_name : s->artist);
        } else if (!c->target.video && !c->target.path && !*c->target.collection)
            player_station(a, c->target.id, c->target.name);
        break;
    case SC_OAUTH_LOGIN:
        if (scrobble_oauth_start(a, x))
            COPY(a->status, scrobble_oauth_status(a));
        else
            COPY(a->status, "Browser OAuth unavailable for this service");
        open_menu(a, origin);
        break;
    case CIDER_SLOT_SELECT:
        cider_select_slot(a, x);
        open_menu(a, CIDER_COMMANDS);
        break;
    case UPDATER_CHECK:
        updater_check(a, c->view.update_channel ? UPDATER_NIGHTLY : UPDATER_STABLE);
        open_menu(a, DIAGNOSTICS);
        break;
    case UPDATER_DOWNLOAD:
        updater_download(a);
        open_menu(a, DIAGNOSTICS);
        break;
    case UPDATER_CHANNEL:
        c->view.update_channel = c->view.update_channel ? 0 : 1;
        c->changed = true;
        open_menu(a, DIAGNOSTICS);
        break;
    case UPDATER_CANCEL:
        updater_cancel(a);
        open_menu(a, DIAGNOSTICS);
        break;
    case FM_TUNE: {
        const struct fm_station *st = a->fm ? fm_station_at(a->fm, x) : NULL;
        if (st && fm_tune(a, st->id)) open_menu(a, FM_PANEL);
        break;
    }
    case FM_BROADCAST: {
        const struct fm_station *st = a->fm ? fm_active_station(a->fm) : NULL;
        if (st) {
            bool on = !fm_is_broadcasting(a->fm);
            fm_station_set_broadcast(a->fm, st->id, on);
            fm_update_presence(a);
            COPY(a->status, on ? "FM broadcast presence active" : "FM broadcast presence stopped");
        }
        open_menu(a, FM_PANEL);
        break;
    }
    case ROOM_MINT_INVITE: {
        struct room_settings st;
        room_get_settings(a, &st);
        if (st.max_listeners < 4) {
            st.max_listeners = 8;
            room_set_settings(a, &st);
        }
        char tok[65], uri[512];
        if (room_mint_token(a, 3600, 4, tok) && room_format_invite(a, false, tok, uri, sizeof uri))
            COPY(a->status, clipboard_copy(a, uri) ? "Copied pear://room invite link"
                                                   : "Guest invite minted (clipboard unavailable)");
        else
            COPY(a->status, "Could not mint guest invite token");
        open_menu(a, ROOM_PANEL);
        break;
    }
    case ROOM_KICK_PEER: {
        const struct room_peer *p = room_peer_at(a, x);
        if (p && room_kick(a, p->peer_id)) COPY(a->status, "Removed participant from room");
        open_menu(a, ROOM_PANEL);
        break;
    }
    case ROOM_BAN_PEER: {
        const struct room_peer *p = room_peer_at(a, x);
        if (p && room_ban(a, p->peer_id)) COPY(a->status, "Banned participant from room");
        open_menu(a, ROOM_PANEL);
        break;
    }
    case COMMUNITY_PICK: {
        struct community_item items[16];
        int n = community_starter_catalog(items, 16);
        if (x >= 0 && x < n) {
            COPY(c->community_install_id, items[x].id);
            open_menu(a, COMMUNITY_CONFIRM);
        }
        break;
    }
    case COMMUNITY_INSTALL: {
        char path[PATH_MAX], err[160] = {0};
        if (community_install_bundled(a, c->community_install_id, true, path, sizeof path, err,
                                      sizeof err))
            open_menu(a, COMMUNITY_PANEL);
        else
            COPY(a->status, err[0] ? err : "Install failed");
        break;
    }
    case WIDGET_COPY_JSON: {
        char buf[4096];
        if (community_widget_json(a, buf, sizeof buf) > 0)
            COPY(a->status, clipboard_copy(a, buf) ? "Copied Discord/OBS widget JSON"
                                                   : "Clipboard unavailable");
        break;
    }
    case WIDGET_COPY_SVG: {
        char buf[4096];
        if (community_widget_svg(a, buf, sizeof buf) > 0)
            COPY(a->status, clipboard_copy(a, buf) ? "Copied OBS now-playing SVG"
                                                   : "Clipboard unavailable");
        break;
    }
    case LYRIC_VAR_SAVE: {
        char vid[33];
        if (lyrics_variation_create(a, "Local override", "und", "override", "local", vid))
            COPY(a->status, "Saved lyric variation to local community store");
        else
            COPY(a->status, "Load or edit lyrics before saving a variation");
        open_menu(a, LYRIC_MENU);
        break;
    }
    case LYRIC_PUBLISH: {
        char err[160] = {0};
        if (!lyrics_lrclib_publish(a, true, err, sizeof err))
            COPY(a->status, err[0] ? err : "LRCLIB publish failed");
        open_menu(a, LYRIC_MENU);
        break;
    }
    case REMOTE_API:
    case REMOTE_TOGGLE:
    case REMOTE_LISTEN:
    case REMOTE_PICK:
    case REMOTE_NEW_CODE:
    case REMOTE_FORGET:
    case REMOTE_COPY:
    case REMOTE_COPY_MCP:
        remote_choose(a, choice, index);
        break;
    }
}

// A collection route alone cannot establish permission or completeness. In
// particular, Favorite Songs also uses playlists/p.…/tracks.
static bool cloud_online(const struct app *a) {
    return a->ff && !a->offline && !a->guest;
}
static bool cloud_song(const struct song *s) {
    return !s->video && !s->path && !*s->collection && song_id(s->id);
}
static bool cloud_playlist(const struct app *a, char *id) {
    if (!cloud_online(a) || a->page != LIBRARY || a->library_kind != ALL_ROWS ||
        !a->playlist_editable || a->getting_library || a->library_deferred ||
        apple_api_enabled(a) || firefox_state(a->ff)->account != FF_SIGNED_IN ||
        strncmp(a->library_route, "playlists/p.", 12)) return false;
    const char *p = a->library_route + 10;
    size_t n = strspn(p + 2, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-");
    if (!n || n > 126 || strcmp(p + 2 + n, "/tracks")) return false;
    memcpy(id, p, n + 2);
    id[n + 2] = 0;
    return true;
}
static bool cloud_capture(struct app *a) {
    struct controls *c = a->controls;
    c->cloud_op = 0;
    if (!cloud_playlist(a, c->cloud_id)) return false;
    COPY(c->cloud_name, a->library_title);
    c->cloud_generation = a->library_generation;
    c->cloud_revision = a->tabs[LIBRARY].revision;
    c->cloud_epoch = a->snapshot_epoch;
    return true;
}
static bool cloud_current(const struct app *a) {
    const struct controls *c = a->controls;
    char id[sizeof c->cloud_id];
    return cloud_playlist(a, id) && !strcmp(c->cloud_id, id) &&
           !strcmp(c->cloud_name, a->library_title) && c->cloud_epoch == a->snapshot_epoch &&
           c->cloud_generation == a->library_generation && c->cloud_revision == a->tabs[LIBRARY].revision;
}
static bool cloud_row(const struct app *a) {
    const struct list *l = &a->tabs[LIBRARY];
    const struct controls *c = a->controls;
    if (!l->songs || l->n > LIST_MAX || (l->capacity && l->n > l->capacity)) return false;
    return c->row >= 0 && c->row < l->n && cloud_song(&l->songs[c->row]) &&
           !strcmp(l->songs[c->row].id, c->target.id);
}
// PUT replaces every track. Never infer completeness from the visible row
// count, or send a truncated prefix, including when an ID is unrepresentable.
static bool cloud_orderable(const struct app *a, uint64_t *order) {
    const struct list *l = &a->tabs[LIBRARY];
    if (!a->playlist_complete || a->next_offset || a->library_incomplete ||
        l->n < 2 || l->n > LIST_MAX) return false;

    // Keep the index at most half full. Compare full IDs even on hash
    // collisions and leave the list's shared sorting workspace untouched.
    unsigned size = 1;
    while (size < 2u * l->n) size *= 2;
    int *slots = calloc(size, sizeof *slots);
    if (!slots) return false;
    uint64_t sequence = l->n;
    bool ok = true;
    for (int i = 0; i < l->n; i++) {
        const struct song *song = &l->songs[i];
        if (!cloud_song(song)) {
            ok = false;
            break;
        }
        uint64_t hash = 14695981039346656037ull;
        for (const char *p = song->id; *p; ++p) hash = (hash ^ *p) * 1099511628211ull;
        unsigned slot = hash & (size - 1);
        while (slots[slot] && strcmp(song->id, l->songs[slots[slot] - 1].id))
            slot = (slot + 1) & (size - 1);
        if (slots[slot]) {
            ok = false;
            break;
        }
        slots[slot] = i + 1;
        // Detect in-place changes between the track menu and confirmation.
        sequence = (sequence ^ hash) * 1099511628211ull;
    }
    free(slots);
    if (ok) *order = sequence;
    return ok;
}
static bool cloud_removable(const struct app *a) {
    const struct list *l = &a->tabs[LIBRARY];
    const struct controls *c = a->controls;
    // Removal is by ID. An unloaded page might contain the same ID again.
    if (!a->playlist_complete || a->next_offset || a->library_incomplete) return false;
    for (int i = 0; i < l->n; i++)
        if (i != c->row && !strcmp(l->songs[i].id, c->target.id)) return false;
    return true;
}
static bool cloud_source(const struct app *a) {
    const struct controls *c = a->controls;
    const struct list *q = &a->tabs[QUEUE];
    return cloud_online(a) && c->cloud_epoch == a->snapshot_epoch &&
           c->cloud_count > 0 && c->cloud_count <= LIST_MAX &&
           (c->cloud_queue ? q->revision == c->cloud_queue_revision && q->n == c->cloud_count
                           : c->cloud_count == 1);
}
static bool cloud_prepare(struct app *a, bool queue) {
    struct controls *c = a->controls;
    const struct list *q = &a->tabs[QUEUE];
    c->cloud_queue = queue;
    c->cloud_epoch = a->snapshot_epoch;
    c->cloud_queue_revision = q->revision;
    c->cloud_count = queue ? q->n : 1;
    if (!queue) c->cloud_song = c->target;
    if (!cloud_online(a))
        COPY(a->status, "Connect to Apple Music to edit playlists");
    else if (!cloud_source(a))
        COPY(a->status, "Queue Apple Music songs first");
    else {
        const struct song *songs = queue ? q->songs : &c->cloud_song;
        for (int i = 0; i < c->cloud_count; ++i)
            if (!cloud_song(&songs[i])) {
                snprintf(a->status, sizeof a->status, "Track %d is not an Apple Music catalog song", i + 1);
                c->cloud_count = 0;
                return false;
            }
        return true;
    }
    c->cloud_count = 0;
    return false;
}
static json_t *cloud_ids(const struct song *songs, int n) {
    if (n < 1 || n > LIST_MAX) return NULL;
    json_t *ids = json_array();
    if (!ids) return NULL;
    for (int i = 0; i < n; i++) {
        const struct song *s = &songs[i];
        if (!cloud_song(s) || json_array_append_new(ids, json_string(s->id))) {
            json_decref(ids);
            return NULL;
        }
    }
    return ids;
}
static bool cloud_reorder(struct app *a) {
    const struct controls *c = a->controls;
    const struct list *l = &a->tabs[LIBRARY];
    json_t *original = cloud_ids(l->songs, l->n);
    if (!original) return false;
    // Share immutable ID strings. Inserting at the final index after removal
    // preserves every intervening track and leaves the live list untouched.
    json_t *desired = json_copy(original);
    bool ok = desired && json_array_size(desired) == (size_t)l->n &&
              !json_array_remove(desired, c->row) &&
              !json_array_insert(desired, c->cloud_to, json_array_get(original, c->row)) &&
              firefox_playlist_reorder(a->ff, c->cloud_id, original, desired);
    json_decref(desired);
    json_decref(original);
    return ok;
}
static bool cloud_write(struct app *a, const char *name) {
    struct controls *c = a->controls;
    if (!cloud_source(a)) {
        COPY(a->status, "Queue or account changed. Choose songs again.");
        return false;
    }
    const struct song *songs = c->cloud_queue ? a->tabs[QUEUE].songs : &c->cloud_song;
    json_t *ids = cloud_ids(songs, c->cloud_count);
    bool ok = ids && (name ? firefox_playlist(a->ff, name, ids)
                           : firefox_playlist_add(a->ff, c->cloud_id, ids));
    json_decref(ids);
    COPY(a->status, !ok ? "Could not start Apple playlist update" :
                    name ? "Creating a private Apple playlist…" : "Adding songs to Apple playlist…");
    return ok;
}
bool cloud_submit(struct app *a, enum sheet sheet) {
    struct controls *c = a->controls;
    const char *name = c->input;
    if (strlen(name) > 120 || !name[strspn(name, " ")]) {
        COPY(a->status, "Enter a playlist name of up to 120 bytes");
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
        if (*p < 32 || *p == 127 || (*p == 0xc2 && p[1] >= 0x80 && p[1] <= 0x9f)) {
            COPY(a->status, "Remove control characters from the name");
            return false;
        }
    if (sheet == CLOUD_LIST) {
        if (!cloud_write(a, name)) return false;
        c->cloud_count = 0;
        return true;
    }
    if (sheet != CLOUD_RENAME_LIST || !cloud_current(a))
        COPY(a->status, "Playlist changed. Open it again.");
    else if (!strcmp(c->cloud_name, name))
        COPY(a->status, "Enter a different name");
    else if (!firefox_playlist_rename(a->ff, c->cloud_id, name))
        COPY(a->status, "Could not start playlist rename. Try again.");
    else {
        COPY(a->status, "Renaming Apple playlist…");
        return true;
    }
    return false;
}
void cloud_menu(struct app *a, enum sheet type) {
    struct controls *c = a->controls;
    const struct list *l = &a->tabs[LIBRARY];
    char label[96];
    if (type == TRACK) {
        if (!cloud_capture(a) || !cloud_row(a)) return;
        button(a, ICON_MUSIC, "Rename Apple playlist", CLOUD_RENAME, 0);
        bool orderable = cloud_orderable(a, &c->cloud_order);
        if (orderable) {
            if (c->row > 0) button(a, ICON_UP, "Move up in Apple playlist", CLOUD_MOVE_UP, 0);
            if (c->row + 1 < l->n) button(a, ICON_DOWN, "Move down in Apple playlist", CLOUD_MOVE_DOWN, 0);
            button(a, ICON_LIST, "Move to position…", CLOUD_MOVE_TO, 0);
        } else if (l->n > 1)
            option(a, ICON_LIST, "Reorder unavailable", "Needs a complete list of unique songs", TEXT_ONLY, 0);
        if (orderable || cloud_removable(a))
            button(a, ICON_CLOSE, "Remove from Apple playlist", CLOUD_REMOVE_TRACK, 0);
        return;
    }
    if (type == CLOUD_POSITION) {
        snprintf(label, sizeof label, "Move track %d to position", c->row + 1);
        char hint[80];
        snprintf(hint, sizeof hint, "Enter a position from 1 to %d", l->n);
        text_entry(a, label, hint);
        // Enter reviews the move. Only the separate confirmation can write.
        c->items[0].op = CLOUD_MOVE_TO;
        COPY(c->items[0].title, "Review move");
        button(a, ICON_LEFT, "Cancel", CLOUD_ABORT, 0);
        option(a, ICON_MUSIC, c->target.name, c->target.artist, TEXT_ONLY, 0);
        return;
    }
    if (type == CLOUD_LIST || type == CLOUD_RENAME_LIST) {
        if (type == CLOUD_LIST && cloud_prepare(a, true)) {
            text_entry(a, "New Apple playlist", "Private playlist name");
            snprintf(label, sizeof label, "Create with %d song%s", c->cloud_count, c->cloud_count == 1 ? "" : "s");
            COPY(c->items[0].title, label);
        } else if (type == CLOUD_RENAME_LIST && cloud_capture(a)) {
            text_entry(a, "Rename Apple playlist", "New playlist name");
            COPY(c->input, c->cloud_name);
            COPY(c->items[0].title, "Rename playlist");
        } else {
            COPY(c->title, "Apple playlist unavailable");
            COPY(c->hint, type == CLOUD_LIST ? a->status : "Open an editable Apple playlist first.");
            button(a, ICON_LEFT, "Close", CLOUD_ABORT, 0);
        }
        return;
    }

    COPY(c->hint, c->cloud_name);
    button(a, ICON_LEFT, "Cancel", CLOUD_ABORT, 0);
    if (type == CLOUD_CONFIRM) {
        COPY(c->title, "Add to Apple playlist?");
        if (!cloud_source(a)) {
            COPY(c->hint, "Queue or account changed. Choose songs again.");
            return;
        }
        snprintf(label, sizeof label, "Add %d song%s to this playlist", c->cloud_count,
                 c->cloud_count == 1 ? "" : "s");
        button(a, ICON_PLUS, label, CLOUD_ADD, 0);
        const struct song *songs = c->cloud_queue ? a->tabs[QUEUE].songs : &c->cloud_song;
        int shown = c->cloud_count > 100 ? 100 : c->cloud_count;
        for (int i = 0; i < shown; i++)
            option(a, ICON_MUSIC, songs[i].name, songs[i].artist, TEXT_ONLY, 0);
        if (shown < c->cloud_count) {
            snprintf(label, sizeof label, "And %d more from the queue", c->cloud_count - shown);
            button(a, ICON_QUEUE, label, TEXT_ONLY, 0);
        }
    } else {
        bool remove = c->cloud_op == CLOUD_REMOVE_TRACK;
        COPY(c->title, remove ? "Remove from Apple playlist?" : "Change Apple playlist order?");
        if (remove) {
            button(a, ICON_CLOSE, "Remove from this playlist only", CLOUD_REMOVE_TRACK, 0);
            if (!a->playlist_complete || a->library_incomplete || a->next_offset)
                button(a, ICON_LIST, "Repeated entries may also be removed", TEXT_ONLY, 0);
        } else {
            snprintf(label, sizeof label, "Move track %d to position %d of %d", c->row + 1,
                     c->cloud_to + 1, l->n);
            button(a, c->cloud_to < c->row ? ICON_UP : ICON_DOWN, label, c->cloud_op, 0);
        }
        option(a, ICON_MUSIC, c->target.name, c->target.artist, TEXT_ONLY, 0);
    }
}

bool cloud_pick(struct app *a, int index) {
    struct controls *c = a->controls;
    if (!c->cloud_count || a->page != LIBRARY || a->library_kind != EDITABLE_ROWS) return false;
    if (!catalog_editable(a, index)) {
        COPY(a->status, "Wait for editable playlists to load");
        a->dirty = true;
        return true;
    }
    if (!cloud_source(a) || c->cloud_generation != a->library_generation) {
        COPY(a->status, "Queue or account changed. Choose songs again.");
        c->cloud_count = 0;
        a->dirty = true;
        return true;
    }
    const struct song *list = a->tabs[LIBRARY].songs + index;
    c->row = index;
    c->cloud_revision = a->tabs[LIBRARY].revision;
    COPY(c->cloud_id, list->collection);
    COPY(c->cloud_name, list->name);
    open_menu(a, CLOUD_CONFIRM);
    return true;
}
// Only decimal, one-based positions. Checking against the bounded list on
// every digit also rejects oversized pasted values before they can overflow.
static int cloud_position(const char *input, int count) {
    int position = 0;
    for (const char *p = input; *p; ++p) {
        if (*p < '0' || *p > '9') return -1;
        position = position * 10 + (*p - '0');
        if (position > count) return -1;
    }
    return position - 1;
}
void cloud_action(struct app *a, enum sheet origin, int op, int argument) {
    struct controls *c = a->controls;
    const struct list *l = &a->tabs[LIBRARY];
    if (op == CLOUD_BEGIN) {
        c->cloud_count = 0;
        if (a->getting_library) {
            COPY(a->status, "Wait for Apple Music to finish loading");
            return;
        }
        if (!cloud_prepare(a, argument != 0)) return;
        catalog_open(a, "editable", "Choose an Apple playlist");
        c->cloud_generation = a->library_generation;
        return;
    }
    if (op == CLOUD_ABORT) {
        c->cloud_count = 0;
        c->cloud_op = 0;
        return;
    }
    if (op == CLOUD_ADD) {
        if (origin != CLOUD_CONFIRM || a->page != LIBRARY ||
            c->cloud_generation != a->library_generation || c->cloud_revision != l->revision ||
            !catalog_editable(a, c->row) || strcmp(c->cloud_id, l->songs[c->row].collection) ||
            strcmp(c->cloud_name, l->songs[c->row].name))
            COPY(a->status, "Playlist changed. Choose the playlist again.");
        else
            cloud_write(a, NULL);
        c->cloud_count = 0;
        return;
    }
    if (origin != TRACK && origin != CLOUD_EDIT_CONFIRM && origin != CLOUD_POSITION) return;
    if (origin != TRACK && op != c->cloud_op) return;
    if (!cloud_current(a) || !cloud_row(a)) {
        c->cloud_op = 0;
        COPY(a->status, "Playlist changed. Choose the track again.");
        return;
    }
    if (op == CLOUD_RENAME && origin == TRACK) {
        open_menu(a, CLOUD_RENAME_LIST);
        return;
    }
    bool remove = op == CLOUD_REMOVE_TRACK;
    bool move = op == CLOUD_MOVE_UP || op == CLOUD_MOVE_DOWN || op == CLOUD_MOVE_TO;
    uint64_t order;
    if (remove ? !cloud_removable(a) : (!move || !cloud_orderable(a, &order) || order != c->cloud_order)) {
        c->cloud_op = 0;
        COPY(a->status, "Cannot safely edit these tracks. Refresh the playlist.");
        return;
    }
    if (origin == TRACK) {
        c->cloud_op = op;
        if (op == CLOUD_MOVE_TO) {
            c->cloud_to = -1;
            open_menu(a, CLOUD_POSITION);
            return;
        }
        if (move) c->cloud_to = c->row + (op == CLOUD_MOVE_UP ? -1 : 1);
    } else if (origin == CLOUD_POSITION) {
        if (op != CLOUD_MOVE_TO || c->cloud_to != -1) return;
        int to = cloud_position(c->input, l->n);
        if (to < 0 || to == c->row) {
            open_menu(a, CLOUD_POSITION);
            snprintf(c->hint, sizeof c->hint, "%s. Enter a position from 1 to %d",
                     to < 0 ? "Invalid position" : "Already here", l->n);
            return;
        }
        c->cloud_to = to;
    }
    if (move && (c->cloud_to < 0 || c->cloud_to >= l->n || c->cloud_to == c->row)) {
        c->cloud_op = 0;
        COPY(a->status, "Choose a different playlist position.");
        return;
    }
    if (origin != CLOUD_EDIT_CONFIRM) {
        open_menu(a, CLOUD_EDIT_CONFIRM);
        return;
    }
    c->cloud_op = 0;
    if (remove) {
        COPY(a->status, firefox_playlist_remove(a->ff, c->cloud_id, c->target.id)
             ? "Removing track from Apple playlist…" : "Could not start playlist removal");
    } else {
        COPY(a->status, cloud_reorder(a) ? "Updating Apple playlist order…" : "Could not start playlist reorder");
    }
}
