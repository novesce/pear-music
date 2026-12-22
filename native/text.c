// SPDX-License-Identifier: GPL-3.0-only
#include "text.h"
#include <fontconfig/fontconfig.h>
#include <fribidi/fribidi.h>
#include <hb.h>
#include <hb-ft.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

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
    void *thai_lib, *thai;
    void (*thai_close)(void *);
    int (*find_breaks)(void *, const wchar_t *, int *, size_t);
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

// ---- Grapheme clusters (UAX #29) ----

enum gcb { GCB_OTHER, GCB_CONTROL, GCB_EXTEND, GCB_ZWJ, GCB_SPACING, GCB_PREPEND, GCB_RI, GCB_L, GCB_V, GCB_T,
           GCB_LV, GCB_LVT, GCB_PICTO };

static hb_unicode_general_category_t cp_category(uint32_t cp) {
    static hb_unicode_funcs_t *uf;
    if (!uf) uf = hb_unicode_funcs_get_default();
    return hb_unicode_general_category(uf, cp);
}

static bool is_pictographic(uint32_t c) {
    return (c >= 0x1f000 && c <= 0x1faff) || (c >= 0x2600 && c <= 0x27bf) || (c >= 0x2300 && c <= 0x23ff) ||
           (c >= 0x2b00 && c <= 0x2bff) || c == 0x00a9 || c == 0x00ae || c == 0x203c || c == 0x2049 ||
           c == 0x2122 || c == 0x2139;
}

static enum gcb gcb_of(uint32_t c) {
    if (c < 0x20 || (c >= 0x7f && c < 0xa0)) return GCB_CONTROL;
    if (c < 0x300) return c == 0x00a9 || c == 0x00ae ? GCB_PICTO : GCB_OTHER;
    if (c == 0x200d) return GCB_ZWJ;
    if (c == 0x200c || (c >= 0x1f3fb && c <= 0x1f3ff) || (c >= 0xe0020 && c <= 0xe007f) || c == 0xff9e ||
        c == 0xff9f)
        return GCB_EXTEND;
    // Thai and Lao SARA AM are letters by category but spacing marks for clusters.
    if (c == 0x0e33 || c == 0x0eb3) return GCB_SPACING;
    if ((c >= 0x0600 && c <= 0x0605) || c == 0x06dd || c == 0x070f || c == 0x0890 || c == 0x0891 ||
        c == 0x08e2 || c == 0x0d4e || c == 0x110bd || c == 0x110cd)
        return GCB_PREPEND;
    if ((c >= 0x1100 && c <= 0x115f) || (c >= 0xa960 && c <= 0xa97c)) return GCB_L;
    if ((c >= 0x1160 && c <= 0x11a7) || (c >= 0xd7b0 && c <= 0xd7c6)) return GCB_V;
    if ((c >= 0x11a8 && c <= 0x11ff) || (c >= 0xd7cb && c <= 0xd7fb)) return GCB_T;
    if (c >= 0xac00 && c <= 0xd7a3) return (c - 0xac00) % 28 ? GCB_LVT : GCB_LV;
    if (c >= 0x1f1e6 && c <= 0x1f1ff) return GCB_RI;
    if (is_pictographic(c)) return GCB_PICTO;
    switch (cp_category(c)) {
    case HB_UNICODE_GENERAL_CATEGORY_NON_SPACING_MARK:
    case HB_UNICODE_GENERAL_CATEGORY_ENCLOSING_MARK:
        return GCB_EXTEND;
    case HB_UNICODE_GENERAL_CATEGORY_SPACING_MARK:
        return GCB_SPACING;
    case HB_UNICODE_GENERAL_CATEGORY_FORMAT:
    case HB_UNICODE_GENERAL_CATEGORY_LINE_SEPARATOR:
    case HB_UNICODE_GENERAL_CATEGORY_PARAGRAPH_SEPARATOR:
    case HB_UNICODE_GENERAL_CATEGORY_CONTROL:
        return GCB_CONTROL;
    default:
        return GCB_OTHER;
    }
}

// Viramas and stackers that join the next consonant into one cluster, so a conjunct
// (Devanagari क्ष, Khmer subscripts) never splits.
static bool is_linker(uint32_t c) {
    switch (c) {
    case 0x094d: case 0x09cd: case 0x0a4d: case 0x0acd: case 0x0b4d: case 0x0bcd:
    case 0x0c4d: case 0x0ccd: case 0x0d4d: case 0x0dca: case 0x1039: case 0x17d2:
        return true;
    default:
        return false;
    }
}

