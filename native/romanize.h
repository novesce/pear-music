// SPDX-License-Identifier: GPL-3.0-only
// Offline C11 lyrics auto-romanizer (Korean Revised Romanization 1:1 with
// Spicy Lyrics RomanizeKorean.ts, Japanese Kana Hepburn, Cyrillic, and Greek)
// with byte-accurate syllable word-mark remapping.
#ifndef PEAR_ROMANIZE_H
#define PEAR_ROMANIZE_H

#include "lyrics.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static uint32_t rom_utf8_next(const char **p, const char *end) {
    if (*p >= end) return 0;
    const unsigned char *s = (const unsigned char *)*p;
    uint32_t cp = s[0];
    if (cp < 0x80) {
        *p += 1;
        return cp;
    }
    if ((cp & 0xe0) == 0xc0 && *p + 2 <= end && (s[1] & 0xc0) == 0x80) {
        *p += 2;
        return ((cp & 0x1f) << 6) | (s[1] & 0x3f);
    }
    if ((cp & 0xf0) == 0xe0 && *p + 3 <= end && (s[1] & 0xc0) == 0x80 && (s[2] & 0xc0) == 0x80) {
        *p += 3;
        return ((cp & 0x0f) << 12) | ((uint32_t)(s[1] & 0x3f) << 6) | (s[2] & 0x3f);
    }
    if ((cp & 0xf8) == 0xf0 && *p + 4 <= end && (s[1] & 0xc0) == 0x80 && (s[2] & 0xc0) == 0x80 &&
        (s[3] & 0xc0) == 0x80) {
        *p += 4;
        return ((cp & 0x07) << 18) | ((uint32_t)(s[1] & 0x3f) << 12) | ((uint32_t)(s[2] & 0x3f) << 6) |
               (s[3] & 0x3f);
    }
    *p += 1;
    return 0xfffd;
}

static bool rom_append(char *dst, size_t *n, size_t cap, const char *s, size_t len) {
    if (*n + len + 1 > cap) return false;
    memcpy(dst + *n, s, len);
    *n += len;
    dst[*n] = 0;
    return true;
}

static bool rom_append_str(char *dst, size_t *n, size_t cap, const char *s) {
    return rom_append(dst, n, cap, s, strlen(s));
}

// ---- 1. Korean Revised Romanization (1:1 port of Spicy Lyrics RomanizeKorean.ts) ----
static const char *const ROM_KR_CHO[19] = {
    "g", "kk", "n", "d", "tt", "r", "m", "b", "pp", "s",
    "ss", "",  "j", "jj", "ch", "k", "t", "p", "h"};
static const char *const ROM_KR_JUNG[21] = {
    "a", "ae", "ya", "yae", "eo", "e", "yeo", "ye", "o",  "wa", "wae",
    "oe", "yo", "u",  "wo",  "we", "wi", "yu",  "eu", "ui", "i"};
static const char *const ROM_KR_JONG_ALONE[28] = {
    "",  "k", "kk", "k", "n", "n", "n", "t", "l", "k", "m", "p", "t", "t",
    "p", "l", "m",  "p", "p", "t", "t", "ng", "t", "t", "k", "t", "p", "t"};

