#include "provider.h"
#include <curl/curl.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

typedef struct {
  char *body;
  size_t size;
} Response;
static size_t collect(char *data, size_t size, size_t count, void *user) {
  Response *r = user;
  size_t n = size * count;
  if (n > 1024 * 1024 - r->size)
    return 0;
  char *next = realloc(r->body, r->size + n + 1);
  if (!next)
    return 0;
  r->body = next;
  memcpy(next + r->size, data, n);
  r->size += n;
  next[r->size] = 0;
  return n;
}
static int obsolete(void *data, curl_off_t total, curl_off_t now, curl_off_t up,
                    curl_off_t sent) {
  (void)total;
  (void)now;
  (void)up;
  (void)sent;
  ProviderContext *ctx = data;
  return atomic_load(ctx->generation) != ctx->expected;
}
Lyrics *lrclib_decode(const char *body, size_t size, const State *s) {
  yyjson_doc *json = yyjson_read(body, size, 0);
  if (!json)
    return NULL;
  yyjson_val *o = yyjson_doc_get_root(json);
  const char *title = yyjson_get_str(yyjson_obj_get(o, "trackName")),
             *artist = yyjson_get_str(yyjson_obj_get(o, "artistName"));
  Lyrics *d = NULL;
  if (title && artist && !strcasecmp(s->title, title) &&
      !strcasecmp(s->artist, artist) &&
      fabs(yyjson_get_num(yyjson_obj_get(o, "duration")) -
           s->duration_us / 1e6) <= 2.5) {
    d = lyrics_parse(yyjson_get_str(yyjson_obj_get(o, "syncedLyrics")));
    if (!d)
      d = lyrics_parse(yyjson_get_str(yyjson_obj_get(o, "plainLyrics")));
  }
  yyjson_doc_free(json);
  return d;
}
Lyrics *provider_get(ProviderContext *ctx, const State *s, const char *base,
                     const char *title_key, const char *artist_key,
                     const char *album_key, const char *duration_key,
                     DecodeResult decode) {
  if (!*s->title || !*s->artist)
    return NULL;
  CURL *c = curl_easy_init();
  if (!c)
    return NULL;
  char *t = curl_easy_escape(c, s->title, 0),
       *a = curl_easy_escape(c, s->artist, 0),
       *b = curl_easy_escape(c, s->album, 0);
  Lyrics *d = NULL;
  Response r = {0};
  if (t && a && b) {
    char url[4096];
    snprintf(url, sizeof(url), "%s?%s=%s&%s=%s&%s=%s&%s=%lld", base, title_key,
             t, artist_key, a, album_key, b, duration_key,
             (long long)(s->duration_us / 1000000));
    sqlite3_stmt *q = NULL;
    if (ctx->cache &&
        sqlite3_prepare_v2(
            ctx->cache,
            "SELECT body FROM responses WHERE url=? AND expires>unixepoch()",
            -1, &q, NULL) == SQLITE_OK) {
      sqlite3_bind_text(q, 1, url, -1, SQLITE_STATIC);
      bool hit = sqlite3_step(q) == SQLITE_ROW;
      if (hit && sqlite3_column_bytes(q, 0) > 0)
        d = decode(sqlite3_column_blob(q, 0), sqlite3_column_bytes(q, 0), s);
      sqlite3_finalize(q);
      if (hit)
        goto done;
    }
    if (time(NULL) < ctx->next_request)
      goto done;
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_USERAGENT,
                     "asdfg/0.1 (https://github.com/helloitshecker/asdfg)");
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT_MS, 2000L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT_MS, 5500L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &r);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, obsolete);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, ctx);
    ctx->next_request = time(NULL) + 1;
    if (curl_easy_perform(c) == CURLE_OK) {
      long status;
      char *mime = NULL;
      curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
      curl_easy_getinfo(c, CURLINFO_CONTENT_TYPE, &mime);
      if (status == 200 && mime && !strncasecmp(mime, "application/json", 16))
        d = decode(r.body, r.size, s);
      if (status == 429 || status == 503) {
        curl_off_t delay = 0;
        curl_easy_getinfo(c, CURLINFO_RETRY_AFTER, &delay);
        ctx->next_request =
            time(NULL) + (delay > 0 && delay < INT_MAX ? delay : 60);
      }
      if (ctx->cache && (status == 404 || (d && ctx->cache_positive))) {
        sqlite3_exec(ctx->cache,
                     "DELETE FROM responses WHERE expires<=unixepoch() OR "
                     "rowid IN(SELECT rowid FROM responses ORDER BY expires "
                     "DESC LIMIT -1 OFFSET 63)",
                     NULL, NULL, NULL);
        if (sqlite3_prepare_v2(
                ctx->cache,
                "INSERT OR REPLACE INTO responses VALUES(?,?,unixepoch()+?)",
                -1, &q, NULL) == SQLITE_OK) {
          sqlite3_bind_text(q, 1, url, -1, SQLITE_STATIC);
          if (d)
            sqlite3_bind_blob(q, 2, r.body, (int)r.size, SQLITE_STATIC);
          sqlite3_bind_int(q, 3, d ? 86400 : 3600);
          sqlite3_step(q);
          sqlite3_finalize(q);
        }
      }
    }
  }
done:
  free(r.body);
  curl_free(t);
  curl_free(a);
  curl_free(b);
  curl_easy_cleanup(c);
  return d;
}
Lyrics *lrclib_lookup(ProviderContext *c, const State *s) {
  return provider_get(c, s, "https://lrclib.net/api/get", "track_name",
                      "artist_name", "album_name", "duration", lrclib_decode);
}