size_t text_cluster_next(const char *s, size_t len, size_t at) {
    if (!s || at >= len) return len;
    const char *p = s + at, *end = s + len;
    uint32_t c = decode_utf8(&p, end);
    enum gcb prev = gcb_of(c);
    bool linker = false, picto = prev == GCB_PICTO, picto_zwj = false;
    int ri = prev == GCB_RI;
    hb_script_t base_script = cp_script(c);
    if (c == '\r' && p < end && *p == '\n') return (size_t)(p - s) + 1;
    if (prev == GCB_CONTROL) return (size_t)(p - s);
    while (p < end) {
        const char *q = p;
        uint32_t d = decode_utf8(&q, end);
        enum gcb next = gcb_of(d);
        bool join;
        if (next == GCB_CONTROL)
            join = false;
        else if (prev == GCB_PREPEND)
            join = true;
        else if (next == GCB_EXTEND || next == GCB_ZWJ || next == GCB_SPACING)
            join = true;
        else if (prev == GCB_L)
            join = next == GCB_L || next == GCB_V || next == GCB_LV || next == GCB_LVT;
        else if (prev == GCB_LV || prev == GCB_V)
            join = next == GCB_V || next == GCB_T;
        else if (prev == GCB_LVT || prev == GCB_T)
            join = next == GCB_T;
        else if (next == GCB_RI)
            join = ri % 2 == 1;
        else if (next == GCB_PICTO)
            join = picto_zwj;
        else
            join = linker && cp_script(d) == base_script &&
                   cp_category(d) == HB_UNICODE_GENERAL_CATEGORY_OTHER_LETTER;
        if (!join) break;
        if (is_linker(d))
            linker = true;
        else if (next != GCB_EXTEND && next != GCB_ZWJ)
            linker = false;
        picto_zwj = picto && next == GCB_ZWJ;
        if (next == GCB_PICTO) picto = true;
        else if (next != GCB_EXTEND && next != GCB_ZWJ) picto = false;
        if (next == GCB_RI) ri++;
        // Hangul state follows the jamo; a mark keeps the previous state.
        if (next != GCB_EXTEND && next != GCB_ZWJ && next != GCB_SPACING) prev = next;
        else if (prev == GCB_PREPEND) prev = GCB_OTHER;
        p = q;
    }
    return (size_t)(p - s);
}

// ---- Line breaks ----

static bool is_space(uint32_t c) {
    return c == ' ' || c == '\t' || c == 0x3000 || c == 0x1680 || (c >= 0x2000 && c <= 0x2006) ||
           (c >= 0x2008 && c <= 0x200a) || c == 0x205f;
}
// No break around: no-break spaces, word joiners, non-breaking hyphen.
static bool is_glue(uint32_t c) {
    return c == 0x00a0 || c == 0x202f || c == 0x2007 || c == 0x2060 || c == 0xfeff || c == 0x2011;
}
// Never starts a line: closing punctuation, small kana, iteration and repetition marks.
static bool no_start(uint32_t c) {
    if (c < 0x80) return strchr(")]},.!?:;%'\"", (int)c) && c;
    switch (c) {
    case 0x2019: case 0x201d: case 0x2026: case 0x2025: case 0x00bb: case 0x203a:
    case 0x3001: case 0x3002: case 0xff0c: case 0xff0e: case 0xff1a: case 0xff1b: case 0xff1f: case 0xff01:
    case 0xff09: case 0xff3d: case 0xff5d: case 0x300d: case 0x300f: case 0x3011: case 0x3015: case 0x3009:
    case 0x300b: case 0x3019: case 0x3017: case 0x30fb: case 0x30fc: case 0x3005: case 0x309d: case 0x309e:
    case 0x30fd: case 0x30fe: case 0x301c: case 0xff5e:
    case 0x0e46: case 0x0e2f: case 0x0ec6: case 0x17d4: case 0x17d5: case 0x104a: case 0x104b:
    case 0x060c: case 0x061b: case 0x061f: case 0x06d4: case 0x0964: case 0x0965:
        return true;
    }
    // Small hiragana and katakana.
    static const char small[] = "ぁぃぅぇぉっゃゅょゎゕゖァィゥェォッャュョヮヵヶㇰㇱㇲㇳㇴㇵㇶㇷㇸㇹㇺㇻㇼㇽㇾㇿ";
    char u[4];
    int n = c < 0x800 ? 0 : c < 0x10000 ? 3 : 0;
    if (n == 3) {
        u[0] = (char)(0xe0 | (c >> 12));
        u[1] = (char)(0x80 | ((c >> 6) & 0x3f));
        u[2] = (char)(0x80 | (c & 0x3f));
        for (const char *k = small; *k; k += 3)
            if (!memcmp(k, u, 3)) return true;
    }
    return false;
}
// Never ends a line: opening punctuation.
static bool no_end(uint32_t c) {
    if (c < 0x80) return strchr("([{'\"", (int)c) && c;
    switch (c) {
    case 0x2018: case 0x201c: case 0x00ab: case 0x2039: case 0x300c: case 0x300e: case 0x3010: case 0x3014:
    case 0x3008: case 0x300a: case 0x3018: case 0x3016: case 0xff08: case 0xff3b: case 0xff5b:
        return true;
    }
    return false;
}
// Thai and Lao vowels written before the consonant they follow in speech.
static bool leading_vowel(uint32_t c) { return (c >= 0x0e40 && c <= 0x0e44) || (c >= 0x0ec0 && c <= 0x0ec4); }
static bool is_thai(uint32_t c) { return c >= 0x0e01 && c <= 0x0e5b; }
// Scripts written without spaces whose characters break freely (CJK ideographs, kana).
static bool ideographic(uint32_t c) {
    return text_no_space_break(c) && !(c >= 0x0e00 && c <= 0x109f) && !(c >= 0x1780 && c <= 0x17ff);
}
static bool dash_after(uint32_t c) { return c == '-' || c == 0x2010 || c == 0x2012 || c == 0x2013 || c == 0x2014 || c == 0x00ad; }

