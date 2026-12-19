// SPDX-License-Identifier: GPL-3.0-only
#include "text.h"
#include <fontconfig/fontconfig.h>
#include <fribidi/fribidi.h>
#include <hb.h>
#include <hb-ft.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    SHAPE_CACHE_SLOTS = 512,
    MAX_RUN_CHARS = 256,
    MAX_BIDI_LEN = 256,
    MAX_SEGMENTS = 64,
};

struct font_slot {
    FT_Face ft;
    hb_font_t *hb;
    int size;
    char path[512];
    char family[96];
    int index;
    bool valid;
};

struct shape_entry {
    uint64_t hash;
    uint32_t len;
    int size;
    uint8_t flags; // bit 0: bold, bit 1: tabular
    uint32_t used;
    struct shaped_run run;
};

struct text_engine {
    FT_Library ft;
    FcConfig *fc;
    bool fc_ready;
    struct font_slot faces[TEXT_MAX_FACES];
    int face_count;
    uint8_t script_face[64]; // tiny memo: (script hash) -> face + 1 (0 unset)
    struct shape_entry cache[SHAPE_CACHE_SLOTS];
    uint32_t clock;
    struct shaped_run scratch;
};

static uint32_t decode_utf8(const char **p, const char *end) {
    const unsigned char *s = (const unsigned char *)*p;
    const unsigned char *lim = (const unsigned char *)end;
    if (s >= lim) return 0;
    uint32_t c = *s++;
    if (c < 0x80) {
        *p = (const char *)s;
        return c;
    }
    if ((c & 0xe0) == 0xc0 && s < lim && (s[0] & 0xc0) == 0x80) {
        c = ((c & 0x1f) << 6) | (s[0] & 0x3f);
        s += 1;
    } else if ((c & 0xf0) == 0xe0 && s + 1 < lim && (s[0] & 0xc0) == 0x80 && (s[1] & 0xc0) == 0x80) {
        c = ((c & 0x0f) << 12) | ((s[0] & 0x3f) << 6) | (s[1] & 0x3f);
        s += 2;
    } else if ((c & 0xf8) == 0xf0 && s + 2 < lim && (s[0] & 0xc0) == 0x80 && (s[1] & 0xc0) == 0x80 &&
               (s[2] & 0xc0) == 0x80) {
        c = ((c & 0x07) << 18) | ((s[0] & 0x3f) << 12) | ((s[1] & 0x3f) << 6) | (s[2] & 0x3f);
        s += 3;
    } else {
        c = 0xfffd;
    }
    *p = (const char *)s;
    return c;
}

size_t text_next_utf8(const char *s, const char *end, uint32_t *out_cp) {
    if (!s || s >= end) return 0;
    const char *p = s;
    uint32_t cp = decode_utf8(&p, end);
    if (out_cp) *out_cp = cp;
    return (size_t)(p - s);
}

static bool is_rtl_cp(uint32_t c) {
    return (c >= 0x0590 && c <= 0x08ff) || (c >= 0xfb1d && c <= 0xfdff) ||
           (c >= 0xfe70 && c <= 0xfefc) || c == 0x200f || c == 0x202b || c == 0x202e || c == 0x2067;
}

bool text_has_rtl(const char *s, size_t len) {
    if (!s || !len) return false;
    const char *p = s, *end = s + len;
    while (p < end) {
        unsigned char b = (unsigned char)*p;
        if (b < 0x80) {
            p++;
            continue;
        }
        uint32_t c = decode_utf8(&p, end);
        if (is_rtl_cp(c)) return true;
    }
    return false;
}

