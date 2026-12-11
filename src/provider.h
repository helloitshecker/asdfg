#pragma once
#include "lyrics.h"
#include <stdatomic.h>
#include <time.h>
typedef struct {
  const atomic_uint *generation;
  unsigned expected;
  time_t next_request;
} ProviderContext;
Lyrics *lrclib_lookup(ProviderContext *context, const State *s);
Lyrics *lrclib_decode(const char *body, size_t size, const State *s);