// Returns joined reading for (jong [1..27], next_cho [0..18], next_jung [0..20]) or NULL if no rule.
static const char *rom_kr_joined(int jong, int ncho, int njung) {
    // Palatalization rules (final + next initial + next vowel):
    // ㄷ(7)+ㅇ(11)+이(20)->j, ㅌ(25)+ㅇ(11)+이(20)->ch, ㄷ(7)+ㅎ(18)+이(20)/혀(6)->ch, ㄾ(13)+ㅇ(11)+이(20)->lch
    if (jong == 7 && ncho == 11 && njung == 20) return "j";
    if (jong == 25 && ncho == 11 && njung == 20) return "ch";
    if (jong == 7 && ncho == 18 && (njung == 20 || njung == 6)) return "ch";
    if (jong == 13 && ncho == 11 && njung == 20) return "lch";
    // Final + next initial rules (ncho: ㄱ=0, ㄴ=2, ㄷ=3, ㄹ=5, ㅁ=6, ㅇ=11, ㅈ=12, ㅎ=18)
    switch (jong) {
    case 1: // ㄱ
        if (ncho == 11) return "g";
        if (ncho == 2 || ncho == 5) return "ngn";
        if (ncho == 6) return "ngm";
        if (ncho == 18) return "kh";
        break;
    case 2: // ㄲ
        if (ncho == 11) return "kg";
        if (ncho == 2 || ncho == 5) return "ngn";
        if (ncho == 6) return "ngm";
        if (ncho == 18) return "kh";
        break;
    case 3: // ㄳ
        if (ncho == 11) return "ks";
        if (ncho == 2 || ncho == 5) return "ngn";
        if (ncho == 6) return "ngm";
        if (ncho == 18) return "kch";
        break;
    case 4: // ㄴ
        if (ncho == 5) return "ll";
        break;
    case 5: // ㄵ
        if (ncho == 11) return "nj";
        if (ncho == 2 || ncho == 5) return "nn";
        if (ncho == 6) return "nm";
        if (ncho == 18) return "nch";
        break;
    case 6: // ㄶ
        if (ncho == 11) return "n";
        if (ncho == 5) return "nn";
        if (ncho == 0) return "nk";
        if (ncho == 3) return "nt";
        if (ncho == 12) return "nch";
        break;
    case 7: // ㄷ
        if (ncho == 11) return "d";
        if (ncho == 2 || ncho == 5) return "nn";
        if (ncho == 6) return "nm";
        if (ncho == 18) return "th";
        break;
    case 8: // ㄹ
        if (ncho == 11) return "r";
        if (ncho == 2) return "ll";
        break;
    case 9: // ㄺ
        if (ncho == 11) return "lg";
        if (ncho == 2 || ncho == 5) return "ngn";
        if (ncho == 6) return "ngm";
        if (ncho == 18) return "lkh";
        break;
    case 10: // ㄻ
        if (ncho == 11) return "lm";
        if (ncho == 2 || ncho == 5) return "mn";
        if (ncho == 6) return "mm";
        if (ncho == 18) return "lmh";
        break;
    case 11: // ㄼ
        if (ncho == 11) return "lb";
        if (ncho == 2 || ncho == 5) return "mn";
        if (ncho == 6) return "mm";
        if (ncho == 18) return "lph";
        break;
    case 12: // ㄽ
        if (ncho == 11) return "ls";
        if (ncho == 2 || ncho == 5) return "nn";
        if (ncho == 6) return "nm";
        if (ncho == 18) return "lsh";
        break;
    case 13: // ㄾ
        if (ncho == 11) return "lt";
        if (ncho == 2 || ncho == 5) return "nn";
        if (ncho == 6) return "nm";
        if (ncho == 18) return "lth";
        break;
    case 14: // ㄿ
        if (ncho == 11) return "lp";
        if (ncho == 2 || ncho == 5) return "mn";
        if (ncho == 6) return "mm";
        if (ncho == 18) return "lph";
        break;
    case 15: // ㅀ
        if (ncho == 11) return "r";
        if (ncho == 2 || ncho == 5) return "ll";
        if (ncho == 6) return "lm";
        if (ncho == 18) return "lh";
        if (ncho == 0) return "lk";
        if (ncho == 3) return "lt";
        if (ncho == 12) return "lch";
        break;
    case 16: // ㅁ
        if (ncho == 5) return "mn";
        break;
    case 17: // ㅂ
        if (ncho == 11) return "b";
        if (ncho == 2 || ncho == 5) return "mn";
        if (ncho == 6) return "mm";
        if (ncho == 18) return "ph";
        break;
    case 18: // ㅄ
        if (ncho == 11) return "ps";
        if (ncho == 2 || ncho == 5) return "mn";
        if (ncho == 6) return "mm";
        if (ncho == 18) return "psh";
        break;
    case 19: // ㅅ
        if (ncho == 11) return "s";
        if (ncho == 2 || ncho == 5) return "nn";
        if (ncho == 6) return "nm";
        if (ncho == 18) return "sh";
        break;
    case 20: // ㅆ
        if (ncho == 11) return "ss";
        if (ncho == 2 || ncho == 5) return "nn";
        if (ncho == 6) return "nm";
        if (ncho == 18) return "th";
        break;
    case 22: // ㅈ
        if (ncho == 11) return "j";
        if (ncho == 2 || ncho == 5) return "nn";
        if (ncho == 6) return "nm";
        if (ncho == 18) return "ch";
        break;
    case 23: // ㅊ
        if (ncho == 11) return "ch";
        if (ncho == 2 || ncho == 5) return "nn";
        if (ncho == 6) return "nm";
        if (ncho == 18) return "ch";
        break;
    case 24: // ㅋ
        if (ncho == 11) return "k";
        if (ncho == 2 || ncho == 5) return "ngn";
        if (ncho == 6) return "ngm";
        if (ncho == 18) return "kh";
        break;
    case 25: // ㅌ
        if (ncho == 11) return "t";
        if (ncho == 2 || ncho == 5) return "nn";
        if (ncho == 6) return "nm";
        if (ncho == 18) return "th";
        break;
    case 26: // ㅍ
        if (ncho == 11) return "p";
        if (ncho == 2 || ncho == 5) return "mn";
        if (ncho == 6) return "mm";
        if (ncho == 18) return "ph";
        break;
    case 27: // ㅎ
        if (ncho == 11) return "";
        if (ncho == 0) return "k";
        if (ncho == 3) return "t";
        if (ncho == 12) return "ch";
        if (ncho == 2 || ncho == 5) return "nn";
        if (ncho == 6) return "mm";
        if (ncho == 18) return "t";
        break;
    }
    return NULL;
}