bool text_no_space_break(uint32_t cp) {
    if (cp >= 0x0e00 && cp <= 0x0e7f) return true; // Thai
    if (cp >= 0x0e80 && cp <= 0x0eff) return true; // Lao
    if (cp >= 0x1000 && cp <= 0x109f) return true; // Myanmar
    if (cp >= 0x1780 && cp <= 0x17ff) return true; // Khmer
    if (cp >= 0x2e80 && cp <= 0x303f) return true; // CJK radicals/punct
    if (cp >= 0x3040 && cp <= 0x30ff) return true; // Hiragana / Katakana
    if (cp >= 0x3100 && cp <= 0x312f) return true; // Bopomofo
    if (cp >= 0x3400 && cp <= 0x4dbf) return true; // CJK Ext A
    if (cp >= 0x4e00 && cp <= 0x9fff) return true; // CJK Unified Ideographs
    if (cp >= 0xf900 && cp <= 0xfaff) return true; // CJK Compatibility
    if (cp >= 0xff00 && cp <= 0xffef) return true; // Fullwidth forms
    if (cp >= 0x20000 && cp <= 0x2ffff) return true; // CJK Ext B+
    return false;
}

static bool is_combining_or_inherit(uint32_t cp, hb_script_t sc) {
    if (sc == HB_SCRIPT_INHERITED || sc == HB_SCRIPT_COMMON) return true;
    if (cp == 0x200c || cp == 0x200d) return true;
    return false;
}

static hb_script_t cp_script(uint32_t cp) {
    static hb_unicode_funcs_t *uf;
    if (!uf) uf = hb_unicode_funcs_get_default();
    return hb_unicode_script(uf, cp);
}

static void copy_cstr(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    if (!src) src = "";
    size_t n = strnlen(src, cap - 1);
    memcpy(dst, src, n);
    dst[n] = 0;
}

static void ensure_fc(struct text_engine *te) {
    if (te->fc_ready) return;
    te->fc_ready = true;
    if (FcInit()) te->fc = FcConfigGetCurrent();
}

static bool slot_ensure_size(struct font_slot *fs, int size) {
    if (!fs || !fs->valid || !fs->ft || size <= 0) return false;
    if (fs->size == size) return true;
    if (FT_Set_Pixel_Sizes(fs->ft, 0, (FT_UInt)size)) return false;
    fs->size = size;
    if (fs->hb) hb_ft_font_changed(fs->hb);
    return true;
}

static int find_loaded_path(const struct text_engine *te, const char *path, int index) {
    for (int i = 1; i < te->face_count; i++) {
        if (te->faces[i].valid && te->faces[i].index == index && !strcmp(te->faces[i].path, path))
            return i;
    }
    return -1;
}

static int load_fallback_file(struct text_engine *te, const char *path, int index, const char *family) {
    if (!path || !*path) return -1;
    int existing = find_loaded_path(te, path, index);
    if (existing >= 0) return existing;
    if (te->face_count >= TEXT_MAX_FACES) return -1;
    FT_Face ft = NULL;
    if (FT_New_Face(te->ft, path, index, &ft) || !ft) return -1;
    hb_font_t *hb = hb_ft_font_create_referenced(ft);
    if (!hb) {
        FT_Done_Face(ft);
        return -1;
    }
    hb_ft_font_set_load_flags(hb, FT_LOAD_DEFAULT | FT_LOAD_NO_HINTING);
    int id = te->face_count++;
    struct font_slot *fs = &te->faces[id];
    memset(fs, 0, sizeof *fs);
    fs->ft = ft;
    fs->hb = hb;
    fs->index = index;
    fs->valid = true;
    copy_cstr(fs->path, sizeof fs->path, path);
    copy_cstr(fs->family, sizeof fs->family, family && *family ? family : (ft->family_name ? ft->family_name : path));
    return id;
}

