#include "provider.h"
#include <assert.h>
#include <string.h>
int main(void) {
  Lyrics *rich = ttml_parse(
      "<tt><body><p begin='0:01.125' end='2s'><span begin='0:01.125' "
      "end='1.625s'>Moon</span> glow</p></body></tt>");
  assert(rich && rich->lines[0].time == 1125000 &&
         rich->lines[0].words[0].end == 1625000);
  assert(!strcmp(rich->lines[0].text, "Moon glow"));
  lyrics_free(rich);
  assert(!ttml_parse("<!DOCTYPE tt><tt/>"));
  Lyrics *d = lyrics_parse("[offset:10]\n[01:00.25]later\n[00:00.50]<00:00.500>"
                           "Moon <00:01.125>rises\n");
  assert(d && d->count == 2 && lyrics_at(d, 489999) == -1 &&
         lyrics_at(d, 490000) == 0 && lyrics_at(d, 60240000) == 1);
  assert(!strcmp(d->lines[0].text, "Moon rises") &&
         lyrics_highlight(&d->lines[0], 600000) == 5);
  lyrics_free(d);
  assert(!lyrics_parse("[10:99]invalid"));
  const char response[] = "{\"trackName\":\"Moon\",\"artistName\":\"Test\","
                          "\"duration\":20,\"syncedLyrics\":\"[00:01.1]Test\"}";
  State s = {.duration_us = 20000000, .artist = "Test", .title = "Moon"};
  d = lrclib_decode(response, strlen(response), &s);
  assert(d && d->lines[0].time == 1100000);
  lyrics_free(d);
  s.duration_us = 30000000;
  assert(!lrclib_decode(response, strlen(response), &s));
  return 0;
}