static size_t rom_kr_onset_len(const char *s, size_t len) {
    if (len >= 2) {
        const char *tail = s + len - 2;
        if (!memcmp(tail, "ch", 2) || !memcmp(tail, "ss", 2) || !memcmp(tail, "kk", 2) ||
            !memcmp(tail, "tt", 2) || !memcmp(tail, "pp", 2) || !memcmp(tail, "jj", 2))
            return 2;
    }
    if (len >= 1 && s[len - 1] >= 'a' && s[len - 1] <= 'z') return 1;
    return 0;
}

// ---- 2. Japanese Hiragana & Katakana Hepburn romanization ----
static uint32_t rom_to_hira(uint32_t cp) {
    if (cp >= 0x30a1 && cp <= 0x30f6) return cp - 0x60;
    return cp;
}

static const char *rom_kana_digraph(uint32_t a, uint32_t b) {
    a = rom_to_hira(a);
    b = rom_to_hira(b);
    if (b == 0x3083 || b == 0x3085 || b == 0x3087) { // ゃ ゅ ょ
        int vi = b == 0x3083 ? 0 : b == 0x3085 ? 1 : 2;
        switch (a) {
        case 0x304d: { static const char *const t[3] = {"kya", "kyu", "kyo"}; return t[vi]; } // き
        case 0x3057: { static const char *const t[3] = {"sha", "shu", "sho"}; return t[vi]; } // し
        case 0x3061: { static const char *const t[3] = {"cha", "chu", "cho"}; return t[vi]; } // ち
        case 0x306b: { static const char *const t[3] = {"nya", "nyu", "nyo"}; return t[vi]; } // に
        case 0x3072: { static const char *const t[3] = {"hya", "hyu", "hyo"}; return t[vi]; } // ひ
        case 0x307f: { static const char *const t[3] = {"mya", "myu", "myo"}; return t[vi]; } // み
        case 0x308a: { static const char *const t[3] = {"rya", "ryu", "ryo"}; return t[vi]; } // り
        case 0x304e: { static const char *const t[3] = {"gya", "gyu", "gyo"}; return t[vi]; } // ぎ
        case 0x3058: { static const char *const t[3] = {"ja",  "ju",  "jo"};  return t[vi]; } // じ
        case 0x3062: { static const char *const t[3] = {"ja",  "ju",  "jo"};  return t[vi]; } // ぢ
        case 0x3073: { static const char *const t[3] = {"bya", "byu", "byo"}; return t[vi]; } // び
        case 0x3074: { static const char *const t[3] = {"pya", "pyu", "pyo"}; return t[vi]; } // ぴ
        }
    }
    if (a == 0x3075) { // ふ
        if (b == 0x3041) return "fa";
        if (b == 0x3043) return "fi";
        if (b == 0x3047) return "fe";
        if (b == 0x3049) return "fo";
    }
    if (a == 0x3066 && b == 0x3043) return "ti";
    if (a == 0x3067 && b == 0x3043) return "di";
    if (a == 0x3046 && b == 0x3043) return "wi";
    if (a == 0x3046 && b == 0x3047) return "we";
    if (a == 0x3046 && b == 0x3049) return "wo";
    if (a == 0x3094) { // ゔ / ヴ
        if (b == 0x3041) return "va";
        if (b == 0x3043) return "vi";
        if (b == 0x3047) return "ve";
        if (b == 0x3049) return "vo";
    }
    if (a == 0x3057 && b == 0x3047) return "she";
    if (a == 0x3058 && b == 0x3047) return "je";
    if (a == 0x3061 && b == 0x3047) return "che";
    return NULL;
}