static int fc_try_family(struct text_engine *te, const char *family, uint32_t cp, const char *lang) {
    ensure_fc(te);
    if (!te->fc) return -1;
    FcPattern *pat = FcPatternCreate();
    if (!pat) return -1;
    if (family && *family) FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)family);
    if (lang && *lang) {
        FcLangSet *ls = FcLangSetCreate();
        if (ls) {
            FcLangSetAdd(ls, (const FcChar8 *)lang);
            FcPatternAddLangSet(pat, FC_LANG, ls);
            FcLangSetDestroy(ls);
        }
    }
    if (cp) {
        FcCharSet *cs = FcCharSetCreate();
        if (cs) {
            FcCharSetAddChar(cs, cp);
            FcPatternAddCharSet(pat, FC_CHARSET, cs);
            FcCharSetDestroy(cs);
        }
    }
    FcPatternAddBool(pat, FC_SCALABLE, FcTrue);
    FcConfigSubstitute(te->fc, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res = FcResultNoMatch;
    FcPattern *match = FcFontMatch(te->fc, pat, &res);
    FcPatternDestroy(pat);
    if (!match) return -1;
    int id = -1;
    FcChar8 *file = NULL, *fam = NULL;
    int idx = 0;
    FcBool scalable = FcFalse;
    FcCharSet *matched_cs = NULL;
    if (FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch && file) {
        FcPatternGetInteger(match, FC_INDEX, 0, &idx);
        FcPatternGetString(match, FC_FAMILY, 0, &fam);
        FcPatternGetBool(match, FC_SCALABLE, 0, &scalable);
        FcPatternGetCharSet(match, FC_CHARSET, 0, &matched_cs);
        bool covers = !cp || (matched_cs && FcCharSetHasChar(matched_cs, cp));
        bool fam_ok = !family || !*family || (fam && strcasestr((const char *)fam, family));
        if (scalable && covers && fam_ok) id = load_fallback_file(te, (const char *)file, idx, (const char *)fam);
    }
    FcPatternDestroy(match);
    return id;
}

static int resolve_script_face(struct text_engine *te, uint32_t cp, hb_script_t script) {
    // Prefer crisp scalable editorial sans faces over accidental bitmap/pixel matches.
    const char *const *prefs = NULL;
    const char *lang = NULL;
    static const char *const thai_prefs[] = {"Noto Sans Thai", "Noto Sans Thai Looped", "FreeSerif",
                                             "IBM Plex Sans Thai", "Noto Serif Thai", NULL};
    static const char *const jp_prefs[] = {"Noto Sans CJK JP", "Source Han Sans JP", "Noto Sans JP",
                                           "Hiragino Sans", "FreeSans", NULL};
    static const char *const kr_prefs[] = {"Noto Sans CJK KR", "Source Han Sans KR", "Noto Sans KR",
                                           "NanumGothic", "FreeSans", NULL};
    static const char *const ar_prefs[] = {"Noto Sans Arabic", "FreeSans", "DejaVu Sans", NULL};
    static const char *const he_prefs[] = {"Noto Sans Hebrew", "FreeSans", "DejaVu Sans", NULL};
    static const char *const dev_prefs[] = {"Noto Sans Devanagari", "FreeSans", "DejaVu Sans", NULL};
    static const char *const kh_prefs[] = {"Noto Sans Khmer", "FreeSans", NULL};
    static const char *const lo_prefs[] = {"Noto Sans Lao", "FreeSans", NULL};
    static const char *const my_prefs[] = {"Noto Sans Myanmar", "FreeSans", NULL};

    switch (script) {
    case HB_SCRIPT_THAI:
        prefs = thai_prefs;
        lang = "th";
        break;
    case HB_SCRIPT_HIRAGANA:
    case HB_SCRIPT_KATAKANA:
    case HB_SCRIPT_HAN:
    case HB_SCRIPT_BOPOMOFO:
        prefs = jp_prefs;
        lang = "ja";
        break;
    case HB_SCRIPT_HANGUL:
        prefs = kr_prefs;
        lang = "ko";
        break;
    case HB_SCRIPT_ARABIC:
        prefs = ar_prefs;
        lang = "ar";
        break;
    case HB_SCRIPT_HEBREW:
        prefs = he_prefs;
        lang = "he";
        break;
    case HB_SCRIPT_DEVANAGARI:
        prefs = dev_prefs;
        lang = "hi";
        break;
    case HB_SCRIPT_KHMER:
        prefs = kh_prefs;
        lang = "km";
        break;
    case HB_SCRIPT_LAO:
        prefs = lo_prefs;
        lang = "lo";
        break;
    case HB_SCRIPT_MYANMAR:
        prefs = my_prefs;
        lang = "my";
        break;
    default:
        break;
    }

    if (prefs) {
        for (int i = 0; prefs[i]; i++) {
            int id = fc_try_family(te, prefs[i], cp, lang);
            if (id >= 0) return id;
        }
    }
    return fc_try_family(te, NULL, cp, lang);
}

