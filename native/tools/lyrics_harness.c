// SPDX-License-Identifier: GPL-3.0-only
// C11 replay driver. Reference data comes from lyrics_oracle.mjs, actual
// values from the production renderer and the same C code linked into Pear.
#include "spicy_lyrics.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LIMIT = 65536 };
struct pair {
  double native, upstream;
};
#ifdef PEAR_CUDA
extern void lyric_errors(const struct pair *, double *, int);
#endif
static struct pair batch[LIMIT];
static double errors[LIMIT], worst;
static int pending, bad;
static size_t total;
static const double tolerance = 1e-7;
static void flush(void) {
  if (!pending)
    return;
#ifdef PEAR_CUDA
  lyric_errors(batch, errors, pending);
#else
  for (int i = 0; i < pending; i++)
    errors[i] = fabs(batch[i].native - batch[i].upstream);
#endif
  for (int i = 0; i < pending; i++) {
    if (!isfinite(errors[i]) || errors[i] > tolerance) {
      if (bad++ < 4)
        fprintf(stderr, "Value %zu: Pear %.12g, Spicy %.12g\n", total + i,
                batch[i].native, batch[i].upstream);
    }
    worst = fmax(worst, errors[i]);
  }
  total += pending;
  pending = 0;
}

static void check(double actual, double expected) {
  batch[pending++] = (struct pair){actual, expected};
  if (pending == LIMIT)
    flush();
}
static void fail(const char *what) {
  fprintf(stderr, "Invalid or incomplete %s\n", what);
  exit(2);
}
static double number(FILE *in) {
  double x;
  if (fscanf(in, "%lf", &x) != 1 || !isfinite(x))
    fail("number");
  return x;
}
static int tag(FILE *in) {
  char c;
  if (fscanf(in, " %c", &c) == 1)
    return c;
  if (ferror(in))
    fail("input");
  return EOF;
}
static FILE *open_input(const char *name) {
  FILE *f = fopen(name, "r");
  if (!f) {
    perror(name);
    exit(2);
  }
  return f;
}

static void layout(FILE *actual, bool untimed) {
  int lines = 0, bg = 0, words = 0, letters = 0;
  for (int c; (c = tag(stdin)) != EOF;) {
    int a = tag(actual);
    if (a != c) {
      fprintf(stderr,
              "Layout diverged after %d lines, %d words, %d letters (Pear tag "
              "%d, Spicy tag %d)\n",
              lines, words, letters, a, c);
      exit(1);
    }
    int fields = c == 'L' ? 5 : c == 'W' ? 3 : c == 'C' ? 2 : 0;
    if (!fields)
      fail("layout tag");
    for (int i = 0; i < fields; ++i) {
      double x = number(actual);
      if (c == 'L' && i == 3 && x)
        ++bg;
      check(x, number(stdin));
    }
    lines += c == 'L';
    words += c == 'W';
    letters += c == 'C';
  }
  if (!lines || (untimed ? words != 0 : words == 0) || tag(actual) != EOF)
    fail("layout length");
  printf("%d rows (%d backing), %d words/parts, %d letters. ", lines, bg, words,
         letters);
}

static void motion(void) {
  struct sl_motion m = {0};
  int spring = 0, flame = 0, sweep = 0, dots = 0;
  for (int c; (c = tag(stdin)) != EOF;) {
    if (c == 'S') {
      int letter = number(stdin) != 0;
      double a = number(stdin), b = number(stdin), end = number(stdin);
      double t = number(stdin), dt = number(stdin);
      if (!t)
        memset(&m, 0, sizeof m);
      struct sl_pose p = sl_motion_sample(&m, letter, a, b, end, t, dt);
      check(p.scale, number(stdin));
      check(p.lift, number(stdin));
      check(p.glow, number(stdin));
      check(p.fill, number(stdin));
      spring++;
    } else if (c == 'F') {
      double count = number(stdin), duration = number(stdin), t = number(stdin);
      if (count < 1 || count > SL_FLAME_MAX || trunc(count) != count)
        fail("flame length");
      double widths[SL_FLAME_MAX];
      for (int i = 0; i < count; i++)
        widths[i] = (i + 3) / 10.;
      struct sl_flame_state f;
      sl_bloom_flame((int)count, widths, 21, 21 + duration, t, &f);
      const double *fields[] = {f.scale, f.x_em, f.y_em, f.glow};
      for (int k = 0; k < 4; ++k)
        for (int i = 0; i < count; ++i)
          check(fields[k][i], number(stdin));
      flame++;
    } else if (c == 'W') {
      double t = number(stdin), edges[4], fade = SL_BLOOM_SWEEP_FADE_EM * 32;
      struct sl_sweep_span spans[] = {
          {.x = 0, .w = 15, .row_start = true, .start_ms = 0, .end_ms = 120},
          {.x = 18, .w = 36, .start_ms = 100, .end_ms = 290},
          {.x = 58, .w = 44, .row_end = true, .start_ms = 290, .end_ms = 1500},
          {.x = 102,
           .w = 64,
           .row_start = true,
           .row_end = true,
           .start_ms = 1600,
           .end_ms = 3300}};
      int letters[] = {1, 6, 4, 7};
      for (int i = 0; i < 4; i++)
        spans[i].reach =
            sl_bloom_sweep_reach(i >= 2, spans[i].row_end, letters[i]);
      sl_bloom_sweep_update(4, spans, fade, t, edges);
      for (int i = 0; i < 4; i++)
        check(
            sl_bloom_sweep_gradient_pos(edges[i], spans[i].x, spans[i].w, fade),
            number(stdin));
      sweep++;
    } else if (c == 'D') {
      double t = number(stdin);
      for (int i = 0; i < 3; ++i) {
        struct sl_bloom_dot_state d;
        sl_bloom_dot_eval(i, 3, 0, 6000, t, &d);
        if (!i) {
          check(d.group_scale, number(stdin));
          check(d.group_opacity, number(stdin));
        }
        check(d.opacity, number(stdin));
      }
      dots++;
    } else
      fail("motion tag");
  }
  if (!spring || !flame || !sweep || !dots)
    fail("motion coverage");
  printf("%d springs, %d letter waves, %d sweeps, %d dot groups. ", spring,
         flame, sweep, dots);
}