static const char *rom_kana_single(uint32_t cp) {
    cp = rom_to_hira(cp);
    if (cp < 0x3041 || cp > 0x3094) return NULL;
    static const char *const tbl[84] = {
        "a",  "a",  "i",  "i",  "u",  "u",  "e",  "e",  "o",  "o",  // ぁ-お (0x41-0x4a)
        "ka", "ga", "ki", "gi", "ku", "gu", "ke", "ge", "ko", "go", // か-ご (0x4b-0x54)
        "sa", "za", "shi","ji", "su", "zu", "se", "ze", "so", "zo", // さ-ぞ (0x55-0x5e)
        "ta", "da", "chi","ji", "",   "tsu","zu", "te", "de", "to", "do", // た-ど (0x5f-0x69; っ=0x63)
        "na", "ni", "nu", "ne", "no",                               // な-の (0x6a-0x6e)
        "ha", "ba", "pa", "hi", "bi", "pi", "fu", "bu", "pu", "he", "be", "pe", "ho", "bo", "po", // は-ぽ (0x6f-0x7d)
        "ma", "mi", "mu", "me", "mo",                               // ま-も (0x7e-0x82)
        "ya", "ya", "yu", "yu", "yo", "yo",                         // ゃ-よ (0x83-0x88)
        "ra", "ri", "ru", "re", "ro",                               // ら-ろ (0x89-0x8d)
        "wa", "wa", "wi", "we", "wo", "n",  "vu"                    // ゎ-ゔ (0x8e-0x94)
    };
    return tbl[cp - 0x3041];
}

// ---- 3. Cyrillic (Russian / Ukrainian, matching Spicy Lyrics ProcessLyrics.ts) ----
static const char *rom_cyrillic(uint32_t cp, bool ukr, bool *is_upper) {
    *is_upper = false;
    uint32_t lo = cp;
    if (cp >= 0x0410 && cp <= 0x042f) {
        *is_upper = true;
        lo = cp + 0x20;
    } else if (cp == 0x0401) { *is_upper = true; lo = 0x0451; }
    else if (cp == 0x0404) { *is_upper = true; lo = 0x0454; }
    else if (cp == 0x0406) { *is_upper = true; lo = 0x0456; }
    else if (cp == 0x0407) { *is_upper = true; lo = 0x0457; }
    else if (cp == 0x0490) { *is_upper = true; lo = 0x0491; }

    switch (lo) {
    case 0x0430: return "a";
    case 0x0431: return "b";
    case 0x0432: return "v";
    case 0x0433: return ukr ? "h" : "g";
    case 0x0434: return "d";
    case 0x0435: return "e";
    case 0x0451: return "yo";
    case 0x0436: return "zh";
    case 0x0437: return "z";
    case 0x0438: return ukr ? "y" : "i";
    case 0x0439: return "y";
    case 0x043a: return "k";
    case 0x043b: return "l";
    case 0x043c: return "m";
    case 0x043d: return "n";
    case 0x043e: return "o";
    case 0x043f: return "p";
    case 0x0440: return "r";
    case 0x0441: return "s";
    case 0x0442: return "t";
    case 0x0443: return "u";
    case 0x0444: return "f";
    case 0x0445: return "kh";
    case 0x0446: return "ts";
    case 0x0447: return "ch";
    case 0x0448: return "sh";
    case 0x0449: return "shch";
    case 0x044a: return ""; // hard sign
    case 0x044b: return "y";
    case 0x044c: return ""; // soft sign
    case 0x044d: return "e";
    case 0x044e: return "yu";
    case 0x044f: return "ya";
    case 0x0454: return "ye";
    case 0x0456: return "i";
    case 0x0457: return "yi";
    case 0x0491: return "g";
    }
    return NULL;
}