static unsigned face_for_codepoint(struct text_engine *te, uint32_t cp, hb_script_t script) {
    if (cp < 0x80) return 0;

    // For Thai, prefer a dedicated Thai vector face (Noto Sans Thai / FreeSerif) when
    // available so tone-mark stacking uses full Thai OpenType metrics consistently.
    if (script == HB_SCRIPT_THAI) {
        uint8_t memo = te->script_face[1];
        if (memo == 0xff) {
            // already resolved to primary
            if (FT_Get_Char_Index(te->faces[0].ft, cp)) return 0;
        } else if (memo > 0 && memo <= te->face_count) {
            if (FT_Get_Char_Index(te->faces[memo - 1].ft, cp)) return (unsigned)(memo - 1);
        } else {
            int id = resolve_script_face(te, cp, HB_SCRIPT_THAI);
            if (id > 0) {
                te->script_face[1] = (uint8_t)(id + 1);
                return (unsigned)id;
            }
            te->script_face[1] = 0xff;
        }
    }

    if (FT_Get_Char_Index(te->faces[0].ft, cp)) return 0;

    // Check already-loaded fallbacks first before touching Fontconfig.
    for (int i = 1; i < te->face_count; i++) {
        if (te->faces[i].valid && FT_Get_Char_Index(te->faces[i].ft, cp)) return (unsigned)i;
    }

    int id = resolve_script_face(te, cp, script);
    if (id >= 0) return (unsigned)id;
    return 0;
}

static uint64_t hash_key(const char *s, size_t len, int size, uint8_t flags) {
    uint64_t h = 1469598103934665603ull;
    h = (h ^ (uint64_t)size) * 1099511628211ull;
    h = (h ^ (uint64_t)flags) * 1099511628211ull;
    h = (h ^ (uint64_t)len) * 1099511628211ull;
    for (size_t i = 0; i < len; i++)
        h = (h ^ (unsigned char)s[i]) * 1099511628211ull;
    return h ? h : 1;
}

static int encode_utf8(uint32_t cp, char out[4]) {
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xc0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3f));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xe0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
        out[2] = (char)(0x80 | (cp & 0x3f));
        return 3;
    }
    out[0] = (char)(0xf0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
    out[3] = (char)(0x80 | (cp & 0x3f));
    return 4;
}

