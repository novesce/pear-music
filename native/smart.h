// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "app.h"
#include <jansson.h>

enum { SMART_RULES = 50, SMART_TOP = 5 };
enum { SMART_BOTH, SMART_HISTORY, SMART_FAVORITES };
enum { SMART_LATEST, SMART_MOST_PLAYED, SMART_TITLE };
struct smart_rule {
    char name[241], artist[481], text[241];
    int source, order, minimum, limit, max_seconds;
};
struct smart_start {
    char key[33];
    unsigned plays;
};
struct smart_set {
    struct smart_rule rules[SMART_RULES];
    struct smart_start starts[CAP];
    int count, recorded;
    unsigned seen;
};
struct smart_rank {
    char name[240];
    unsigned plays;
};
struct smart_stats {
    int artists, songs;
    struct smart_rank artist[SMART_TOP], song[SMART_TOP];
};

struct smart_rule smart_default(void);
bool smart_put(struct smart_set *, int index, const struct smart_rule *);
bool smart_delete(struct smart_set *, int index);
void smart_load(struct smart_set *, json_t *root);
bool smart_save(const struct smart_set *, json_t *root);
bool smart_played(struct smart_set *, const struct app *);
int smart_apply(const struct smart_set *, struct app *, const struct smart_rule *);
void smart_stats(const struct smart_set *, const struct app *, struct smart_stats *);
