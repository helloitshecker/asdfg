#pragma once
#include "player.h"
#include <stddef.h>
typedef struct {
  int64_t time;
  size_t byte;
  int64_t end;
  size_t end_byte;
} Cue;
typedef struct {
  int64_t time;
  char *text;
  Cue *words;
  size_t count;
  int64_t end;
} Line;
typedef struct {
  Line *lines;
  size_t count;
  int64_t offset;
  bool synced;
  char credit[128], song_url[160], curator_url[192];
} Lyrics;
Lyrics *lyrics_parse(const char *source);
Lyrics *ttml_parse(const char *source);
void lyrics_free(Lyrics *doc);
int lyrics_at(const Lyrics *doc, int64_t us);
size_t lyrics_highlight(const Line *line, int64_t us);
typedef struct Fetcher Fetcher;
Fetcher *fetcher_new(void);
void fetcher_request(Fetcher *f, const State *s);
int fetcher_fd(Fetcher *f);
void fetcher_update(Fetcher *f, State *s);
void fetcher_free(Fetcher *f);
