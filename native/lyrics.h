// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_NATIVE_LYRICS_H
#define PEAR_NATIVE_LYRICS_H
#include "app.h"

enum { LRC_READ = 620, LRC_WRITE, LRC_END, LRC_LOOKUP = ART + 1 };
// Track changes load local files only and discard stale I/O completions.
void lyrics_track(struct app *);
void lyrics_event(struct app *, uint64_t tag, int result);
void lyrics_close(struct app *); // after ring_close
int lyrics_forget(struct app *);  // deletes kept lyrics, reloads the song's; returns files removed
void lyrics_reload(struct app *); // looks up the song's lyrics again
bool lyrics_load(struct app *, const char *absolute_path);
bool lyrics_save(struct app *, const char *absolute_path);
bool lyrics_add(struct app *, const char *line);
bool lyrics_shift(struct app *, int milliseconds); // positive delays all cues
bool lyrics_retime(struct app *, int index, double seconds);
bool lyrics_ripple(struct app *, int index, double seconds); // moves later lines along
bool lyrics_spread(struct app *, double start, double end);   // times plain lyrics evenly
bool lyrics_edit(struct app *, int index, const char *line);
// Explicit lookup only. Use fetch (public HTTPS, no Apple auth or redirects).
bool lyrics_lookup(struct app *, bool (*get)(struct app *, const char *, int, unsigned));
bool lyrics_lookup_syllables(struct app *, bool (*get)(struct app *, const char *, int, unsigned));
void lyrics_received(struct app *, unsigned version, const unsigned char *data, size_t len);
// A sung piece of a line: bytes [at, at + len) of its text, sung from ms to
// end. space: a word ends after it.
struct lyric_word {
    int ms, end;
    unsigned short at, len;
    bool space;
};
enum lyric_mode { LYRIC_STATIC = 0, LYRIC_LINE = 1, LYRIC_SYLLABLE = 2 };
// Word timing for a line, or for its background vocals; 0 when unknown.
int lyrics_words(const struct app *, int index, bool background, const struct lyric_word **);
const char *lyrics_background(const struct app *, int index); // "" without background vocals
const char *lyrics_romanized(const struct app *, int index, bool background);
int lyrics_romanized_words(const struct app *, int index, bool background, const struct lyric_word **);
const char *lyrics_translation(const struct app *, int index);
enum lyric_mode lyrics_mode(const struct app *);
double lyrics_render_ms(const struct app *, int ms); // preserve clock-form TTML rounding
double lyrics_end(const struct app *, int index);              // seconds, -1 if unknown
bool lyrics_opposite(const struct app *, int index);           // sung by the second voice of a duet
const char *lyrics_provider(const struct app *);
const char *lyrics_writers(const struct app *);
const char *lyrics_credit(const struct app *);                 // source and songwriters, or ""
int lyrics_count(const struct app *);
// Changes whenever the displayed lines are rebuilt. Zero if none belong to the current song.
unsigned lyrics_generation(const struct app *);
int lyrics_current(const struct app *); // -1 before the first cue
const char *lyrics_text(const struct app *, int index);
double lyrics_time(const struct app *, int index); // seconds, -1 if absent

// Community lyrics publishing (LRCLIB PoW, strictly opt-in) & local variations/suggestions store.
enum {
    LRC_COMMUNITY_START = 16750,
    LRC_COMMUNITY_END = 16799,
    LRC_VARIATION_MAX = 16,
    LRC_SUGGESTION_MAX = 64
};
enum lyric_suggestion_status {
    LYRIC_SUG_PENDING = 0,
    LYRIC_SUG_ACCEPTED = 1,
    LYRIC_SUG_REJECTED = 2
};
struct lyric_variation {
    char id[33];
    char name[96];
    char language[16];
    char kind[24];
    char author[64];
    int line_count;
    int64_t updated_at;
};
struct lyric_suggestion {
    char id[33];
    char variation_id[33];
    char author[64];
    int line_index;
    int proposed_ms;
    char proposed_text[512];
    char note[160];
    enum lyric_suggestion_status status;
    int64_t created_at;
};
typedef bool (*lyrics_http_post_fn)(const char *url, const char *publish_token,
                                    const char *json_body, char *resp_buf, size_t resp_cap,
                                    int *http_status, void *ctx);

bool lyrics_lrclib_solve_challenge(const char *prefix, const char *target_hex,
                                   uint64_t max_iterations, uint64_t *out_nonce, char *out_token,
                                   size_t token_cap);
bool lyrics_lrclib_verify_token(const char *prefix, const char *target_hex, uint64_t nonce);
int lyrics_lrclib_build_publish_payload(const struct app *a, char *out, size_t cap);
bool lyrics_lrclib_publish_with_transport(struct app *a, const char *base_url, bool user_confirmed,
                                          lyrics_http_post_fn post_fn, void *ctx, char *err,
                                          size_t err_cap);
bool lyrics_lrclib_publish(struct app *a, bool user_confirmed, char *err, size_t err_cap);

bool lyrics_community_track_key(const struct song *s, char out[65]);
bool lyrics_variation_create(struct app *a, const char *name, const char *language,
                             const char *kind, const char *author, char out_id[33]);
int lyrics_variation_list(struct app *a, struct lyric_variation *out, int max_out);
bool lyrics_variation_apply(struct app *a, const char *variation_id);
bool lyrics_variation_delete(struct app *a, const char *variation_id);
bool lyrics_suggestion_submit(struct app *a, const char *variation_id, int line_index,
                              int proposed_ms, const char *proposed_text, const char *author,
                              const char *note, char out_id[33]);
int lyrics_suggestion_list(struct app *a, const char *variation_id, struct lyric_suggestion *out,
                           int max_out);
bool lyrics_suggestion_accept(struct app *a, const char *suggestion_id);
bool lyrics_suggestion_reject(struct app *a, const char *suggestion_id);
bool lyrics_bundle_export(struct app *a, const char *variation_id, const char *format,
                          const char *dest_path);
bool lyrics_bundle_import(struct app *a, const char *src_path, char out_variation_id[33]);
#endif