static void shape_segment(struct text_engine *te, struct shaped_run *out, const char *utf8, size_t len,
                          const uint32_t *clusters, unsigned nchars, unsigned face_id, hb_script_t script,
                          bool rtl, int pixel_size, bool tabular) {
    if (out->count >= TEXT_MAX_GLYPHS || !len || face_id >= (unsigned)te->face_count) return;
    struct font_slot *fs = &te->faces[face_id];
    if (!slot_ensure_size(fs, pixel_size)) return;

    hb_buffer_t *buf = hb_buffer_create();
    if (!buf) return;
    hb_buffer_set_direction(buf, rtl ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
    if (script != HB_SCRIPT_INVALID && script != HB_SCRIPT_COMMON && script != HB_SCRIPT_INHERITED)
        hb_buffer_set_script(buf, script);
    if (script == HB_SCRIPT_THAI) hb_buffer_set_language(buf, hb_language_from_string("th", 2));
    else if (script == HB_SCRIPT_ARABIC) hb_buffer_set_language(buf, hb_language_from_string("ar", 2));
    else if (script == HB_SCRIPT_HEBREW) hb_buffer_set_language(buf, hb_language_from_string("he", 2));
    else if (script == HB_SCRIPT_HANGUL) hb_buffer_set_language(buf, hb_language_from_string("ko", 2));
    else if (script == HB_SCRIPT_HIRAGANA || script == HB_SCRIPT_KATAKANA || script == HB_SCRIPT_HAN)
        hb_buffer_set_language(buf, hb_language_from_string("ja", 2));

    hb_buffer_add_utf8(buf, utf8, (int)len, 0, (int)len);
    hb_buffer_guess_segment_properties(buf);
    if (rtl) hb_buffer_set_direction(buf, HB_DIRECTION_RTL);
    if (script != HB_SCRIPT_INVALID && script != HB_SCRIPT_COMMON && script != HB_SCRIPT_INHERITED)
        hb_buffer_set_script(buf, script);

    hb_feature_t feats[2];
    unsigned nfeats = 0;
    if (tabular) {
        feats[nfeats++] = (hb_feature_t){HB_TAG('t', 'n', 'u', 'm'), 1, 0, (unsigned)-1};
        feats[nfeats++] = (hb_feature_t){HB_TAG('l', 'n', 'u', 'm'), 1, 0, (unsigned)-1};
    }

    hb_shape(fs->hb, buf, nfeats ? feats : NULL, nfeats);

    unsigned count = 0;
    hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buf, &count);
    hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(buf, &count);

    // Map HarfBuzz byte cluster within `utf8` back to original byte offset via `clusters`.
    unsigned byte_starts[MAX_BIDI_LEN];
    unsigned bi = 0;
    for (unsigned k = 0; k < nchars && k < MAX_BIDI_LEN; k++) {
        byte_starts[k] = bi;
        unsigned char c = (unsigned char)utf8[bi];
        bi += c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : 4;
        if (bi > len) bi = (unsigned)len;
    }

    for (unsigned i = 0; i < count && out->count < TEXT_MAX_GLYPHS; i++) {
        uint32_t hb_c = info[i].cluster;
        uint32_t orig_cluster = hb_c;
        if (clusters && nchars) {
            unsigned ci = 0;
            while (ci + 1 < nchars && ci + 1 < MAX_BIDI_LEN && byte_starts[ci + 1] <= hb_c) ci++;
            orig_cluster = clusters[ci];
        }
        int x_adv = (pos[i].x_advance + 32) / 64;
        int x_off = (pos[i].x_offset + 32) / 64;
        int y_off = (pos[i].y_offset + 32) / 64;
        struct shaped_glyph *g = &out->glyphs[out->count++];
        g->gid = info[i].codepoint;
        g->cluster = orig_cluster;
        g->x_off = (int16_t)x_off;
        g->y_off = (int16_t)y_off;
        g->x_adv = (int16_t)x_adv;
        g->face = (uint8_t)face_id;
        g->flags = (uint8_t)((rtl ? 1 : 0) | (info[i].codepoint == 0 ? 2 : 0));
        out->width += x_adv;
    }
    hb_buffer_destroy(buf);
}

static void shape_ordered(struct text_engine *te, struct shaped_run *out, const uint32_t *cps,
                          const uint32_t *clusters, const uint8_t *levels, int n, int pixel_size,
                          bool tabular) {
    // Split into maximal runs sharing (face_id, effective script, direction).
    int i = 0;
    while (i < n && out->count < TEXT_MAX_GLYPHS) {
        if (cps[i] < 32) {
            i++;
            continue;
        }
        bool rtl = (levels[i] & 1) != 0;
        hb_script_t sc = cp_script(cps[i]);
        unsigned face = face_for_codepoint(te, cps[i], sc);
        if (is_combining_or_inherit(cps[i], sc)) sc = HB_SCRIPT_COMMON;

        char buf[MAX_BIDI_LEN * 4];
        uint32_t run_clusters[MAX_BIDI_LEN];
        size_t blen = 0;
        unsigned rn = 0;
        int j = i;
        while (j < n && rn < MAX_BIDI_LEN && blen + 4 <= sizeof buf) {
            uint32_t c = cps[j];
            if (c < 32) break;
            bool c_rtl = (levels[j] & 1) != 0;
            if (c_rtl != rtl) break;
            hb_script_t c_sc = cp_script(c);
            bool inh = is_combining_or_inherit(c, c_sc);
            unsigned c_face = (inh && j > i && FT_Get_Char_Index(te->faces[face].ft, c))
                                  ? face
                                  : face_for_codepoint(te, c, inh ? sc : c_sc);
            if (c_face != face) break;
            if (!inh && sc == HB_SCRIPT_COMMON) sc = c_sc;
            else if (!inh && c_sc != sc) break;
            run_clusters[rn++] = clusters[j];
            blen += (size_t)encode_utf8(c, buf + blen);
            j++;
        }
        if (rn) shape_segment(te, out, buf, blen, run_clusters, rn, face, sc, rtl, pixel_size, tabular);
        i = j > i ? j : i + 1;
    }
}

