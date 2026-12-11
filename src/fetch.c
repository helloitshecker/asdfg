#include "paths.h"
#include "provider.h"
#include <curl/curl.h>
#include <fcntl.h>
#include <libavformat/avformat.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>
struct Fetcher {
  pthread_mutex_t lock;
  pthread_cond_t changed;
  pthread_t worker;
  atomic_uint generation;
  bool stop;
  State request;
  int notify;
  Lyrics *pending, *active;
  char source[48], active_source[48];
};
static Lyrics *sidecar(const char *path, const char *ext) {
  char file[PATH_MAX];
  const char *dot = strrchr(path, '.'), *slash = strrchr(path, '/');
  size_t n =
      dot && (!slash || dot > slash) ? (size_t)(dot - path) : strlen(path);
  if (snprintf(file, sizeof(file), "%.*s%s", (int)n, path, ext) >=
      (int)sizeof(file))
    return NULL;
  int fd = open(file, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0)
    return NULL;
  struct stat st;
  Lyrics *d = NULL;
  if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 &&
      st.st_size <= 1024 * 1024) {
    char *text = malloc(st.st_size + 1);
    if (text && read(fd, text, st.st_size) == st.st_size) {
      text[st.st_size] = 0;
      d = !strcmp(ext, ".ttml") ? ttml_parse(text) : lyrics_parse(text);
    }
    free(text);
  }
  close(fd);
  return d;
}
static Lyrics *embedded(const char *path) {
  AVFormatContext *f = NULL;
  AVDictionary *opts = NULL;
  av_dict_set(&opts, "protocol_whitelist", "file", 0);
  av_dict_set(&opts, "format_whitelist",
              "flac,wav,mp3,aac,ogg,aiff,mov,matroska,asf,ape,wv,tta,au,ac3",
              0);
  Lyrics *d = NULL;
  if (avformat_open_input(&f, path, NULL, &opts) >= 0) {
    AVDictionaryEntry *e =
        av_dict_get(f->metadata, "lyrics", NULL, AV_DICT_IGNORE_SUFFIX);
    if (e)
      d = lyrics_parse(e->value);
  }
  av_dict_free(&opts);
  avformat_close_input(&f);
  return d;
}
static void *retrieve(void *data) {
  Fetcher *f = data;
  ProviderContext ctx = {.generation = &f->generation};
  ProviderContext providers[3] = {ctx, ctx, ctx};
  char cache_path[PATH_MAX];
  sqlite3 *cache = NULL;
  if (app_path(CACHE_HOME, "lyrics.sqlite3", true, cache_path) == 0 &&
      sqlite3_open(cache_path, &cache) == SQLITE_OK &&
      sqlite3_exec(cache,
                   "CREATE TABLE IF NOT EXISTS responses(url TEXT PRIMARY "
                   "KEY,body BLOB,expires INTEGER NOT NULL)",
                   NULL, NULL, NULL) == SQLITE_OK) {
    for (int i = 0; i < 3; i++)
      providers[i].cache = cache;
    providers[1].cache_positive =
        true; // Unison explicitly permits local caching.
  }
  pthread_mutex_lock(&f->lock);
  while (!f->stop) {
    if (ctx.expected == atomic_load(&f->generation)) {
      pthread_cond_wait(&f->changed, &f->lock);
      continue;
    }
    ctx.expected = atomic_load(&f->generation);
    State request = f->request;
    pthread_mutex_unlock(&f->lock);
    Lyrics *d = NULL;
    const char *source = "Local lyrics";
    if (*request.track) {
      d = sidecar(request.track, ".edited.lrc");
      if (!d)
        d = sidecar(request.track, ".lrc");
      if (!d)
        d = sidecar(request.track, ".ttml");
      if (!d)
        d = sidecar(request.track, ".txt");
      if (!d) {
        source = "Embedded lyrics";
        d = embedded(request.track);
      }
      if (!d) {
        const char *names[] = {"LRCLIB", "Unison", "Better Lyrics"};
        Lyrics *(*lookup[])(ProviderContext *, const State *) = {
            lrclib_lookup, unison_lookup, better_lookup};
        int best = -1;
        for (int i = 0; i < 3 && ctx.expected == atomic_load(&f->generation);
             i++) {
          providers[i].expected = ctx.expected;
          Lyrics *candidate = lookup[i](&providers[i], &request);
          if (!candidate)
            continue;
          int score = candidate->synced ? 10 : 0;
          for (size_t k = 0; k < candidate->count; k++)
            if (candidate->lines[k].count) {
              score += 20;
              break;
            }
          if (score > best) {
            best = score;
            lyrics_free(d);
            d = candidate;
            source = names[i];
          } else
            lyrics_free(candidate);
        }
      }
    }
    pthread_mutex_lock(&f->lock);
    if (ctx.expected == atomic_load(&f->generation)) {
      lyrics_free(f->pending);
      f->pending = d;
      snprintf(f->source, sizeof(f->source), "%s",
               d ? source : "No lyrics available");
      eventfd_write(f->notify, 1);
    } else
      lyrics_free(d);
  }
  pthread_mutex_unlock(&f->lock);
  sqlite3_close(cache);
  return NULL;
}
Fetcher *fetcher_new(void) {
  if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
    return NULL;
  Fetcher *f = calloc(1, sizeof(*f));
  if (!f)
    return NULL;
  f->notify = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (f->notify < 0 || pthread_mutex_init(&f->lock, NULL) ||
      pthread_cond_init(&f->changed, NULL) ||
      pthread_create(&f->worker, NULL, retrieve, f)) {
    if (f->notify >= 0)
      close(f->notify);
    free(f);
    return NULL;
  }
  return f;
}
int fetcher_fd(Fetcher *f) { return f->notify; }
void fetcher_request(Fetcher *f, const State *s) {
  pthread_mutex_lock(&f->lock);
  f->request = *s;
  atomic_fetch_add(&f->generation, 1);
  lyrics_free(f->pending);
  f->pending = NULL;
  lyrics_free(f->active);
  f->active = NULL;
  eventfd_t ignored;
  eventfd_read(f->notify, &ignored);
  strcpy(f->active_source, "Looking for lyrics…");
  pthread_cond_signal(&f->changed);
  pthread_mutex_unlock(&f->lock);
}
void fetcher_update(Fetcher *f, State *s) {
  eventfd_t value;
  pthread_mutex_lock(&f->lock);
  if (!eventfd_read(f->notify, &value)) {
    lyrics_free(f->active);
    f->active = f->pending;
    f->pending = NULL;
    strcpy(f->active_source, f->source);
  }
  pthread_mutex_unlock(&f->lock);
  Lyrics *d = f->active;
  snprintf(s->credit, sizeof(s->credit), "%s", d ? d->credit : "");
  snprintf(s->song_url, sizeof(s->song_url), "%s", d ? d->song_url : "");
  snprintf(s->curator_url, sizeof(s->curator_url), "%s",
           d ? d->curator_url : "");
  snprintf(s->source, sizeof(s->source), "%s", f->active_source);
  int64_t position = s->position_us + (int64_t)s->offset_ms * 1000;
  int line = lyrics_at(d, position);
  if (d && !d->synced)
    line = 0;
  for (int i = 0; i < 3; i++) {
    int n = line + i - 1;
    snprintf(s->lyric[i], sizeof(s->lyric[i]), "%s",
             d && n >= 0 && (size_t)n < d->count ? d->lines[n].text : "");
  }
  s->lit = d && line >= 0
               ? (int)lyrics_highlight(&d->lines[line], position + d->offset)
               : 0;
}
void fetcher_free(Fetcher *f) {
  pthread_mutex_lock(&f->lock);
  f->stop = true;
  atomic_fetch_add(&f->generation, 1);
  pthread_cond_signal(&f->changed);
  pthread_mutex_unlock(&f->lock);
  pthread_join(f->worker, NULL);
  lyrics_free(f->pending);
  lyrics_free(f->active);
  close(f->notify);
  pthread_cond_destroy(&f->changed);
  pthread_mutex_destroy(&f->lock);
  free(f);
  curl_global_cleanup();
}
