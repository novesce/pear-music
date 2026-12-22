// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <ft2build.h>
#include FT_FREETYPE_H

enum { TEXT_MAX_FACES = 16, TEXT_MAX_GLYPHS = 256 };

struct shaped_glyph {
    uint32_t gid;     // FreeType glyph index in `face`
    uint32_t cluster; // byte offset in the input UTF-8 slice
    int16_t x_off;    // device pixels (added to pen x)
    int16_t y_off;    // device pixels (added upward from baseline)
    int16_t x_adv;    // device pixels to advance pen x
    uint8_t face;     // index into text_engine faces (0 = primary)
    uint8_t flags;    // bit 0: RTL run, bit 1: missing glyph
};

struct shaped_run {
    struct shaped_glyph glyphs[TEXT_MAX_GLYPHS];
    int count;
    int width;   // total horizontal advance in device pixels
    bool has_rtl;
};

struct text_engine;

struct text_engine *text_open(const unsigned char *font_data, size_t font_len);
void text_close(struct text_engine *te);

// Shapes UTF-8 slice [s, s + len) at `pixel_size` device pixels.
// `bold` selects synthetic emboldening for layout adjustments (cached separately).
// `tabular` enables OpenType `tnum` (and `lnum`) for aligned indices and timers.
// Returns pointer valid until the next text_shape() call on this engine.
const struct shaped_run *text_shape(struct text_engine *te, const char *s, size_t len, int pixel_size,
                                    bool bold, bool tabular);

// Returns the FreeType face for `face_id` (0..TEXT_MAX_FACES-1), sized to `pixel_size`.
FT_Face text_face(struct text_engine *te, unsigned face_id, int pixel_size);

// Number of active Fontconfig-resolved fallback faces (excluding primary face 0).
int text_fallback_count(const struct text_engine *te);

// UTF-8 name of a loaded face family (for diagnostics).
const char *text_face_name(const struct text_engine *te, unsigned face_id);

// Returns true if the codepoint range belongs to a script that wraps without spaces
// (Thai, Lao, Khmer, Myanmar, CJK Han/Hiragana/Katakana/Bopomofo).
bool text_no_space_break(uint32_t cp);

// Bytes in the UTF-8 code point at s (>= 1 inside [s, end), 0 at end); stores it in out_cp.
size_t text_next_utf8(const char *s, const char *end, uint32_t *out_cp);

// Byte offset of the next extended grapheme cluster boundary after `at`, which must
// itself be a boundary (Unicode UAX #29, with Indic conjuncts and Thai SARA AM kept whole).
size_t text_cluster_next(const char *s, size_t len, size_t at);

// Line break opportunities, strongest last. Breaks fall before byte i.
enum text_break {
    TEXT_BREAK_NONE = 0,
    TEXT_BREAK_CLUSTER,  // between grapheme clusters: a last resort
    TEXT_BREAK_SYLLABLE, // inside a word, used before clusters (set by callers)
    TEXT_BREAK_WORD,     // dictionary word boundary (Thai), between CJK characters
    TEXT_BREAK_SPACE,    // after spaces, dashes and zero-width spaces
};
// Fills out[0..len] with the break before each byte (never inside a cluster, never
// before closing punctuation or small kana, never after a Thai leading vowel).
void text_breaks(struct text_engine *te, const char *s, size_t len, unsigned char *out);
// Whether Thai word boundaries come from libthai's dictionary on this system.
bool text_dictionary(const struct text_engine *);
// Where a row of [s, s + len) should end so its shaped width at `px` fits `width`,
// at the strongest break that fits. breaks is text_breaks() output for the slice.
// Always returns at least one cluster; trailing spaces are not counted as width.
size_t text_fit(struct text_engine *te, const char *s, size_t len, const unsigned char *breaks, int width,
                int px, bool bold);
// Longest prefix of [s, s + len) that ends on a cluster boundary and whose glyphs in
// `run` (shaped from the same bytes) span at most `width`; trailing spaces dropped.
// Measures logically, so it suits right-to-left text too.
size_t text_prefix_fit(const struct shaped_run *run, const char *s, size_t len, int width);
// Visual extent of the glyphs whose clusters fall in byte range [lo, hi): left edge
// from the run's start in *x, and their total advance as the return value.
int text_span(const struct shaped_run *run, size_t lo, size_t hi, int *x);

// Checks whether a UTF-8 slice contains combining marks / complex shaping needs
// (exposed for tests and diagnostics).
bool text_has_rtl(const char *s, size_t len);
