#include "provider.h"
#include <yyjson.h>
static Lyrics *decode(const char *body, size_t size, const State *s) {
  (void)s;
  yyjson_doc *json = yyjson_read(body, size, 0);
  if (!json)
    return NULL;
  const char *text =
      yyjson_get_str(yyjson_obj_get(yyjson_doc_get_root(json), "ttml"));
  Lyrics *d = ttml_parse(text);
  yyjson_doc_free(json);
  return d;
}
Lyrics *better_lookup(ProviderContext *c, const State *s) {
  return provider_get(c, s, "https://api.betterlyrics.org/getLyrics", "s", "a",
                      "al", "d", decode);
}