// Desktop installations often have the runtime dictionary without the
// headers. Load it once before painting, including in prebuilt packages.
static void open_dictionary(struct text_engine *te) {
    te->thai_lib = dlopen("libthai.so.0", RTLD_LOCAL | RTLD_NOW);
    if (!te->thai_lib) return;
    void *(*create)(const char *) = dlsym(te->thai_lib, "th_brk_new");
    te->thai_close = dlsym(te->thai_lib, "th_brk_delete");
    te->find_breaks = dlsym(te->thai_lib, "th_brk_wc_find_breaks");
    if (create && te->thai_close && te->find_breaks) te->thai = create(NULL);
}
bool text_dictionary(const struct text_engine *te) { return te && te->thai; }

// Marks dictionary word starts inside each run of Thai letters as TEXT_BREAK_WORD.
static void thai_words(struct text_engine *te, const char *s, size_t len, unsigned char *out) {
    if (!text_dictionary(te)) return;
    enum { RUN = 512 };
    wchar_t run[RUN + 1];
    uint32_t at[RUN + 1];
    int pos[RUN];
    const char *p = s, *end = s + len;
    while (p < end) {
        int n = 0;
        while (p < end) {
            const char *q = p;
            uint32_t c = decode_utf8(&q, end);
            if (!is_thai(c) || n == RUN) break;
            at[n] = (uint32_t)(p - s);
            run[n++] = (wchar_t)c;
            p = q;
        }
        if (n > 1) {
            run[n] = 0;
            int found = te->find_breaks(te->thai, run, pos, RUN);
            for (int i = 0; i < found; i++)
                if (pos[i] > 0 && pos[i] < n && out[at[pos[i]]] == TEXT_BREAK_CLUSTER) out[at[pos[i]]] = TEXT_BREAK_WORD;
        }
        if (!n) decode_utf8(&p, end);
    }
}

void text_breaks(struct text_engine *te, const char *s, size_t len, unsigned char *out) {
    if (!out) return;
    memset(out, TEXT_BREAK_NONE, len + 1);
    if (!s || !len) return;
    // Class each cluster boundary by the code points on either side of it.
    uint32_t earlier = 0, last = 0; // last code points of the two clusters before
    size_t at = 0;
    while (at < len) {
        size_t next = text_cluster_next(s, len, at);
        const char *p = s + at;
        uint32_t first = decode_utf8(&p, s + len), tail = first;
        while (p < s + next) tail = decode_utf8(&p, s + len);
        if (at) {
            unsigned char b = TEXT_BREAK_CLUSTER;
            if (is_space(first) || is_glue(last) || is_glue(first) || no_start(first) || no_end(last) ||
                leading_vowel(last))
                b = TEXT_BREAK_NONE;
            else if (is_space(last) || last == 0x200b || (dash_after(last) && earlier && !is_space(earlier)))
                b = TEXT_BREAK_SPACE;
            else if (ideographic(last) || ideographic(first))
                b = TEXT_BREAK_WORD;
            out[at] = b;
        }
        earlier = last;
        last = tail;
        at = next;
    }
    thai_words(te, s, len, out);
}

