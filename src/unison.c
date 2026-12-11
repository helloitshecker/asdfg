#include "provider.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <yyjson.h>
static bool identifier(const char *id, size_t max) {
  if (!id || !*id || strlen(id) > max)
    return false;
  for (; *id; id++)
    if (!isalnum((unsigned char)*id) && *id != '-' && *id != '_')
      return false;
  return true;
}
static Lyrics *decode(const char *body, size_t size, const State *s) {
  yyjson_doc *json = yyjson_read(body, size, 0);
  if (!json)
    return NULL;
  yyjson_val *record = yyjson_obj_get(yyjson_doc_get_root(json), "data"),
             *person = yyjson_obj_get(record, "submitter");
  const char *name = yyjson_get_str(yyjson_obj_get(person, "displayName")),
             *id = yyjson_get_str(yyjson_obj_get(person, "keyId")),
             *video = yyjson_get_str(yyjson_obj_get(record, "videoId")),
             *song = yyjson_get_str(yyjson_obj_get(record, "song")),
             *fmt = yyjson_get_str(yyjson_obj_get(record, "format")),
             *text = yyjson_get_str(yyjson_obj_get(record, "lyrics"));
  Lyrics *d = NULL;
  if (name && identifier(id, 72) && identifier(video, 24) && song &&
      !strcasecmp(song, s->title) && fmt && text) {
    if (!strcmp(fmt, "ttml"))
      d = ttml_parse(text);
    else if (!strcmp(fmt, "lrc") || !strcmp(fmt, "plain"))
      d = lyrics_parse(text);
    if (d) {
      snprintf(d->credit, sizeof(d->credit), "Lyrics from Unison · %s", name);
      snprintf(d->song_url, sizeof(d->song_url),
               "https://unison.betterlyrics.org/song/%s", video);
      snprintf(d->curator_url, sizeof(d->curator_url),
               "https://unison.betterlyrics.org/curator/%s", id);
    }
  }
  yyjson_doc_free(json);
  return d;
}
Lyrics *unison_lookup(ProviderContext *c, const State *s) {
  return provider_get(c, s, "https://unison.betterlyrics.org/lyrics", "song",
                      "artist", "album", "duration", decode);
}
