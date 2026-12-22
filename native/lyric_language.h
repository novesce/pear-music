// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

enum { LYRIC_LANGUAGE = 16 };
// Reads "ll", "lll", "ll_CC" or "ll_123" from the front of a locale name,
// up to its encoding, modifier or list separator, as the BCP 47 tag
// "ll-CC". Anything else is refused: the tag goes into a request.
static inline bool lyric_language_tag(const char *s, char out[LYRIC_LANGUAGE]) {
    size_t n = 0;
    while (n < 3 && s[n] >= 'a' && s[n] <= 'z') n++;
    if (n < 2) return false;
    memcpy(out, s, n);
    size_t used = n;
    if (s[n] == '_' || s[n] == '-') {
        const char *r = s + n + 1;
        bool letters = r[0] >= 'A' && r[0] <= 'Z' && r[1] >= 'A' && r[1] <= 'Z';
        bool digits = r[0] >= '0' && r[0] <= '9' && r[1] >= '0' && r[1] <= '9' && r[2] >= '0' && r[2] <= '9';
        size_t k = letters ? 2 : digits ? 3 : 0;
        if (!k) return false;
        out[used++] = '-';
        memcpy(out + used, r, k);
        used += k;
        n += 1 + k;
    }
    if (s[n] && !strchr(".@:", s[n])) return false;
    out[used] = 0;
    return true;
}
// The language Apple's lyric translations are asked in: the system's, from
// the locale environment as gettext reads it. English when the locale is
// unset, C or POSIX.
static inline void lyric_language(char out[LYRIC_LANGUAGE]) {
    static const char *const names[] = {"LC_ALL", "LC_MESSAGES", "LANG"};
    const char *locale = NULL;
    for (size_t i = 0; i < sizeof names / sizeof *names && !locale; i++) {
        const char *s = getenv(names[i]);
        if (s && *s) locale = s;
    }
    // LANGUAGE lists the user's choices first, unless the locale is C.
    const char *list = getenv("LANGUAGE");
    bool plain = !locale || !strcmp(locale, "C") || !strncmp(locale, "C.", 2) || !strcmp(locale, "POSIX");
    if (!plain && list && *list && lyric_language_tag(list, out)) return;
    if (plain || !lyric_language_tag(locale, out)) strcpy(out, "en");
}
