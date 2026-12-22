// SPDX-License-Identifier: GPL-3.0-only
// Invented titles and lyrics in complex scripts for offscreen snapshots, so
// shaping, wrapping and ellipsis can be checked without network or real lyrics.
#include "script_sample.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

struct sample_song {
    const char *name, *artist, *album;
    int duration;
};

// Every string here is made up for the check.
static const struct sample_song songs[] = {
    {"เพลงรักที่ยาวมากจนต้องตัดคำด้วยจุดไข่ปลาในรายการเพลงของฉันเสมอ", "ศิลปินผู้ไม่เคยหลับใหล",
     "อัลบั้มที่ชื่อยาวเกินกว่าช่องจะแสดงได้ทั้งหมด", 187},
    {"ที่ น้ำ ปั้น กี่ห้อง", "วงน้ำผึ้ง", "ปั้นดินให้เป็นดาว", 214},
    {"ญี่ปุ่น ฎีกา ฐาน ปู่ ฟ้า ฤดู", "ป้าฝ้าย", "ผู้ใหญ่ใจดี", 205},
    {"Midnight ที่กรุงเทพ (Remix) feat. น้ำผึ้ง", "The ที่สุด Band", "Neon ฝนตก", 201},
    {"مَرْحَبًا بالنجوم", "فرقة القمر", "أغنية الليل الطويل", 233},
    {"أغنية طويلة جدا يجب أن تقطع بنقاط الحذف في القائمة دائما", "فرقة القمر", "ألبوم", 199},
    {"שָׁלוֹם לַיְלָה ארוך", "להקת הירח", "שיר של לילה ארוך מאוד מאוד מאוד", 176},
    {"रात का गीत क्षितिज", "गायक समूह", "स्त्री और किताब", 245},
    {"夜空のメロディー「きらきら」", "星野バンド", "東京の夜", 222},
    {"밤하늘의 노래", "별빛 밴드", "서울의 밤", 190},
};

// Lines in seconds. Thai words are timed without spaces between them, as
// Apple's word-timed Thai is.
struct sample_line {
    double at, end;
    const char *words[20]; // a trailing space ends the word
};
static const struct sample_line lines[] = {
    {4, 8, {"ที่", "น้ำ", "ปั้น", "กี่", "ห้อง"}},
    {8, 14, {"เมื่อคืน", "ฝน", "ตก", "หนัก", "ที่", "ริม", "แม่น้ำ", "ฉัน", "นั่ง", "นับ", "ดาว", "อยู่", "คน", "เดียว",
             "จน", "ถึง", "เช้า"}},
    {14, 18, {"ไป", "เที่ยว", "กัน", "ไหม ", "ไป", "กัน", "เร็วๆ ", "นะ"}},
    {18, 22, {"ปู่", "ไป", "ญี่ปุ่น", "ฤดู", "ฝน", "ผู้ใหญ่", "ฎีกา", "ฐาน"}},
    {22, 26, {"Baby ", "ฉัน", "คิด", "ถึง", "เธอ ", "every ", "night ", "ที่", "กรุงเทพ"}},
    {26, 30, {"مَرْحَبًا ", "يا ", "صديقي، ", "الليل ", "جميل"}},
    {30, 34, {"שָׁלוֹם ", "חבר, ", "הלילה ", "יפה"}},
    {34, 38, {"नमस्ते ", "दोस्त, ", "रात ", "सुंदर ", "है ", "क्षितिज"}},
    {38, 42, {"東京の", "夜空に", "きらきら", "星が", "光って", "いる。"}},
    {42, 46, {"서울의 ", "밤하늘에 ", "별이 ", "빛나고 ", "있어요"}},
};

void script_sample_songs(struct app *a) {
    struct list *l = &a->tabs[a->page];
    l->first = l->selected = l->n = 0;
    memset(l->songs, 0, CAP * sizeof *l->songs);
    for (size_t i = 0; i < sizeof songs / sizeof *songs && l->n < CAP; i++) {
        struct song *s = &l->songs[l->n++];
        snprintf(s->id, sizeof s->id, "%zu", 900000001 + i);
        COPY(s->name, songs[i].name);
        COPY(s->artist, songs[i].artist);
        COPY(s->album, songs[i].album);
        s->duration = songs[i].duration;
    }
    // A long query shows how the search field keeps its end in view.
    if (!*a->query) COPY(a->query, "ค้นหาเพลงที่น้ำปั้นกี่ห้องในกรุงเทพ");
    a->current = l->songs[0];
    a->have_song = true;
}

static void put_time(FILE *f, double s) { fprintf(f, "%d:%06.3f", (int)s / 60, s - 60 * ((int)s / 60)); }

static bool write_ttml(FILE *f) {
    fputs("<tt xmlns=\"http://www.w3.org/ns/ttml\" xmlns:itunes=\"http://music.apple.com/lyric-ttml-internal\" "
          "xmlns:ttm=\"http://www.w3.org/ns/ttml#metadata\" itunes:timing=\"Word\"><body><div>",
          f);
    for (size_t i = 0; i < sizeof lines / sizeof *lines; i++) {
        const struct sample_line *k = &lines[i];
        int n = 0;
        while (n < 20 && k->words[n]) n++;
        fputs("<p begin=\"", f);
        put_time(f, k->at);
        fputs("\" end=\"", f);
        put_time(f, k->end);
        fputs("\" ttm:agent=\"v1\">", f);
        double step = (k->end - k->at - .4) / n;
        for (int w = 0; w < n; w++) {
            const char *word = k->words[w];
            size_t len = strlen(word);
            bool space = len && word[len - 1] == ' ';
            fputs("<span begin=\"", f);
            put_time(f, k->at + step * w);
            fputs("\" end=\"", f);
            put_time(f, k->at + step * (w + 1));
            fprintf(f, "\">%.*s</span>%s", (int)(len - space), word, space ? " " : "");
        }
        fputs("</p>", f);
    }
    fputs("</div></body></tt>\n", f);
    return !ferror(f);
}

static bool write_lrc(FILE *f) {
    for (size_t i = 0; i < sizeof lines / sizeof *lines; i++) {
        const struct sample_line *k = &lines[i];
        fprintf(f, "[%02d:%05.2f]", (int)k->at / 60, k->at - 60 * ((int)k->at / 60));
        for (int w = 0; w < 20 && k->words[w]; w++) fputs(k->words[w], f);
        fputc('\n', f);
    }
    return !ferror(f);
}

const char *script_sample_lyrics(struct app *a, bool words) {
    static char path[PATH_MAX];
    mkdir(a->cache, 0700);
    int n = snprintf(path, sizeof path, "%s/script-sample.%s", a->cache, words ? "ttml" : "lrc");
    if (n <= 0 || (size_t)n >= sizeof path) return NULL;
    FILE *f = fopen(path, "w");
    if (!f) return NULL;
    bool ok = words ? write_ttml(f) : write_lrc(f);
    if (fclose(f) || !ok) return NULL;
    return path;
}