// ---- 4. Modern Greek ----
static uint32_t rom_greek_base(uint32_t cp, bool *is_upper) {
    *is_upper = false;
    switch (cp) {
    case 0x0386: *is_upper = true; return 0x03b1; // Ά -> α
    case 0x0388: *is_upper = true; return 0x03b5; // Έ -> ε
    case 0x0389: *is_upper = true; return 0x03b7; // Ή -> η
    case 0x038a: *is_upper = true; return 0x03b9; // Ί -> ι
    case 0x038c: *is_upper = true; return 0x03bf; // Ό -> ο
    case 0x038e: *is_upper = true; return 0x03c5; // Ύ -> υ
    case 0x038f: *is_upper = true; return 0x03c9; // Ώ -> ω
    case 0x03ac: return 0x03b1;
    case 0x03ad: return 0x03b5;
    case 0x03ae: return 0x03b7;
    case 0x03af: case 0x03ca: case 0x0390: return 0x03b9;
    case 0x03cc: return 0x03bf;
    case 0x03cd: case 0x03cb: case 0x03b0: return 0x03c5;
    case 0x03ce: return 0x03c9;
    case 0x03c2: return 0x03c3; // final sigma ς -> σ
    }
    if (cp >= 0x0391 && cp <= 0x03a9 && cp != 0x03a2) {
        *is_upper = true;
        return cp + 0x20;
    }
    if (cp >= 0x03b1 && cp <= 0x03c9) return cp;
    return 0;
}

static const char *rom_greek_letter(uint32_t lo) {
    switch (lo) {
    case 0x03b1: return "a";  case 0x03b2: return "v";  case 0x03b3: return "g";
    case 0x03b4: return "d";  case 0x03b5: return "e";  case 0x03b6: return "z";
    case 0x03b7: return "i";  case 0x03b8: return "th"; case 0x03b9: return "i";
    case 0x03ba: return "k";  case 0x03bb: return "l";  case 0x03bc: return "m";
    case 0x03bd: return "n";  case 0x03be: return "x";  case 0x03bf: return "o";
    case 0x03c0: return "p";  case 0x03c1: return "r";  case 0x03c3: return "s";
    case 0x03c4: return "t";  case 0x03c5: return "y";  case 0x03c6: return "f";
    case 0x03c7: return "ch"; case 0x03c8: return "ps"; case 0x03c9: return "o";
    }
    return NULL;
}

static bool rom_append_cased(char *dst, size_t *n, size_t cap, const char *s, bool upper) {
    if (!s || !*s) return true;
    size_t len = strlen(s);
    if (*n + len + 1 > cap) return false;
    memcpy(dst + *n, s, len);
    if (upper && dst[*n] >= 'a' && dst[*n] <= 'z') dst[*n] = (char)(dst[*n] - 'a' + 'A');
    *n += len;
    dst[*n] = 0;
    return true;
}