static void shape_compute(struct text_engine *te, struct shaped_run *out, const char *s, size_t len,
                          int pixel_size, bool tabular);
// Probes shape into scratch so trial prefixes don't evict rows the screen draws.
static int prefix_width(struct text_engine *te, const char *s, size_t n, int px) {
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    if (!n) return 0;
    shape_compute(te, &te->scratch, s, n, px, false);
    return te->scratch.width;
}

size_t text_fit(struct text_engine *te, const char *s, size_t len, const unsigned char *breaks, int width,
                int px, bool bold) {
    if (!s || !len) return 0;
    (void)bold; // emboldening changes the raster, not advances
    if (prefix_width(te, s, len, px) <= width) return len;
    enum { MAX = 1024 };
    size_t cand[MAX];
    for (int cls = TEXT_BREAK_SPACE; cls >= TEXT_BREAK_CLUSTER; cls--) {
        int n = 0;
        for (size_t i = 1; i < len && n < MAX; i++)
            if (breaks[i] >= cls) cand[n++] = i;
        // Widths grow with the prefix, so find the last candidate that fits.
        int lo = 0, hi = n - 1, best = -1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            if (prefix_width(te, s, cand[mid], px) <= width) {
                best = mid;
                lo = mid + 1;
            } else {
                hi = mid - 1;
            }
        }
        if (best >= 0) return cand[best];
    }
    // Not even one cluster fits: take it anyway so the row makes progress.
    return text_cluster_next(s, len, 0);
}

size_t text_prefix_fit(const struct shaped_run *run, const char *s, size_t len, int width) {
    if (!run || !s || !len) return 0;
    enum { MAX = 2048 };
    int at[MAX + 1];
    if (len > MAX) len = MAX;
    memset(at, 0, (len + 1) * sizeof *at);
    for (int i = 0; i < run->count; i++)
        if (run->glyphs[i].cluster < len) at[run->glyphs[i].cluster] += run->glyphs[i].x_adv;
    size_t best = 0, pos = 0;
    int used = 0;
    while (pos < len) {
        size_t next = text_cluster_next(s, len, pos);
        for (size_t i = pos; i < next; i++) used += at[i];
        if (used > width) break;
        const char *p = s + pos;
        uint32_t c = decode_utf8(&p, s + len);
        pos = next;
        // A cut never strands a Thai leading vowel or keeps trailing spaces.
        if (!leading_vowel(c) && !is_space(c)) best = pos;
    }
    return best;
}

int text_span(const struct shaped_run *run, size_t lo, size_t hi, int *x) {
    int pen = 0, left = -1, wide = 0;
    if (run)
        for (int i = 0; i < run->count; i++) {
            const struct shaped_glyph *g = &run->glyphs[i];
            if (g->cluster >= lo && g->cluster < hi) {
                if (left < 0) left = pen;
                wide += g->x_adv;
            }
            pen += g->x_adv;
        }
    if (x) *x = left < 0 ? 0 : left;
    return wide;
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
        !fribidi_reorder_line((FRIBIDI_FLAGS_DEFAULT | FRIBIDI_FLAGS_ARABIC) & ~FRIBIDI_FLAG_REORDER_NSM, types,
                              n, 0, base, flevels, NULL, v2l)) {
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
    // HarfBuzz expects an RTL run in logical order and reverses it itself, so each
    // contiguous RTL visual run goes back into logical order here. FriBidi must not move
    // marks after their bases (REORDER_NSM) above: undoing the reversal would then put
    // harakat and niqqud before the letter they belong to.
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
    open_dictionary(te);
    return te;
}

void text_close(struct text_engine *te) {
    if (!te) return;
    for (int i = 0; i < te->face_count; i++) {
        if (te->faces[i].hb) hb_font_destroy(te->faces[i].hb);
        if (te->faces[i].ft) FT_Done_Face(te->faces[i].ft);
    }
    if (te->thai) te->thai_close(te->thai);
    if (te->thai_lib) dlclose(te->thai_lib);
    if (te->ft) FT_Done_FreeType(te->ft);
    free(te);
}
