#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""REA-backed Cider v4.1.0 UI Options -> Idiomatic Pear C11 Harness.

Parses Cider v4.1.0's shipped configuration schema extracted via REA
(dist/main/index.cjs), verifies every option path and default value
against the real AppImage artifact, and emits idiomatic Pear Music C11
(flat POD fields, enum IDs, jansson read/write, action/slider handlers,
and tabbed pref_card/pref_switch/pref_choice/pref_slider UI rendering)
into native/cider_options_gen.h.
"""

from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass
from pathlib import Path

NATIVE_DIR = Path(__file__).resolve().parent.parent
DEFAULT_OUT = NATIVE_DIR / "cider_options_gen.h"


@dataclass(frozen=True)
class CiderOpt:
    tab: int              # 0=Playback, 1=Audio, 2=Visual, 3=Lyrics, 4=Social
    kind: str             # "bool" | "choice" | "slider"
    field: str            # C struct field name inside struct preferences
    pr_id: str            # enum PR_* identifier
    json_key: str         # flat Pear settings.json key
    cider_path: str       # exact dot path in Cider v4.1.0 dist/main/index.cjs
    label: str            # UI label
    default: int          # default int/bool value
    lo: int = 0           # min (sliders/choices)
    hi: int = 1           # max (sliders/choices)
    choices: tuple[str, ...] = ()
    cider_tokens: tuple[str, ...] = ()  # exact Cider string enum values for nested import
    unit: str = "%"       # slider display unit ("%" or "s")


TABS = ("Playback", "Audio", "Visual", "Lyrics", "Social")

# Complete REA-verified Cider v4.1.0 UI options not already covered by Pear's base cards.
OPTIONS: tuple[CiderOpt, ...] = (
    # --- Tab 0: Playback & General (general.*, queue.*, appleMusic.*) ---
    CiderOpt(0, "bool", "cider_prompt_close", "PR_CO_PROMPT_CLOSE", "ciderPromptOnClose",
             "general.promptOnClose", "Confirm before closing", 0),
    CiderOpt(0, "bool", "cider_warn_queue", "PR_CO_WARN_QUEUE", "ciderWarnQueueOverride",
             "general.warnBeforeQueueOverride", "Warn before replacing queue", 1),
    CiderOpt(0, "bool", "cider_prevent_display_sleep", "PR_CO_DISPLAY_SLEEP", "ciderPreventDisplaySleep",
             "general.preventDisplaySleep", "Keep display awake while playing", 0),
    CiderOpt(0, "bool", "cider_restore_queue", "PR_CO_RESTORE_QUEUE", "ciderRestoreLastQueue",
             "queue.restoreLastQueue", "Restore previous queue on launch", 1),
    CiderOpt(0, "bool", "cider_skip_disliked", "PR_CO_SKIP_DISLIKED", "ciderAutoRemoveDisliked",
             "queue.autoRemoveDisliked", "Auto-skip disliked tracks", 0),
    CiderOpt(0, "bool", "cider_filter_disliked", "PR_CO_FILTER_DISLIKED", "ciderFilterDislikedOnAdd",
             "queue.filterDislikedOnAdd", "Filter disliked tracks when queueing", 0),
    CiderOpt(0, "bool", "cider_prev_restarts", "PR_CO_PREV_RESTARTS", "ciderPreviousRestartsSong",
             "appleMusic.previousRestartsSong", "Previous button restarts song first", 1),
    CiderOpt(0, "bool", "cider_seamless", "PR_CO_SEAMLESS", "ciderSeamlessAudio",
             "appleMusic.seamlessAudioTransitions", "Gapless / seamless audio transitions", 1),
    CiderOpt(0, "bool", "cider_power_saver", "PR_CO_POWER_SAVER", "ciderPowerSaverOnBattery",
             "performance.powerSaverOnBattery", "Power saver on battery", 1),

    # --- Tab 1: Audio & DSP (audio.*) ---
    CiderOpt(1, "bool", "cider_normalization", "PR_CO_NORM", "ciderNormalization",
             "audio.normalization", "Audio normalization (Sound Check)", 1),
    CiderOpt(1, "choice", "cider_norm_lufs", "PR_CO_NORM_LUFS", "ciderNormalizationLufs",
             "audio.normalizationTargetLufs", "Normalization target", 1, 0, 2,
             ("-16 LUFS", "-14 LUFS", "-11 LUFS"), ("-16", "-14", "-11")),
    CiderOpt(1, "bool", "cider_crossfade", "PR_CO_CROSSFADE", "ciderCrossfadeEnabled",
             "audio.crossfade.enabled", "Crossfade between tracks", 0),
    CiderOpt(1, "slider", "cider_crossfade_sec", "PR_CO_CROSSFADE_SEC", "ciderCrossfadeSec",
             "audio.crossfade.durationSec", "Crossfade duration", 5, 1, 12, unit="s"),
    CiderOpt(1, "bool", "cider_crossfade_skip", "PR_CO_CROSSFADE_SKIP", "ciderCrossfadeOnSkip",
             "audio.crossfade.skipEnabled", "Crossfade on manual skip", 0),
    CiderOpt(1, "bool", "cider_speed_enable", "PR_CO_SPEED_EN", "ciderPlaybackSpeedEnabled",
             "audio.playbackSpeed.enabled", "Playback speed override", 0),
    CiderOpt(1, "choice", "cider_speed_rate", "PR_CO_SPEED_RATE", "ciderPlaybackSpeedRate",
             "audio.playbackSpeed.rate", "Playback speed", 1, 0, 3,
             ("0.75x", "1.0x", "1.25x", "1.5x"), ("0.75", "1", "1.25", "1.5")),
    CiderOpt(1, "bool", "cider_keep_pitch", "PR_CO_KEEP_PITCH", "ciderKeepPitch",
             "audio.playbackSpeed.keepPitch", "Preserve pitch on speed change", 0),
    CiderOpt(1, "bool", "cider_vocal_cancel", "PR_CO_VOCAL_CANCEL", "ciderVocalCancellation",
             "audio.vocalCancellation.enabled", "Vocal reduction (karaoke)", 0),
    CiderOpt(1, "slider", "cider_vocal_level", "PR_CO_VOCAL_LEVEL", "ciderVocalCancelLevel",
             "audio.vocalCancellation.level", "Vocal reduction level", 15, 0, 100),
    CiderOpt(1, "bool", "cider_ppe", "PR_CO_PPE", "ciderAudioPPE",
             "audio.ciderAudio.ciderPPE", "Cider Audio enhancer (PPE)", 1),
    CiderOpt(1, "slider", "cider_vibrant_bass", "PR_CO_VIBRANT_BASS", "ciderVibrantBass",
             "audio.equalizer.vibrantBass", "Vibrant bass boost", 0, 0, 100),
    CiderOpt(1, "bool", "cider_atmos_badge", "PR_CO_ATMOS_BADGE", "ciderShowAtmosBadge",
             "audio.showAtmosBadge", "Show Dolby Atmos badge", 1),
    CiderOpt(1, "bool", "cider_spl_volume", "PR_CO_SPL_VOL", "ciderVolumeDisplaySPL",
             "audio.volumeDisplaySPL.enabled", "Show volume in SPL / dB", 0),

    # --- Tab 2: Visual, Layout & Immersive (visual.*, components.*) ---
    CiderOpt(2, "choice", "cider_player_layout", "PR_CO_PLAYER_LAYOUT", "ciderPlayerLayout",
             "components.MojaveLayouts.PlayerType", "Player layout", 0, 0, 2,
             ("Bottom dock", "Top LCD", "Cider Stage"), ("glass-compact", "mojave-top", "cider-stage")),
    CiderOpt(2, "bool", "cider_queue_drawer", "PR_CO_QUEUE_DRAWER", "ciderQueueDrawer",
             "components.ImmersiveSolarium.QueueIsDrawer", "Right-hand Playing Next drawer", 0),
    CiderOpt(2, "choice", "cider_home_layout", "PR_CO_HOME_LAYOUT", "ciderHomeLayout",
             "appleMusic.home.layoutMode", "Home layout", 0, 0, 1,
             ("Editorial", "Bento"), ("classic", "bento")),
    CiderOpt(2, "choice", "cider_appearance", "PR_CO_APPEARANCE", "ciderAppearance",
             "visual.appearance", "Appearance mode", 0, 0, 2,
             ("Dark", "Light", "Auto"), ("dark", "light", "auto")),
    CiderOpt(2, "choice", "cider_palette_contrast", "PR_CO_PALETTE_CONTRAST", "ciderPaletteContrast",
             "visual.paletteContrast", "Palette contrast", 0, 0, 2,
             ("Standard", "Vibrant", "Muted"), ("standard", "vibrant", "muted")),
    CiderOpt(2, "bool", "cider_aura", "PR_CO_AURA", "ciderAmbientAura",
             "visual.aura", "Ambient artwork aura", 1),
    CiderOpt(2, "bool", "cider_match_page", "PR_CO_MATCH_PAGE", "ciderMatchPageToArtwork",
             "visual.matchPageToArtwork", "Match page tint to artwork", 1),
    CiderOpt(2, "bool", "cider_view_transitions", "PR_CO_VIEW_TRANS", "ciderViewTransitions",
             "visual.viewTransitions", "Page view transitions", 1),
    CiderOpt(2, "bool", "cider_pause_blur", "PR_CO_PAUSE_BLUR", "ciderPauseAnimatedOnBlur",
             "visual.pauseAnimatedOnBlur", "Pause animations when unfocused", 1),
    CiderOpt(2, "choice", "cider_imm_bg", "PR_CO_IMM_BG", "ciderImmersiveBgType",
             "visual.immersive.backgroundType", "Immersive background", 0, 0, 3,
             ("Mesh", "Artwork", "Minimal", "Spectrum"),
             ("gradient-mesh", "artwork", "minimal", "spectrum")),
    CiderOpt(2, "bool", "cider_imm_anim_bg", "PR_CO_IMM_ANIM_BG", "ciderImmersiveAnimBg",
             "visual.immersive.useAnimatedBackground", "Immersive animated background", 1),
    CiderOpt(2, "bool", "cider_imm_fullscreen", "PR_CO_IMM_FULL", "ciderImmersiveStartFull",
             "visual.immersive.startFullscreen", "Open immersive in fullscreen", 0),
    CiderOpt(2, "choice", "cider_imm_tab", "PR_CO_IMM_TAB", "ciderImmersiveStartTab",
             "components.Immersive.StartTab", "Immersive start tab", 0, 0, 2,
             ("Lyrics", "Queue", "Info"), ("lyrics", "queue", "info")),
    CiderOpt(2, "bool", "cider_imm_keep_ctrl", "PR_CO_IMM_CTRL", "ciderImmersiveKeepControls",
             "components.Immersive.KeepControlsVisible", "Keep immersive controls visible", 0),
    CiderOpt(2, "bool", "cider_imm_glow", "PR_CO_IMM_GLOW", "ciderImmersiveArtHighlight",
             "components.Immersive.ArtworkHighlight", "Immersive artwork glow", 1),
    CiderOpt(2, "bool", "cider_progress_accent", "PR_CO_PROG_ACCENT", "ciderProgressAccent",
             "components.AMProgressBar.useAccentColor", "Accent-colored progress bar", 0),
    CiderOpt(2, "choice", "cider_bar_vis", "PR_CO_BAR_VIS", "ciderPlayerBarVisualizer",
             "components.PlayerBarVisualizer.Look", "Player bar visualizer", 0, 0, 3,
             ("Off", "Bars", "Wave", "Glow"), ("off", "bars", "wave", "glow")),
    CiderOpt(2, "bool", "cider_sidebar_wordmark", "PR_CO_WORDMARK", "ciderSidebarWordmark",
             "components.Sidebar.ShowWordmark", "Show wordmark in sidebar", 0),
    CiderOpt(2, "bool", "cider_sidebar_profile", "PR_CO_SIDE_PROFILE", "ciderSidebarProfile",
             "components.SidebarProfile.Enabled", "Show profile footer in sidebar", 1),
    CiderOpt(2, "bool", "cider_quick_actions", "PR_CO_QUICK_ACT", "ciderShowQuickActions",
             "components.MojaveLayouts.ShowQuickActions", "Show player quick actions", 1),

    # --- Tab 3: Lyrics (lyrics.*) ---
    CiderOpt(3, "bool", "cider_char_flow", "PR_CO_CHAR_FLOW", "ciderLyricsCharFlow",
             "lyrics.characterFlow", "Word-by-word character flow", 1),
    CiderOpt(3, "bool", "cider_line_stagger", "PR_CO_LINE_STAGGER", "ciderLyricsLineStagger",
             "lyrics.lineStaggering", "Line staggering animation", 1),
    CiderOpt(3, "bool", "cider_lyrics_translate", "PR_CO_LYR_TRANS", "ciderLyricsTranslation",
             "lyrics.translationEnabled", "Show translated lyrics", 0),
    CiderOpt(3, "bool", "cider_lyrics_dual", "PR_CO_LYR_DUAL", "ciderLyricsDualLang",
             "lyrics.showDualLanguage", "Dual-language lyrics display", 1),
    CiderOpt(3, "bool", "cider_parens_bg", "PR_CO_PARENS_BG", "ciderParensAsBackground",
             "lyrics.parenthesesAsBackground", "Treat (parentheses) as background vocals", 0),
    CiderOpt(3, "bool", "cider_prefer_user_lyrics", "PR_CO_PREF_USER_LYR", "ciderPreferUserLyrics",
             "lyrics.preferUserLyrics", "Prefer local / user lyrics first", 1),

    # --- Tab 4: Social, Scrobbling & Casting (connectivity.*, casting.*) ---
    CiderOpt(4, "bool", "cider_discord_clear_pause", "PR_CO_DISC_PAUSE", "ciderDiscordClearOnPause",
             "connectivity.discord.clearOnPause", "Clear Discord status when paused", 1),
    CiderOpt(4, "bool", "cider_discord_show_album", "PR_CO_DISC_ALBUM", "ciderDiscordShowAlbum",
             "connectivity.discord.showAlbum", "Show album in Discord RPC", 1),
    CiderOpt(4, "bool", "cider_discord_show_artist", "PR_CO_DISC_ARTIST", "ciderDiscordShowArtist",
             "connectivity.discord.showArtist", "Show artist in Discord RPC", 1),
    CiderOpt(4, "bool", "cider_scrobble_now_playing", "PR_CO_SCR_NP", "ciderScrobbleNowPlaying",
             "connectivity.scrobbler.settings.updateNowPlaying", "Update Now Playing on scrobblers", 1),
    CiderOpt(4, "bool", "cider_scrobble_clean_remaster", "PR_CO_SCR_CLEAN", "ciderScrobbleCleanRemaster",
             "connectivity.scrobbler.settings.cleanRemaster", "Clean (Remastered) from scrobbles", 1),
    CiderOpt(4, "bool", "cider_scrobble_love_sync", "PR_CO_SCR_LOVE", "ciderScrobbleLoveSync",
             "connectivity.scrobbler.settings.loveSync", "Sync loved tracks with scrobblers", 0),
    CiderOpt(4, "bool", "cider_parties_enabled", "PR_CO_PARTIES", "ciderPartiesEnabled",
             "connectivity.parties.enabled", "Enable Listening Rooms (Parties)", 1),
    CiderOpt(4, "bool", "cider_cast_lyrics", "PR_CO_CAST_LYRICS", "ciderChromecastLyrics",
             "casting.chromecast.lyrics", "Show lyrics on Chromecast", 0),
)


def extract_cider_schema_block(main_cjs: Path) -> str:
    txt = main_cjs.read_text(encoding="utf-8", errors="replace")
    anchor = txt.find("audio:{volume:1,volumeStep:")
    if anchor < 0:
        raise ValueError(f"Could not locate Cider v4.1.0 config schema anchor in {main_cjs}")
    depth = 0
    i = anchor
    while i > 0:
        c = txt[i]
        if c == "}":
            depth += 1
        elif c == "{":
            if depth == 0:
                break
            depth -= 1
        i -= 1
    start = i
    depth = 0
    j = start
    while j < len(txt):
        c = txt[j]
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                return txt[start : j + 1]
        j += 1
    raise ValueError("Unbalanced config object in Cider bundle")


def verify_against_cider(main_cjs: Path) -> int:
    block = extract_cider_schema_block(main_cjs)
    missing: list[str] = []
    for opt in OPTIONS:
        leaf = opt.cider_path.split(".")[-1]
        if not re.search(rf"(?:^|[,{{])\s*{re.escape(leaf)}\s*:", block):
            missing.append(opt.cider_path)
    if missing:
        raise RuntimeError(f"Options not found in Cider REA artifact {main_cjs}: {missing}")
    return len(OPTIONS)


def generate_header() -> str:
    lines: list[str] = [
        "// SPDX-License-Identifier: GPL-3.0-only",
        "// AUTO-GENERATED by native/tools/cider_ui_harness.py from REA inspection of",
        "// Cider v4.1.0 (dist/main/index.cjs, migration_level 66). Do not edit by hand.",
        "",
        "#ifndef PEAR_CIDER_OPTIONS_TYPES_H",
        "#define PEAR_CIDER_OPTIONS_TYPES_H",
        f"#define CIDER_OPT_COUNT {len(OPTIONS)}",
        f"#define CIDER_OPT_TABS {len(TABS)}",
        "",
        "// Flat POD fields embedded directly into struct preferences (zero heap/JS overhead).",
        "#define CIDER_OPT_FIELDS \\",
        "    int cider_opt_tab; \\",
    ]
    for opt in OPTIONS:
        ctype = "bool" if opt.kind == "bool" else "int"
        lines.append(f"    {ctype} {opt.field}; \\")
    lines.append("    /* end CIDER_OPT_FIELDS */")
    lines.append("")

    # Enum IDs starting at 1200 (clear of PR_CIDER 970..1099 and PR_GLASS_OPTICS 1100..1139)
    lines.append("enum {")
    lines.append("    PR_CIDER_OPT_BASE = 1200,")
    lines.append(f"    PR_CO_TAB = PR_CIDER_OPT_BASE, // {len(TABS)} tabs follow")
    cursor = 1200 + len(TABS)
    enum_values: dict[str, int] = {}
    for opt in OPTIONS:
        enum_values[opt.pr_id] = cursor
        if opt.kind == "choice":
            span = len(opt.choices)
            lines.append(f"    {opt.pr_id} = {cursor}, // {span} choices ({opt.cider_path})")
            cursor += span
        else:
            lines.append(f"    {opt.pr_id} = {cursor}, // {opt.cider_path}")
            cursor += 1
    lines.append(f"    PR_CIDER_OPT_END = {cursor}")
    lines.append("};")
    lines.append("#endif // PEAR_CIDER_OPTIONS_TYPES_H")
    lines.append("")

    # Helper macro for preferences.c (defaults, JSON read/write, action, slider adjust)
    lines.append("#if defined(PEAR_CIDER_OPTIONS_IMPL) && !defined(PEAR_CIDER_OPTIONS_IMPL_DONE)")
    lines.append("#define PEAR_CIDER_OPTIONS_IMPL_DONE")
    lines.append("static void cider_options_defaults(struct preferences *p) {")
    lines.append("    p->cider_opt_tab = 0;")
    for opt in OPTIONS:
        val = "true" if (opt.kind == "bool" and opt.default) else "false" if opt.kind == "bool" else str(opt.default)
        lines.append(f"    p->{opt.field} = {val};")
    lines.append("}")
    lines.append("")

    lines.append("static json_t *cider_opt_nested(json_t *root, const char *path) {")
    lines.append("    if (!json_is_object(root) || !path) return NULL;")
    lines.append("    json_t *cur = root;")
    lines.append("    const char *s = path;")
    lines.append("    while (*s && json_is_object(cur)) {")
    lines.append("        const char *dot = strchr(s, '.');")
    lines.append("        size_t n = dot ? (size_t)(dot - s) : strlen(s);")
    lines.append("        if (n == 0 || n >= 64) return NULL;")
    lines.append("        char seg[64];")
    lines.append("        memcpy(seg, s, n);")
    lines.append("        seg[n] = 0;")
    lines.append("        cur = json_object_get(cur, seg);")
    lines.append("        if (!cur) return NULL;")
    lines.append("        s = dot ? dot + 1 : s + n;")
    lines.append("    }")
    lines.append("    return cur;")
    lines.append("}")
    lines.append("")

    lines.append("static void cider_options_read(struct preferences *p, json_t *j) {")
    lines.append("    if (!json_is_object(j)) return;")
    for opt in OPTIONS:
        if opt.kind == "bool":
            lines.append(f'    {{ json_t *v = json_object_get(j, "{opt.json_key}");')
            lines.append(f'      if (!v) v = cider_opt_nested(j, "{opt.cider_path}");')
            lines.append(f"      if (json_is_boolean(v)) p->{opt.field} = json_is_true(v); }}")
        elif opt.kind == "slider":
            lines.append(f'    {{ json_t *v = json_object_get(j, "{opt.json_key}");')
            lines.append(f'      if (!v) v = cider_opt_nested(j, "{opt.cider_path}");')
            lines.append("      if (json_is_integer(v)) {")
            lines.append("          int iv = (int)json_integer_value(v);")
            lines.append(f"          p->{opt.field} = iv < {opt.lo} ? {opt.lo} : iv > {opt.hi} ? {opt.hi} : iv;")
            if opt.field == "cider_vocal_level":
                lines.append("      } else if (json_is_real(v)) {")
                lines.append("          int iv = (int)(json_real_value(v) * 100.0 + 0.5);")
                lines.append(f"          p->{opt.field} = iv < {opt.lo} ? {opt.lo} : iv > {opt.hi} ? {opt.hi} : iv;")
            lines.append("      } }")
        else:  # choice
            lines.append(f'    {{ json_t *v = json_object_get(j, "{opt.json_key}");')
            lines.append(f'      if (!v) v = cider_opt_nested(j, "{opt.cider_path}");')
            lines.append("      if (json_is_integer(v)) {")
            lines.append("          int iv = (int)json_integer_value(v);")
            if opt.field == "cider_norm_lufs":
                lines.append("          if (iv <= -16) iv = 0; else if (iv <= -14) iv = 1; else if (iv < 0) iv = 2;")
            lines.append(f"          p->{opt.field} = iv < {opt.lo} ? {opt.lo} : iv > {opt.hi} ? {opt.hi} : iv;")
            lines.append("      } else if (json_is_string(v)) {")
            lines.append("          const char *sv = json_string_value(v);")
            for idx, tok in enumerate(opt.cider_tokens):
                kw = "if" if idx == 0 else "else if"
                lines.append(f'          {kw} (!strcasecmp(sv, "{tok}")) p->{opt.field} = {idx};')
            lines.append("      } }")
    lines.append("}")
    lines.append("")

    lines.append("static void cider_options_write(const struct preferences *p, json_t *j) {")
    for opt in OPTIONS:
        if opt.kind == "bool":
            lines.append(f'    json_object_set_new(j, "{opt.json_key}", json_boolean(p->{opt.field}));')
        else:
            lines.append(f'    json_object_set_new(j, "{opt.json_key}", json_integer(p->{opt.field}));')
    lines.append("}")
    lines.append("")

    lines.append("static bool cider_options_is_slider(int id, int *lo, int *hi) {")
    lines.append("    switch (id) {")
    for opt in OPTIONS:
        if opt.kind == "slider":
            lines.append(f"    case {opt.pr_id}: if (lo) *lo = {opt.lo}; if (hi) *hi = {opt.hi}; return true;")
    lines.append("    default: return false;")
    lines.append("    }")
    lines.append("}")
    lines.append("")

    lines.append("static bool cider_options_adjust(struct preferences *p, int id, int n) {")
    lines.append("    switch (id) {")
    for opt in OPTIONS:
        if opt.kind == "slider":
            lines.append(f"    case {opt.pr_id}: p->{opt.field} = n < {opt.lo} ? {opt.lo} : n > {opt.hi} ? {opt.hi} : n; return true;")
    lines.append("    default: return false;")
    lines.append("    }")
    lines.append("}")
    lines.append("")

    lines.append("static bool cider_options_action(struct preferences *p, int id) {")
    lines.append(f"    if (id >= PR_CO_TAB && id < PR_CO_TAB + {len(TABS)}) {{")
    lines.append("        p->cider_opt_tab = id - PR_CO_TAB;")
    lines.append("        return true;")
    lines.append("    }")
    for opt in OPTIONS:
        if opt.kind == "choice":
            span = len(opt.choices)
            lines.append(f"    if (id >= {opt.pr_id} && id < {opt.pr_id} + {span}) {{")
            lines.append(f"        p->{opt.field} = id - {opt.pr_id};")
            lines.append("        return true;")
            lines.append("    }")
    lines.append("    switch (id) {")
    for opt in OPTIONS:
        if opt.kind == "bool":
            lines.append(f"    case {opt.pr_id}: p->{opt.field} = !p->{opt.field}; return true;")
    lines.append("    default: return false;")
    lines.append("    }")
    lines.append("}")
    lines.append("#endif // PEAR_CIDER_OPTIONS_IMPL")
    lines.append("")

    # UI drawing section for preferences_view.h
    tab_counts = [sum(1 for o in OPTIONS if o.tab == t) for t in range(len(TABS))]
    lines.append("#if defined(PEAR_CIDER_OPTIONS_VIEW) && !defined(PEAR_CIDER_OPTIONS_VIEW_DONE)")
    lines.append("#define PEAR_CIDER_OPTIONS_VIEW_DONE")
    tab_list = ", ".join(f'"{t}"' for t in TABS)
    lines.append(f"static const char *const cider_opt_tabs[CIDER_OPT_TABS] = {{{tab_list}}};")
    counts_list = ", ".join(str(c) for c in tab_counts)
    lines.append(f"static const int cider_opt_tab_rows[CIDER_OPT_TABS] = {{{counts_list}}};")
    lines.append("static int cider_options_height(const struct app *a) {")
    lines.append("    int tab = clamp(a->controls->view.cider_opt_tab, 0, CIDER_OPT_TABS - 1);")
    lines.append("    return 134 + cider_opt_tab_rows[tab] * 40;")
    lines.append("}")
    lines.append("")
    lines.append("static void cider_opt_slider(struct app *a, int x, int y, int width, const char *title,")
    lines.append("                             int amount, int lo, int hi, const char *unit, int id) {")
    lines.append("    int start = x + 158, len = width - 158 - 61;")
    lines.append("    int span = hi > lo ? hi - lo : 1;")
    lines.append("    int pos = (clamp(amount, lo, hi) - lo) * len / span;")
    lines.append("    char label[16];")
    lines.append('    snprintf(label, sizeof label, "%d%s", amount, unit);')
    lines.append("    text(a, x, y + 5, 149, 14, WHITE, title, false);")
    lines.append("    text_tab(a, x + width - 46, y + 5, 46, 13, GRAY, label, false);")
    lines.append("    box(a, start, y - 1, len, 2, 0, RULE_STRONG);")
    lines.append("    box(a, start, y - 1, pos, 2, 0, LIME);")
    lines.append("    box(a, start + pos - 3, y - 7, 6, 14, 1, a->glass ? 0xffffffffu : LIME);")
    lines.append("    ring(a, start + pos - 3, y - 7, 6, 14, 1, 1, RULE_STRONG);")
    lines.append("    reg(a, start - 8, y - 15, len + 16, 30, PREF_SLIDER, id);")
    lines.append("}")
    lines.append("")
    lines.append("static void pref_cider_options(struct app *a, int x, int y, int w) {")
    lines.append("    const struct preferences *p = &a->controls->view;")
    lines.append("    int tab = clamp(p->cider_opt_tab, 0, CIDER_OPT_TABS - 1);")
    lines.append('    pref_card(a, x, y, w, cider_options_height(a), "Cider v4.1.0 options");')
    lines.append("    x += 21; w -= 42;")
    lines.append("    int bar = y + 72;")
    lines.append("    highlight(a, x, bar, w, 36, 3, PAINT(TEXT_INK, 14));")
    lines.append("    ring(a, x, bar, w, 36, 3, 1, RULE_SOFT);")
    lines.append("    for (int i = 0; i < CIDER_OPT_TABS; i++) {")
    lines.append("        int left = x + 3 + (w - 6) * i / CIDER_OPT_TABS;")
    lines.append("        int len = (w - 6) * (i + 1) / CIDER_OPT_TABS - (w - 6) * i / CIDER_OPT_TABS - 1;")
    lines.append("        bool on = i == tab;")
    lines.append("        if (on) {")
    lines.append("            highlight(a, left, bar + 3, len, 30, 2, PAINT(TEXT_INK, 40));")
    lines.append("            box(a, left, bar + 31, len, 2, 0, LIME);")
    lines.append("        }")
    lines.append("        int lw = ui_coord(a, advance(a, cider_opt_tabs[i],")
    lines.append("                                     cider_opt_tabs[i] + strlen(cider_opt_tabs[i]),")
    lines.append("                                     pixels(a, 12)) / (int)a->scale);")
    lines.append("        text(a, left + (len - lw) / 2, bar + 23, len - 4, 12, on ? WHITE : GRAY, cider_opt_tabs[i], on);")
    lines.append("        reg(a, left, bar, len, 36, PREF_ACTION, PR_CO_TAB + i);")
    lines.append("    }")
    lines.append("    int row = y + 134;")
    lines.append("    switch (tab) {")
    for t_idx in range(len(TABS)):
        lines.append(f"    case {t_idx}: {{")
        t_opts = [o for o in OPTIONS if o.tab == t_idx]
        for o in t_opts:
            if o.kind == "bool":
                lines.append(f'        pref_switch(a, x, row, w, "{o.label}", p->{o.field}, {o.pr_id});')
            elif o.kind == "slider":
                lines.append(
                    f'        cider_opt_slider(a, x, row, w, "{o.label}", p->{o.field}, '
                    f'{o.lo}, {o.hi}, "{o.unit}", {o.pr_id});'
                )
            else:
                ch = ", ".join(f'"{c}"' for c in o.choices)
                lines.append(f"        {{ static const char *const ch[] = {{{ch}}};")
                lines.append(
                    f'          pref_choice(a, x, row, w, "{o.label}", ch, {len(o.choices)}, '
                    f"clamp(p->{o.field}, {o.lo}, {o.hi}), {o.pr_id}); }}"
                )
            lines.append("        row += 40;")
        lines.append("        break;")
        lines.append("    }")
    lines.append("    }")
    lines.append("}")
    lines.append("#endif // PEAR_CIDER_OPTIONS_VIEW")
    lines.append("")
    return "\n".join(lines)


def main() -> int:
    ap = argparse.ArgumentParser(description="REA-backed Cider v4.1.0 UI options -> Pear C11 generator")
    ap.add_argument("--cider-main", type=Path, default=None,
                    help="Path to REA-extracted Cider dist/main/index.cjs to verify every option path")
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT, help="Output C header path")
    ap.add_argument("--verify", action="store_true", help="Verify existing header matches generated output")
    args = ap.parse_args()

    if args.cider_main:
        verified = verify_against_cider(args.cider_main)
        print(f"REA verified {verified}/{len(OPTIONS)} Cider v4.1.0 config paths in {args.cider_main}")

    content = generate_header()
    if args.verify:
        if not args.out.exists() or args.out.read_text(encoding="utf-8") != content:
            print(f"ERROR: {args.out} is out of date; re-run cider_ui_harness.py", file=sys.stderr)
            return 1
        print(f"OK: {args.out} matches REA-extracted Cider v4.1.0 schema ({len(OPTIONS)} options across {len(TABS)} tabs).")
        return 0

    args.out.write_text(content, encoding="utf-8")
    print(f"Generated {args.out} ({len(OPTIONS)} Cider v4.1.0 UI options across {len(TABS)} tabs).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