static bool pear_romanize_line(const char *src, char *dst, size_t dst_cap,
                               const struct lyric_word *in_w, unsigned in_n,
                               struct lyric_word *out_w, unsigned *out_n, unsigned out_cap) {
    if (!src || !*src || !dst || dst_cap < 4) return false;
    size_t slen = strlen(src);
    bool has_target = false, has_ukr = false;
    const char *p = src, *end = src + slen;
    enum { MAX_CP = 1024 };
    uint32_t cps[MAX_CP];
    uint16_t b_start[MAX_CP], b_end[MAX_CP];
    uint16_t o_start[MAX_CP], o_end[MAX_CP];
    int ncp = 0;
    while (p < end && ncp < MAX_CP) {
        const char *q = p;
        uint32_t cp = rom_utf8_next(&p, end);
        if ((cp >= 0xac00 && cp <= 0xd7a3) || (cp >= 0x3041 && cp <= 0x3096) ||
            (cp >= 0x30a1 && cp <= 0x30fa) || (cp >= 0x0400 && cp <= 0x04ff) ||
            (cp >= 0x0386 && cp <= 0x03ce))
            has_target = true;
        if (cp == 0x0404 || cp == 0x0454 || cp == 0x0406 || cp == 0x0456 ||
            cp == 0x0407 || cp == 0x0457 || cp == 0x0490 || cp == 0x0491)
            has_ukr = true;
        cps[ncp] = cp;
        b_start[ncp] = (uint16_t)(q - src);
        b_end[ncp] = (uint16_t)(p - src);
        ncp++;
    }
    if (!has_target || !ncp) return false;

    size_t n = 0;
    dst[0] = 0;
    char kr_carried[4] = "";
    bool kr_has_carried = false;
    char last_vowel = 0;

    for (int i = 0; i < ncp; i++) {
        o_start[i] = (uint16_t)n;
        uint32_t cp = cps[i];

        // 1. Korean Hangul syllable block (U+AC00..U+D7A3)
        if (cp >= 0xac00 && cp <= 0xd7a3) {
            int idx = (int)(cp - 0xac00);
            int cho = idx / 588;
            int jung = (idx % 588) / 28;
            int jong = idx % 28;
            const char *init = kr_has_carried ? kr_carried : ROM_KR_CHO[cho];
            kr_has_carried = false;
            rom_append_str(dst, &n, dst_cap, init);
            rom_append_str(dst, &n, dst_cap, ROM_KR_JUNG[jung]);
            if (jong > 0) {
                const char *joined = NULL;
                if (i + 1 < ncp && cps[i + 1] >= 0xac00 && cps[i + 1] <= 0xd7a3) {
                    int nidx = (int)(cps[i + 1] - 0xac00);
                    joined = rom_kr_joined(jong, nidx / 588, (nidx % 588) / 28);
                }
                if (joined) {
                    size_t jlen = strlen(joined);
                    size_t olen = rom_kr_onset_len(joined, jlen);
                    rom_append(dst, &n, dst_cap, joined, jlen - olen);
                    if (olen < sizeof kr_carried) {
                        memcpy(kr_carried, joined + jlen - olen, olen);
                        kr_carried[olen] = 0;
                        kr_has_carried = true;
                    }
                } else {
                    rom_append_str(dst, &n, dst_cap, ROM_KR_JONG_ALONE[jong]);
                }
            }
            o_end[i] = (uint16_t)n;
            continue;
        }
        kr_has_carried = false;

        // 2. Japanese Hiragana & Katakana
        uint32_t h = rom_to_hira(cp);
        if (cp == 0x30fc && last_vowel) { // Katakana prolonged sound mark ー
            rom_append(dst, &n, dst_cap, &last_vowel, 1);
            o_end[i] = (uint16_t)n;
            continue;
        }
        if (h == 0x3063) { // small tsu っ / ッ -> double next consonant
            if (i + 1 < ncp) {
                const char *nxt = (i + 2 < ncp) ? rom_kana_digraph(cps[i + 1], cps[i + 2]) : NULL;
                if (!nxt) nxt = rom_kana_single(cps[i + 1]);
                if (nxt && nxt[0] >= 'a' && nxt[0] <= 'z' &&
                    nxt[0] != 'a' && nxt[0] != 'e' && nxt[0] != 'i' && nxt[0] != 'o' && nxt[0] != 'u') {
                    char gem = (nxt[0] == 'c' && nxt[1] == 'h') ? 't' : nxt[0];
                    rom_append(dst, &n, dst_cap, &gem, 1);
                }
            }
            o_end[i] = (uint16_t)n;
            continue;
        }
        if (h >= 0x3041 && h <= 0x3094) {
            const char *dig = (i + 1 < ncp) ? rom_kana_digraph(cp, cps[i + 1]) : NULL;
            const char *r = dig ? dig : rom_kana_single(cp);
            if (r && *r) {
                rom_append_str(dst, &n, dst_cap, r);
                char lastc = r[strlen(r) - 1];
                if (lastc == 'a' || lastc == 'i' || lastc == 'u' || lastc == 'e' || lastc == 'o')
                    last_vowel = lastc;
                if (h == 0x3093 && i + 1 < ncp) { // ん before vowel or y -> n'
                    const char *nxt = rom_kana_single(cps[i + 1]);
                    if (nxt && (nxt[0] == 'a' || nxt[0] == 'i' || nxt[0] == 'u' || nxt[0] == 'e' ||
                                nxt[0] == 'o' || nxt[0] == 'y'))
                        rom_append(dst, &n, dst_cap, "'", 1);
                }
            }
            o_end[i] = (uint16_t)n;
            if (dig && i + 1 < ncp) {
                i++;
                o_start[i] = o_end[i - 1];
                o_end[i] = (uint16_t)n;
            }
            continue;
        }
        last_vowel = 0;

        // 3. Cyrillic
        if (cp >= 0x0400 && cp <= 0x04ff) {
            bool up = false;
            const char *r = rom_cyrillic(cp, has_ukr, &up);
            if (r) {
                rom_append_cased(dst, &n, dst_cap, r, up);
                o_end[i] = (uint16_t)n;
                continue;
            }
        }

        // 4. Modern Greek
        bool gup = false;
        uint32_t glo = rom_greek_base(cp, &gup);
        if (glo) {
            const char *dig = NULL;
            if (i + 1 < ncp) {
                bool gup2 = false;
                uint32_t glo2 = rom_greek_base(cps[i + 1], &gup2);
                if (glo == 0x03b1 && glo2 == 0x03b9) dig = "ai";
                else if (glo == 0x03b5 && glo2 == 0x03b9) dig = "ei";
                else if (glo == 0x03bf && glo2 == 0x03b9) dig = "oi";
                else if (glo == 0x03bf && glo2 == 0x03c5) dig = "ou";
                else if (glo == 0x03b1 && glo2 == 0x03c5) dig = "av";
                else if (glo == 0x03b5 && glo2 == 0x03c5) dig = "ev";
                else if (glo == 0x03bc && glo2 == 0x03c0) dig = (i == 0 || cps[i - 1] == ' ') ? "b" : "mp";
                else if (glo == 0x03bd && glo2 == 0x03c4) dig = (i == 0 || cps[i - 1] == ' ') ? "d" : "nt";
                else if (glo == 0x03b3 && glo2 == 0x03ba) dig = "g";
            }
            if (dig) {
                rom_append_cased(dst, &n, dst_cap, dig, gup);
                o_end[i] = (uint16_t)n;
                i++;
                o_start[i] = o_end[i - 1];
                o_end[i] = (uint16_t)n;
                continue;
            }
            const char *r = rom_greek_letter(glo);
            if (r) {
                rom_append_cased(dst, &n, dst_cap, r, gup);
                o_end[i] = (uint16_t)n;
                continue;
            }
        }

        // Fallback: copy original UTF-8 bytes unchanged.
        rom_append(dst, &n, dst_cap, src + b_start[i], (size_t)(b_end[i] - b_start[i]));
        o_end[i] = (uint16_t)n;
    }

    if (!n || (n == slen && !memcmp(dst, src, n))) return false;

    // Remap syllable word marks to output byte offsets.
    if (out_w && out_n) {
        unsigned wn = 0;
        for (unsigned k = 0; k < in_n && wn < out_cap; k++) {
            size_t ws = in_w[k].at, we = (size_t)in_w[k].at + in_w[k].len;
            int first = -1, last = -1;
            for (int i = 0; i < ncp; i++) {
                if (b_end[i] > ws && b_start[i] < we) {
                    if (first < 0) first = i;
                    last = i;
                }
            }
            if (first < 0) continue;
            uint16_t os = o_start[first], oe = o_end[last];
            if (oe <= os) continue;
            struct lyric_word mw = in_w[k];
            mw.at = os;
            mw.len = (unsigned short)(oe - os);
            out_w[wn++] = mw;
        }
        *out_n = wn;
    }
    return true;
}

#endif