static void shape_compute(struct text_engine *te, struct shaped_run *out, const char *s, size_t len,
                          int pixel_size, bool tabular) {
    memset(out, 0, sizeof *out);
    if (!s || !len || pixel_size <= 0) return;

    uint32_t cps[MAX_BIDI_LEN];
    uint32_t clusters[MAX_BIDI_LEN];
    int n = 0;
    const char *p = s, *end = s + len;
    while (p < end && n < MAX_BIDI_LEN) {
        uint32_t byte_off = (uint32_t)(p - s);
        uint32_t c = decode_utf8(&p, end);
        if (c < 32) continue;
        cps[n] = c;
        clusters[n] = byte_off;
        n++;
    }
    if (!n) return;

    bool rtl = text_has_rtl(s, len);
    out->has_rtl = rtl;
    uint8_t levels[MAX_BIDI_LEN];
    memset(levels, 0, (size_t)n);

    if (!rtl) {
        shape_ordered(te, out, cps, clusters, levels, n, pixel_size, tabular);
        return;
    }

    // Use FriBidi to compute embedding levels and visually reorder mixed LTR/RTL lines.
    FriBidiChar fchars[MAX_BIDI_LEN];
    FriBidiCharType types[MAX_BIDI_LEN];
    FriBidiBracketType btypes[MAX_BIDI_LEN];
    FriBidiLevel flevels[MAX_BIDI_LEN];
    FriBidiStrIndex v2l[MAX_BIDI_LEN];
    for (int i = 0; i < n; i++) {
        fchars[i] = (FriBidiChar)cps[i];
        v2l[i] = i;
    }
    FriBidiParType base = FRIBIDI_PAR_ON;
    fribidi_get_bidi_types(fchars, n, types);
    fribidi_get_bracket_types(fchars, n, types, btypes);
    if (!fribidi_get_par_embedding_levels_ex(types, btypes, n, &base, flevels) ||
        !fribidi_reorder_line(FRIBIDI_FLAGS_DEFAULT | FRIBIDI_FLAGS_ARABIC, types, n, 0, base, flevels,
                              NULL, v2l)) {
        shape_ordered(te, out, cps, clusters, levels, n, pixel_size, tabular);
        return;
    }

    uint32_t vcps[MAX_BIDI_LEN];
    uint32_t vclusters[MAX_BIDI_LEN];
    for (int i = 0; i < n; i++) {
        int li = v2l[i];
        if (li < 0 || li >= n) li = i;
        vcps[i] = cps[li];
        vclusters[i] = clusters[li];
        levels[i] = (uint8_t)flevels[li];
    }
    // Wait: HarfBuzz with HB_DIRECTION_RTL expects logical order for an RTL run and
    // reverses it itself after shaping Arabic joining forms! So reorder each contiguous
    // RTL visual run back into logical order before passing to shape_segment().
    int i = 0;
    while (i < n && out->count < TEXT_MAX_GLYPHS) {
        bool is_r = (levels[i] & 1) != 0;
        int j = i + 1;
        while (j < n && ((levels[j] & 1) != 0) == is_r) j++;
        if (is_r) {
            for (int a = i, b = j - 1; a < b; a++, b--) {
                uint32_t tc = vcps[a]; vcps[a] = vcps[b]; vcps[b] = tc;
                uint32_t tcl = vclusters[a]; vclusters[a] = vclusters[b]; vclusters[b] = tcl;
                uint8_t tl = levels[a]; levels[a] = levels[b]; levels[b] = tl;
            }
        }
        i = j;
    }
    shape_ordered(te, out, vcps, vclusters, levels, n, pixel_size, tabular);
}