// Compare all simultaneous states, not just the first active line.
static void voices(FILE *layout) {
  enum { MAX_ROWS = 1024 };
  struct sl_scroll_line lines[MAX_ROWS];
  bool open[MAX_ROWS] = {false};
  int n = 0;
  for (int c; (c = tag(layout)) != EOF;) {
    if (n >= MAX_ROWS)
      fail("too many rows");
    struct sl_scroll_line *l = &lines[n++];
    int words, bg, dot;
    if (c != 'L' || fscanf(layout, "%lf%lf%d%d%d", &l->start_ms, &l->end_ms,
                           &words, &bg, &dot) != 5)
      fail("verse");
    l->is_bg = bg;
    l->is_dot = dot;
    l->lead_word_start_ms = l->start_ms;
    for (int w = 0; w < words; ++w) {
      double a, b;
      int chars;
      if (tag(layout) != 'W' || fscanf(layout, "%lf%lf%d", &a, &b, &chars) != 3)
        fail("word");
      if (!w)
        l->lead_word_start_ms = fmax(l->start_ms, a);
      for (int i = 0; i < chars; i++)
        if (tag(layout) != 'C' || fscanf(layout, "%lf%lf", &a, &b) != 2)
          fail("letter");
    }
  }
  int moving, target, focus, row, frames = 0;
  double ms, blur;
  char states[MAX_ROWS + 1];
  while (scanf("%lf%d%d%d%d%lf%1024s", &ms, &moving, &target, &focus, &row,
               &blur, states) == 7) {
    if (row < 0 || row >= n || strlen(states) != (size_t)n)
      fail("rows");
    int anchor = sl_blur_focus(lines, n, ms, -1);
    check(anchor, focus);
    check(sl_pick_scroll_line(lines, n, ms), target);
    int lead = SL_NOT_SUNG;
    for (int i = 0; i < n; ++i) {
      int state = sl_state_at(ms, lines[i].start_ms, lines[i].end_ms);
      check(state, states[i] - '0');
      if (!lines[i].is_bg)
        lead = state;
      else {
        open[i] = sl_background_open(lead, state, open[i], moving);
        check(open[i], number(stdin));
      }
      if (i == row)
        check(anchor < 0 || state == SL_ACTIVE
                  ? 0
                  : sl_spring_blur_px(abs(i - anchor)),
              blur);
    }
    frames++;
  }
  if (!feof(stdin) || !frames)
    fail("voice frames");
  printf("%d rows, %d voice/scroll frames. ", n, frames);
}

int main(int argc, char **argv) {
  if (argc == 3 && (!strcmp(argv[1], "layout") || !strcmp(argv[1], "voices") ||
                    !strcmp(argv[1], "static"))) {
    FILE *actual = open_input(argv[2]);
    if (!strcmp(argv[1], "voices"))
      voices(actual);
    else
      layout(actual, !strcmp(argv[1], "static"));
    fclose(actual);
  } else if (argc == 2 && !strcmp(argv[1], "motion"))
    motion();
  else
    fail("arguments");
  flush();
  printf("%zu comparisons, max error %.9g, %d mismatches\n", total, worst, bad);
  return !total || bad != 0;
}
