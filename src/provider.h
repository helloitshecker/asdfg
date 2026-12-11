#pragma once
#include "lyrics.h"
#include <sqlite3.h>
#include <stdatomic.h>
#include <time.h>
typedef struct {
  const atomic_uint *generation;
  unsigned expected;
  time_t next_request;
  sqlite3 *cache;
  bool cache_positive;
} ProviderContext;
typedef Lyrics *(*DecodeResult)(const char *, size_t, const State *);
Lyrics *provider_get(ProviderContext *, const State *, const char *base,
                     const char *title_key, const char *artist_key,
                     const char *album_key, const char *duration_key,
                     DecodeResult);
Lyrics *better_lookup(ProviderContext *, const State *);
Lyrics *unison_lookup(ProviderContext *, const State *);
Lyrics *lrclib_lookup(ProviderContext *context, const State *s);
Lyrics *lrclib_decode(const char *body, size_t size, const State *s);
