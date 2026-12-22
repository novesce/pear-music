// SPDX-License-Identifier: GPL-3.0-only
#include "text.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

extern const unsigned char pear_font[], pear_font_end[];

static void check_script(struct text_engine *te, const char *label, const char *sample, int px) {
    const struct shaped_run *r = text_shape(te, sample, strlen(sample), px, false, false);
    assert(r && r->count > 0 && r->width > 0);
    int missing = 0;
    for (int i = 0; i < r->count; i++) {
        if (r->glyphs[i].gid == 0) missing++;
    }
    printf("  %-14s glyphs=%2d width=%3d missing=%d rtl=%d face0=%s\n", label, r->count, r->width, missing,
           r->has_rtl ? 1 : 0, text_face_name(te, r->glyphs[0].face));
    assert(missing == 0);
}

int main(void) {
    size_t flen = (size_t)((uintptr_t)pear_font_end - (uintptr_t)pear_font);
    struct text_engine *te = text_open(pear_font, flen);
    assert(te != NULL);

    check_script(te, "Latin", "Pear Music 01", 20);
    check_script(te, "Thai basic", "ภาษาไทย", 20);
    check_script(te, "Thai stacked", "กี้ น้ำ ที่ ผู้ ปู่ ก็ ญี่ปุ่น", 22);
    check_script(te, "Thai lyric", "ความรักที่สวยงาม", 20);
    check_script(te, "Japanese", "日本語エディトリアル · 東京", 20);
    check_script(te, "Korean", "한국어 가사 테스트", 20);
    check_script(te, "Chinese", "中文測試", 20);
    check_script(te, "Arabic", "العربية اختبار", 20);
    check_script(te, "Mixed", "N° 01 · ความรัก · 東京", 20);

    // Verify Thai tone-mark / vowel combining glyphs produce non-zero marks or zero-advance attachments.
    const char *thai = "กี้ น้ำ ที่";
    const struct shaped_run *tr = text_shape(te, thai, strlen(thai), 24, false, false);
    int zero_adv_marks = 0;
    for (int i = 0; i < tr->count; i++) {
        if (tr->glyphs[i].x_adv == 0 || tr->glyphs[i].y_off != 0 || tr->glyphs[i].x_off != 0)
            zero_adv_marks++;
    }
    printf("  Thai combining marks with shaping adjustments: %d\n", zero_adv_marks);
    assert(zero_adv_marks > 0);

    // Verify Arabic BiDi sets has_rtl and produces RTL-flagged glyphs.
    const char *ar = "العربية";
    const struct shaped_run *arr = text_shape(te, ar, strlen(ar), 20, false, false);
    assert(arr->has_rtl);
    assert((arr->glyphs[0].flags & 1) != 0);

    // Verify tabular numbers mode works without breaking shaping.
    const struct shaped_run *tab = text_shape(te, "01:23 / 04:56", 13, 14, false, true);
    assert(tab->count > 0 && tab->width > 0);

    // Verify no-space break classification.
    assert(text_no_space_break(0x0e01)); // Thai ko kai
    assert(text_no_space_break(0x65e5)); // Kanji
    assert(text_no_space_break(0x3042)); // Hiragana
    assert(!text_no_space_break('A'));

    printf("Text shaping checks passed (%d fallback faces loaded).\n", text_fallback_count(te));
    const char *syllable = "น้ำ";
    assert(text_cluster_next(syllable, strlen(syllable), 0) == strlen(syllable));
    const char *family = "👩‍👧";
    assert(text_cluster_next(family, strlen(family), 0) == strlen(family));
    const char *indic = "क्ष";
    assert(text_cluster_next(indic, strlen(indic), 0) == strlen(indic));
    unsigned char br[128];
    const char *ja = "光っている。";
    text_breaks(te, ja, strlen(ja), br);
    assert(!br[3] && br[6] == TEXT_BREAK_WORD && !br[strlen(ja)-3]);
    const char *words = "ภาษาไทย";
    text_breaks(NULL, words, strlen(words), br);
    assert(br[strlen("ภาษา")] == TEXT_BREAK_CLUSTER);
    text_breaks(te, words, strlen(words), br);
    if (text_dictionary(te)) assert(br[strlen("ภาษา")] == TEXT_BREAK_WORD);
    text_breaks(te, syllable, strlen(syllable), br);
    assert(text_fit(te, syllable, strlen(syllable), br, 1, 18, true) == strlen(syllable));
    const char *rtl = "كتب درس";
    const struct shaped_run *line = text_shape(te, rtl, strlen(rtl), 27, true, false);
    int x1, x2;
    int first = text_span(line, 0, strlen("كتب"), &x1);
    assert(first > 0 && text_span(line, strlen("كتب "), strlen(rtl), &x2) > 0);
    assert(x1 > x2 && text_prefix_fit(line, rtl, strlen(rtl), first) == strlen("كتب"));
    text_close(te);
    return 0;
}