const struct shaped_run *text_shape(struct text_engine *te, const char *s, size_t len, int pixel_size,
                                    bool bold, bool tabular) {
    if (!te || !s || !len || pixel_size <= 0) {
        static const struct shaped_run empty = {0};
        return &empty;
    }
    // For very long strings (e.g. > 256 bytes), shape directly into scratch (no cache thrash).
    if (len > MAX_RUN_CHARS * 2) {
        shape_compute(te, &te->scratch, s, len, pixel_size, tabular);
        return &te->scratch;
    }
    uint8_t flags = (uint8_t)((bold ? 1 : 0) | (tabular ? 2 : 0));
    uint64_t h = hash_key(s, len, pixel_size, flags);
    unsigned idx = (unsigned)((h * 0x9e3779b97f4a7c15ull) >> 55) & (SHAPE_CACHE_SLOTS - 1);
    struct shape_entry *victim = &te->cache[idx];
    for (int probe = 0; probe < 8; probe++) {
        struct shape_entry *e = &te->cache[(idx + (unsigned)probe) & (SHAPE_CACHE_SLOTS - 1)];
        if (!e->hash) {
            victim = e;
            break;
        }
        if (e->hash == h && e->len == (uint32_t)len && e->size == pixel_size && e->flags == flags) {
            e->used = ++te->clock;
            return &e->run;
        }
        if (e->used < victim->used) victim = e;
    }
    shape_compute(te, &victim->run, s, len, pixel_size, tabular);
    victim->hash = h;
    victim->len = (uint32_t)len;
    victim->size = pixel_size;
    victim->flags = flags;
    victim->used = ++te->clock;
    return &victim->run;
}

FT_Face text_face(struct text_engine *te, unsigned face_id, int pixel_size) {
    if (!te || face_id >= (unsigned)te->face_count) return NULL;
    struct font_slot *fs = &te->faces[face_id];
    if (!slot_ensure_size(fs, pixel_size)) return NULL;
    return fs->ft;
}

int text_fallback_count(const struct text_engine *te) {
    return te && te->face_count > 1 ? te->face_count - 1 : 0;
}

const char *text_face_name(const struct text_engine *te, unsigned face_id) {
    if (!te || face_id >= (unsigned)te->face_count) return "";
    return te->faces[face_id].family;
}

struct text_engine *text_open(const unsigned char *font_data, size_t font_len) {
    struct text_engine *te = calloc(1, sizeof *te);
    if (!te) return NULL;
    if (FT_Init_FreeType(&te->ft)) {
        free(te);
        return NULL;
    }
    FT_Face primary = NULL;
    if (FT_New_Memory_Face(te->ft, font_data, (FT_Long)font_len, 0, &primary) || !primary) {
        FT_Done_FreeType(te->ft);
        free(te);
        return NULL;
    }
    hb_font_t *hb = hb_ft_font_create_referenced(primary);
    if (!hb) {
        FT_Done_Face(primary);
        FT_Done_FreeType(te->ft);
        free(te);
        return NULL;
    }
    hb_ft_font_set_load_flags(hb, FT_LOAD_DEFAULT | FT_LOAD_NO_HINTING);
    te->faces[0].ft = primary;
    te->faces[0].hb = hb;
    te->faces[0].valid = true;
    copy_cstr(te->faces[0].family, sizeof te->faces[0].family,
              primary->family_name ? primary->family_name : "Google Sans");
    te->face_count = 1;
    return te;
}

void text_close(struct text_engine *te) {
    if (!te) return;
    for (int i = 0; i < te->face_count; i++) {
        if (te->faces[i].hb) hb_font_destroy(te->faces[i].hb);
        if (te->faces[i].ft) FT_Done_Face(te->faces[i].ft);
    }
    if (te->ft) FT_Done_FreeType(te->ft);
    free(te);
}
