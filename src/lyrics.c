#include "lyrics.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool stamp(const char **cursor, char open, char close, int64_t *us) {
  const char *p = *cursor;
  if (*p++ != open || !isdigit((unsigned char)*p))
    return false;
  unsigned minutes = 0;
  while (isdigit((unsigned char)*p)) {
    if (minutes > 10000)
      return false;
    minutes = minutes * 10 + (*p++ - '0');
  }
  if (*p++ != ':' || !isdigit((unsigned char)p[0]) ||
      !isdigit((unsigned char)p[1]))
    return false;
  int sec = (p[0] - '0') * 10 + p[1] - '0';
  p += 2;
  if (sec >= 60)
    return false;
  int frac = 0;
  if (*p == '.') {
    ++p;
    if (!isdigit((unsigned char)*p))
      return false;
    for (int mult = 100000; isdigit((unsigned char)*p); p++, mult /= 10)
      frac += mult * (*p - '0');
  }
  if (*p++ != close)
    return false;
  *cursor = p;
  *us = ((int64_t)minutes * 60 + sec) * 1000000 + frac;
  return true;
}
static bool append(Lyrics *d, const char *p, int64_t time) {
  if (d->count >= 8192 || strlen(p) > 16384)
    return true;
  Line *lines = realloc(d->lines, (d->count + 1) * sizeof(*lines));
  if (!lines)
    return false;
  d->lines = lines;
  Line *line = &lines[d->count++];
  *line = (Line){.time = time, .text = malloc(strlen(p) + 1)};
  if (!line->text)
    return false;
  size_t len = 0;
  while (*p) {
    int64_t word;
    if (stamp(&p, '<', '>', &word)) {
      if (line->count && word < line->words[line->count - 1].time)
        continue;
      Cue *c = realloc(line->words, (line->count + 1) * sizeof(*c));
      if (!c)
        return false;
      line->words = c;
      c[line->count++] = (Cue){.time = word, .byte = len};
    } else
      line->text[len++] = *p++;
  }
  line->text[len] = 0;
  return true;
}
static int order(const void *a, const void *b) {
  const Line *x = a, *y = b;
  return (x->time > y->time) - (x->time < y->time);
}
Lyrics *lyrics_parse(const char *source) {
  if (!source || strlen(source) > 1024 * 1024)
    return NULL;
  Lyrics *d = calloc(1, sizeof(*d));
  char *copy = strdup(source);
  if (!d || !copy)
    goto fail;
  char *rest = copy, *row;
  while ((row = strsep(&rest, "\n"))) {
    row[strcspn(row, "\r")] = 0;
    if (!*row)
      continue;
    if (!strncmp(row, "[offset:", 8)) {
      char *end;
      long ms = strtol(row + 8, &end, 10);
      if (!strcmp(end, "]") && ms >= -3600000 && ms <= 3600000)
        d->offset = ms * 1000;
      continue;
    }
    const char *p = row;
    int64_t times[32];
    size_t n = 0;
    while (n < 32 && stamp(&p, '[', ']', &times[n]))
      n++;
    if (n) {
      d->synced = true;
      for (size_t i = 0; i < n; i++)
        if (!append(d, p, times[i]))
          goto fail;
    } else if (*p != '[' && !append(d, p, -1))
      goto fail;
  }
  if (!d->count)
    goto fail;
  if (d->synced)
    qsort(d->lines, d->count, sizeof(*d->lines), order);
  free(copy);
  return d;
fail:
  free(copy);
  lyrics_free(d);
  return NULL;
}
void lyrics_free(Lyrics *d) {
  if (!d)
    return;
  for (size_t i = 0; i < d->count; i++) {
    free(d->lines[i].text);
    free(d->lines[i].words);
  }
  free(d->lines);
  free(d);
}
int lyrics_at(const Lyrics *d, int64_t us) {
  if (!d || !d->synced)
    return -1;
  us += d->offset;
  size_t lo = 0, hi = d->count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (d->lines[mid].time <= us)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo && d->lines[lo - 1].time >= 0 ? (int)lo - 1 : -1;
}
size_t lyrics_highlight(const Line *l, int64_t us) {
  size_t i = 0;
  while (i < l->count && l->words[i].time <= us)
    i++;
  if (!i)
    return 0;
  Cue cue = l->words[i - 1];
  size_t limit = i < l->count ? l->words[i].byte : strlen(l->text);
  if (cue.end > cue.time && us < cue.end) {
    if (cue.end_byte >= cue.byte && cue.end_byte < limit)
      limit = cue.end_byte;
    size_t byte =
        cue.byte + (size_t)((limit - cue.byte) *
                            ((us - cue.time) / (double)(cue.end - cue.time)));
    while (byte > cue.byte && ((unsigned char)l->text[byte] & 0xc0) == 0x80)
      --byte;
    return byte;
  }
  return limit;
}
