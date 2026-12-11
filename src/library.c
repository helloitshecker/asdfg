#include "library.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libavformat/avformat.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

static int sql(sqlite3 *db, const char *text) {
  return sqlite3_exec(db, text, NULL, NULL, NULL) == SQLITE_OK ? 0 : -1;
}
static sqlite3_stmt *query(sqlite3 *db, const char *text) {
  sqlite3_stmt *s = NULL;
  if (sqlite3_prepare_v2(db, text, -1, &s, NULL) != SQLITE_OK)
    return NULL;
  return s;
}
static void copy_column(sqlite3_stmt *s, int col, char *out, size_t n) {
  const unsigned char *v = sqlite3_column_text(s, col);
  snprintf(out, n, "%s", v ? (const char *)v : "");
}
static int mkdirs(char *path) {
  for (char *p = path + 1;; p++)
    if (!*p || *p == '/') {
      char end = *p;
      *p = 0;
      int ret = mkdir(path, 0700);
      *p = end;
      if (ret < 0 && errno != EEXIST)
        return -1;
      if (!end)
        return 0;
    }
}
int library_open(Library *l, State *s) {
  const char *base = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
  char dir[PATH_MAX];
  if (base && *base != '/')
    base = NULL;
  if (!base && (!home || *home != '/'))
    return -1;
  if (snprintf(dir, sizeof(dir), "%s/%sasdfg", base ? base : home,
               base ? "" : ".local/share/") >= (int)sizeof(dir) ||
      mkdirs(dir) < 0 ||
      snprintf(l->file, sizeof(l->file), "%s/library.sqlite3", dir) >=
          (int)sizeof(l->file))
    return -1;
  if (sqlite3_open(l->file, &l->db) != SQLITE_OK)
    return -1;
  sqlite3_busy_timeout(l->db, 2000);
  sqlite3_stmt *version = query(l->db, "pragma user_version");
  bool compatible = sqlite3_step(version) == SQLITE_ROW &&
                    sqlite3_column_int(version, 0) <= 1;
  sqlite3_finalize(version);
  if (!compatible)
    return -1;
  if (sql(l->db,
          "PRAGMA journal_mode=WAL; BEGIN; CREATE TABLE IF NOT EXISTS "
          "tracks(id INTEGER PRIMARY KEY,path TEXT UNIQUE NOT NULL,title "
          "TEXT,artist TEXT,album TEXT,mtime INTEGER,size INTEGER);"
          "CREATE VIRTUAL TABLE IF NOT EXISTS search USING "
          "fts5(title,artist,album);"
          "CREATE TRIGGER IF NOT EXISTS ti AFTER INSERT ON tracks BEGIN INSERT "
          "INTO search(rowid,title,artist,album) "
          "VALUES(new.id,new.title,new.artist,new.album); END;"
          "CREATE TRIGGER IF NOT EXISTS tu AFTER UPDATE ON tracks BEGIN DELETE "
          "FROM search WHERE rowid=old.id; INSERT INTO "
          "search(rowid,title,artist,album) "
          "VALUES(new.id,new.title,new.artist,new.album); END;"
          "CREATE TRIGGER IF NOT EXISTS td AFTER DELETE ON tracks BEGIN DELETE "
          "FROM search WHERE rowid=old.id; END;"
          "CREATE TABLE IF NOT EXISTS queue(id INTEGER PRIMARY KEY,path TEXT "
          "NOT NULL);"
          "CREATE TABLE IF NOT EXISTS session(id INTEGER PRIMARY KEY,track "
          "TEXT,title TEXT,artist TEXT,album TEXT,pos INTEGER,duration "
          "INTEGER,volume INTEGER,cursor INTEGER);"
          "CREATE TABLE IF NOT EXISTS equalizer(slot INTEGER PRIMARY KEY,hz "
          "REAL,gain REAL,q REAL,type INTEGER,preamp REAL,bypass INTEGER);"
          "CREATE TABLE IF NOT EXISTS roots(path TEXT PRIMARY KEY);"
          "CREATE TABLE IF NOT EXISTS playlists(id INTEGER PRIMARY KEY,name "
          "TEXT UNIQUE NOT NULL);"
          "CREATE TABLE IF NOT EXISTS playlist_tracks(playlist INTEGER NOT "
          "NULL,track INTEGER NOT NULL,position INTEGER NOT NULL DEFAULT 0,"
          "PRIMARY KEY(playlist,track));"
          "CREATE TABLE IF NOT EXISTS preferences(id INTEGER PRIMARY "
          "KEY,shuffle INTEGER,repeat INTEGER,device TEXT,replaygain "
          "INTEGER,resampler INTEGER,reduced INTEGER,visualize "
          "INTEGER,offset_ms INTEGER);"
          "PRAGMA user_version=1; COMMIT;") < 0)
    return -1;
  // Additive migrations keep existing catalogues usable.
  sqlite3_stmt *columns = NULL;
  if (sqlite3_prepare_v2(l->db,
                         "SELECT favourite,plays,last_played FROM "
                         "tracks LIMIT 1",
                         -1, &columns, NULL) != SQLITE_OK) {
    sqlite3_finalize(columns);
    if (sql(l->db, "BEGIN; ALTER TABLE tracks ADD COLUMN favourite INTEGER "
                   "NOT NULL DEFAULT 0; ALTER TABLE tracks ADD COLUMN plays "
                   "INTEGER NOT NULL DEFAULT 0; ALTER TABLE tracks ADD COLUMN "
                   "last_played INTEGER NOT NULL DEFAULT 0; COMMIT;") < 0)
      return -1;
  }
  sqlite3_finalize(columns);
  if (sql(l->db, "CREATE TABLE IF NOT EXISTS roots(path TEXT PRIMARY KEY)") < 0)
    return -1;
  l->inotify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  sqlite3_stmt *q =
      query(l->db, "SELECT path FROM roots ORDER BY path LIMIT 8");
  while (l->root_count < 8 && sqlite3_step(q) == SQLITE_ROW)
    copy_column(q, 0, l->roots[l->root_count++], PATH_MAX);
  sqlite3_finalize(q);
  q = query(l->db, "SELECT track,title,artist,album,pos,duration,volume,cursor "
                   "FROM session WHERE id=1");
  if (sqlite3_step(q) == SQLITE_ROW) {
    copy_column(q, 0, s->track, sizeof(s->track));
    copy_column(q, 1, s->title, sizeof(s->title));
    copy_column(q, 2, s->artist, sizeof(s->artist));
    copy_column(q, 3, s->album, sizeof(s->album));
    s->position_us = sqlite3_column_int64(q, 4);
    s->duration_us = sqlite3_column_int64(q, 5);
    s->volume = sqlite3_column_int(q, 6);
    l->cursor = sqlite3_column_int64(q, 7);
  }
  sqlite3_finalize(q);
  Equalizer eq = {0};
  q = query(l->db,
            "SELECT hz,gain,q,type,preamp,bypass FROM equalizer ORDER BY slot");
  while (eq.count < EQ_BANDS && sqlite3_step(q) == SQLITE_ROW) {
    eq.band[eq.count++] =
        (Band){sqlite3_column_double(q, 0), sqlite3_column_double(q, 1),
               sqlite3_column_double(q, 2), sqlite3_column_int(q, 3)};
    eq.preamp = sqlite3_column_double(q, 4);
    eq.bypass = sqlite3_column_int(q, 5);
  }
  sqlite3_finalize(q);
  if (eq.count && eq_valid(&eq))
    s->eq = eq;
  l->notify = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  q = query(l->db, "SELECT "
                   "shuffle,repeat,device,replaygain,resampler,reduced,"
                   "visualize,offset_ms FROM preferences WHERE id=1");
  if (sqlite3_step(q) == SQLITE_ROW) {
    s->shuffle = sqlite3_column_int(q, 0);
    s->repeat = sqlite3_column_int(q, 1);
    copy_column(q, 2, s->device, sizeof(s->device));
    s->replaygain = sqlite3_column_int(q, 3);
    s->resampler = sqlite3_column_int(q, 4);
    s->reduced_motion = sqlite3_column_int(q, 5);
    s->visualize = sqlite3_column_int(q, 6);
    s->offset_ms = sqlite3_column_int(q, 7);
  }
  sqlite3_finalize(q);
  return l->notify < 0 ? -1 : 0;
}
void library_close(Library *l, const State *s) {
  atomic_store(&l->cancel, true);
  if (l->scanning)
    pthread_join(l->worker, NULL);
  sqlite3_stmt *q =
      query(l->db, "INSERT OR REPLACE INTO session VALUES(1,?,?,?,?,?,?,?,?)");
  sqlite3_bind_text(q, 1, s->track, -1, SQLITE_STATIC);
  sqlite3_bind_text(q, 2, s->title, -1, SQLITE_STATIC);
  sqlite3_bind_text(q, 3, s->artist, -1, SQLITE_STATIC);
  sqlite3_bind_text(q, 4, s->album, -1, SQLITE_STATIC);
  sqlite3_bind_int64(q, 5, s->position_us);
  sqlite3_bind_int64(q, 6, s->duration_us);
  sqlite3_bind_int(q, 7, s->volume);
  sqlite3_bind_int64(q, 8, l->cursor);
  if (sqlite3_step(q) != SQLITE_DONE)
    fprintf(stderr, "Session write: %s\n", sqlite3_errmsg(l->db));
  sqlite3_finalize(q);
  if (sql(l->db, "BEGIN IMMEDIATE; DELETE FROM equalizer") == 0) {
    q = query(l->db, "INSERT INTO equalizer VALUES(?,?,?,?,?,?,?)");
    bool ok = true;
    for (int i = 0; i < s->eq.count && ok; i++) {
      Band b = s->eq.band[i];
      sqlite3_bind_int(q, 1, i);
      sqlite3_bind_double(q, 2, b.hz);
      sqlite3_bind_double(q, 3, b.gain);
      sqlite3_bind_double(q, 4, b.q);
      sqlite3_bind_int(q, 5, b.type);
      sqlite3_bind_double(q, 6, s->eq.preamp);
      sqlite3_bind_int(q, 7, s->eq.bypass);
      ok = sqlite3_step(q) == SQLITE_DONE;
      sqlite3_reset(q);
    }
    sqlite3_finalize(q);
    sql(l->db, ok ? "COMMIT" : "ROLLBACK");
  }
  q = query(l->db,
            "INSERT OR REPLACE INTO preferences VALUES(1,?,?,?,?,?,?,?,?)");
  sqlite3_bind_int(q, 1, s->shuffle);
  sqlite3_bind_int(q, 2, s->repeat);
  sqlite3_bind_text(q, 3, s->device, -1, SQLITE_STATIC);
  sqlite3_bind_int(q, 4, s->replaygain);
  sqlite3_bind_int(q, 5, s->resampler);
  sqlite3_bind_int(q, 6, s->reduced_motion);
  sqlite3_bind_int(q, 7, s->visualize);
  sqlite3_bind_int(q, 8, s->offset_ms);
  if (sqlite3_step(q) != SQLITE_DONE)
    fprintf(stderr, "Could not persist playback preferences\n");
  sqlite3_finalize(q);
  sqlite3_close(l->db);
  close(l->notify);
  if (l->inotify >= 0)
    close(l->inotify);
}
static bool supported(const char *name) {
  const char *ext = strrchr(name, '.');
  if (!ext)
    return false;
  const char *types[] = {".mp3",  ".flac", ".ogg", ".opus", ".wav",
                         ".m4a",  ".mp4",  ".aac", ".alac", ".aif",
                         ".aiff", ".wv",   ".ape", ".wma"};
  for (size_t i = 0; i < sizeof(types) / sizeof(*types); i++)
    if (!strcasecmp(ext, types[i]))
      return true;
  return false;
}
static const char *tag(AVFormatContext *f, const char *key,
                       const char *fallback) {
  AVDictionaryEntry *entry = av_dict_get(f->metadata, key, NULL, 0);
  return entry ? entry->value : fallback;
}
static int index_file(sqlite3 *db, const char *path, const struct stat *st) {
  int64_t stamp =
      st->st_mtim.tv_sec * (int64_t)1000000000 + st->st_mtim.tv_nsec;
  sqlite3_stmt *q =
      query(db, "SELECT 1 FROM tracks WHERE path=? AND mtime=? AND size=?");
  sqlite3_bind_text(q, 1, path, -1, SQLITE_STATIC);
  sqlite3_bind_int64(q, 2, stamp);
  sqlite3_bind_int64(q, 3, st->st_size);
  bool same = sqlite3_step(q) == SQLITE_ROW;
  sqlite3_finalize(q);
  if (same)
    return 0;
  sqlite3_stmt *seen = query(db, "INSERT OR IGNORE INTO seen(path) VALUES(?)");
  if (seen) {
    sqlite3_bind_text(seen, 1, path, -1, SQLITE_STATIC);
    sqlite3_step(seen);
    sqlite3_finalize(seen);
  }
  AVFormatContext *f = NULL;
  AVDictionary *opts = NULL;
  av_dict_set(&opts, "protocol_whitelist", "file", 0);
  av_dict_set(&opts, "format_whitelist",
              "flac,wav,mp3,aac,ogg,aiff,mov,matroska,asf,ape,wv,tta,au,ac3",
              0);
  int ret = avformat_open_input(&f, path, NULL, &opts);
  av_dict_free(&opts);
  if (ret < 0)
    return 0;
  if (avformat_find_stream_info(f, NULL) < 0 ||
      av_find_best_stream(f, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0) < 0) {
    avformat_close_input(&f);
    return 0;
  }
  q = query(db, "INSERT INTO tracks(path,title,artist,album,mtime,size) "
                "VALUES(?,?,?,?,?,?) ON CONFLICT(path) DO UPDATE SET "
                "title=excluded.title,artist=excluded.artist,album=excluded."
                "album,mtime=excluded.mtime,size=excluded.size");
  sqlite3_bind_text(q, 1, path, -1, SQLITE_STATIC);
  sqlite3_bind_text(q, 2, tag(f, "title", strrchr(path, '/') + 1), -1,
                    SQLITE_STATIC);
  sqlite3_bind_text(q, 3, tag(f, "artist", ""), -1, SQLITE_STATIC);
  sqlite3_bind_text(q, 4, tag(f, "album", ""), -1, SQLITE_STATIC);
  sqlite3_bind_int64(q, 5, stamp);
  sqlite3_bind_int64(q, 6, st->st_size);
  ret = sqlite3_step(q);
  if (ret != SQLITE_DONE)
    fprintf(stderr, "Index %s: %s\n", path, sqlite3_errmsg(db));
  sqlite3_finalize(q);
  avformat_close_input(&f);
  return ret == SQLITE_DONE ? 0 : -1;
}
static int walk(Library *l, sqlite3 *db, const char *dir, unsigned depth) {
  if (depth >= 64)
    return 0;
  if (l->inotify >= 0)
    inotify_add_watch(l->inotify, dir,
                      IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
                          IN_CLOSE_WRITE | IN_ATTRIB | IN_ONLYDIR);
  DIR *d = opendir(dir);
  if (!d)
    return -1;
  struct dirent *de;
  int result = 0;
  while (!atomic_load(&l->cancel) && (de = readdir(d))) {
    if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
      continue;
    char path[PATH_MAX];
    struct stat st;
    if (snprintf(path, sizeof(path), "%s/%s", dir, de->d_name) >=
            (int)sizeof(path) ||
        lstat(path, &st) < 0)
      continue;
    if (S_ISDIR(st.st_mode)) {
      if (walk(l, db, path, depth + 1) < 0)
        result = -1;
    } else if (S_ISREG(st.st_mode) && supported(path) &&
               index_file(db, path, &st) < 0)
      result = -1;
  }
  closedir(d);
  return result;
}
static void *scan_thread(void *data) {
  Library *l = data;
  sqlite3 *db = NULL;
  int result = -1;
  if (sqlite3_open(l->file, &db) == SQLITE_OK) {
    sqlite3_busy_timeout(db, 2000);
    result = 0;
    sqlite3_exec(db, "CREATE TEMP TABLE seen(path TEXT PRIMARY KEY)", NULL,
                 NULL, NULL);
    for (int i = 0; i < l->scan_root_count && result == 0; i++) {
      sqlite3_exec(db, "DELETE FROM seen", NULL, NULL, NULL);
      result = walk(l, db, l->scan_roots[i], 0);
      sqlite3_stmt *count = query(db, "SELECT count(*) FROM seen");
      sqlite3_int64 seen_count = count && sqlite3_step(count) == SQLITE_ROW
                                     ? sqlite3_column_int64(count, 0)
                                     : 0;
      sqlite3_finalize(count);
      if (result == 0 && seen_count > 0) {
        sqlite3_stmt *prune = query(
            db, "DELETE FROM tracks WHERE substr(path,1,length(?1)+1)=?1||'/' "
                "AND path NOT IN (SELECT path FROM seen)");
        if (prune) {
          sqlite3_bind_text(prune, 1, l->scan_roots[i], -1, SQLITE_STATIC);
          sqlite3_step(prune);
          sqlite3_finalize(prune);
        }
      }
    }
  }
  sqlite3_close(db);
  eventfd_write(l->notify, result == 0 ? 1 : 2);
  return NULL;
}
int library_scan(Library *l, const char *dir, bool autoplay) {
  struct stat st;
  if (l->scanning || *dir != '/' || stat(dir, &st) < 0 || !S_ISDIR(st.st_mode))
    return -1;
  strcpy(l->root, dir);
  strcpy(l->scan_roots[0], dir);
  l->scan_root_count = 1;
  l->autoplay = autoplay;
  bool known = false;
  for (int i = 0; i < l->root_count; i++)
    known |= !strcmp(l->roots[i], dir);
  if (!known && l->root_count < 8) {
    strcpy(l->roots[l->root_count++], dir);
    sqlite3_stmt *q =
        query(l->db, "INSERT OR IGNORE INTO roots(path) VALUES(?)");
    if (q) {
      sqlite3_bind_text(q, 1, dir, -1, SQLITE_STATIC);
      sqlite3_step(q);
      sqlite3_finalize(q);
    }
  }
  if (pthread_create(&l->worker, NULL, scan_thread, l) != 0)
    return -1;
  l->scanning = true;
  return 0;
}
int library_finish(Library *l) {
  eventfd_t value;
  if (eventfd_read(l->notify, &value) < 0)
    return 0;
  pthread_join(l->worker, NULL);
  l->scanning = false;
  if (value != 1)
    return -1;
  if (!l->autoplay)
    return 0;
  if (sql(l->db, "BEGIN IMMEDIATE; DELETE FROM queue") < 0)
    return -1;
  sqlite3_stmt *q =
      query(l->db,
            "INSERT INTO queue(path) SELECT path FROM tracks WHERE "
            "substr(path,1,length(?1)+1)=?1||'/' ORDER BY path COLLATE NOCASE");
  sqlite3_bind_text(q, 1, l->root, -1, SQLITE_STATIC);
  bool ok = sqlite3_step(q) == SQLITE_DONE && sqlite3_changes(l->db) > 0;
  sqlite3_finalize(q);
  if (!ok || sql(l->db, "COMMIT") < 0) {
    sql(l->db, "ROLLBACK");
    return -1;
  }
  l->cursor = 0;
  return 1;
}
int library_rescan(Library *l) {
  if (l->scanning || l->root_count == 0)
    return -1;
  l->scan_root_count = l->root_count;
  memcpy(l->scan_roots, l->roots, sizeof(l->scan_roots));
  l->autoplay = false;
  if (pthread_create(&l->worker, NULL, scan_thread, l) != 0)
    return -1;
  l->scanning = true;
  return 0;
}
bool library_watch_drain(Library *l) {
  if (l->inotify < 0)
    return false;
  char buffer[8192] __attribute__((aligned(__alignof__(struct inotify_event))));
  bool changed = false;
  for (;;) {
    ssize_t n = read(l->inotify, buffer, sizeof(buffer));
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return changed;
    }
    if (!n)
      return changed;
    for (char *p = buffer; p < buffer + n;) {
      struct inotify_event *event = (struct inotify_event *)p;
      if (event->mask & (IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
                         IN_CLOSE_WRITE | IN_ATTRIB | IN_Q_OVERFLOW))
        changed = true;
      p += sizeof(*event) + event->len;
    }
  }
}
int library_page(Library *l, const Request *r, State *s) {
  const char *stmt =
      r->cmd == ALBUMS
          ? "SELECT min(id),CASE WHEN album='' THEN 'Singles' ELSE album END "
            "FROM tracks GROUP BY album,artist ORDER BY album COLLATE "
            "NOCASE,artist COLLATE NOCASE LIMIT 4 OFFSET ?1"
      : r->cmd == ALBUM_TRACKS
          ? "SELECT id,title FROM tracks WHERE (album,artist)=(SELECT "
            "album,artist FROM tracks WHERE id=?2) ORDER BY path LIMIT 8 "
            "OFFSET ?1"
      : r->cmd == PLAYLISTS
          ? "SELECT id,name FROM playlists ORDER BY name COLLATE NOCASE LIMIT "
            "8 OFFSET ?1"
      : r->cmd == PLAYLIST_TRACKS
          ? "SELECT t.id,t.title FROM playlist_tracks p JOIN tracks t ON "
            "t.id=p.track WHERE p.playlist=CAST(?2 AS INTEGER) ORDER BY "
            "p.position,p.track LIMIT 8 OFFSET ?1"
      : r->cmd == FAVOURITES
          ? "SELECT id,title FROM tracks WHERE favourite=1 ORDER BY title "
            "COLLATE NOCASE LIMIT 8 OFFSET ?1"
      : r->cmd == RECENT
          ? "SELECT id,title FROM tracks WHERE last_played>0 ORDER BY "
            "last_played DESC LIMIT 8 OFFSET ?1"
      : r->cmd == QUEUE
          ? "SELECT q.id,coalesce(t.title,q.path) FROM queue q LEFT JOIN "
            "tracks t ON t.path=q.path ORDER BY q.id LIMIT 8 OFFSET ?1"
      : r->path[0] ? "SELECT t.id,t.title FROM tracks t JOIN search ON "
                     "search.rowid=t.id WHERE search MATCH ?2 ORDER BY rank "
                     "LIMIT 8 OFFSET ?1"
                   : "SELECT id,title FROM tracks ORDER BY album COLLATE "
                     "NOCASE,title COLLATE NOCASE LIMIT 8 OFFSET ?1";
  sqlite3_stmt *q = query(l->db, stmt);
  sqlite3_bind_int(q, 1, r->number);
  if (r->path[0])
    sqlite3_bind_text(q, 2, r->path, -1, SQLITE_STATIC);
  s->count = 0;
  int ret;
  while ((ret = sqlite3_step(q)) == SQLITE_ROW && s->count < 8) {
    int i = s->count++;
    s->ids[i] = sqlite3_column_int64(q, 0);
    copy_column(q, 1, s->items[i], sizeof(s->items[i]));
  }
  sqlite3_finalize(q);
  return ret == SQLITE_DONE ? 0 : -1;
}
int library_path(Library *l, int id, char *path) {
  sqlite3_stmt *q = query(l->db, "SELECT path FROM tracks WHERE id=?");
  sqlite3_bind_int(q, 1, id);
  bool ok = sqlite3_step(q) == SQLITE_ROW;
  if (ok)
    copy_column(q, 0, path, PATH_MAX);
  sqlite3_finalize(q);
  return ok ? 0 : -1;
}
int queue_step(Library *l, int dir, char *path) {
  sqlite3_stmt *q = query(
      l->db,
      dir == 2
          ? "SELECT id,path FROM queue WHERE id!=? ORDER BY random() LIMIT 1"
      : dir > 0
          ? "SELECT id,path FROM queue WHERE id>? ORDER BY id LIMIT 1"
          : "SELECT id,path FROM queue WHERE id<? ORDER BY id DESC LIMIT 1");
  sqlite3_bind_int64(q, 1, l->cursor);
  bool ok = sqlite3_step(q) == SQLITE_ROW;
  if (ok) {
    l->cursor = sqlite3_column_int64(q, 0);
    copy_column(q, 1, path, PATH_MAX);
  }
  sqlite3_finalize(q);
  return ok ? 0 : -1;
}
int queue_modify(Library *l, const Request *r) {
  if (r->cmd == CLEAR)
    return sql(l->db, "DELETE FROM queue");
  sqlite3_stmt *q =
      query(l->db, r->cmd == REMOVE ? "DELETE FROM queue WHERE id=?"
                                    : "INSERT INTO queue(path) VALUES(?)");
  if (r->cmd == REMOVE)
    sqlite3_bind_int(q, 1, r->number);
  else
    sqlite3_bind_text(q, 1, r->path, -1, SQLITE_STATIC);
  bool ok = sqlite3_step(q) == SQLITE_DONE && sqlite3_changes(l->db) > 0;
  sqlite3_finalize(q);
  return ok ? 0 : -1;
}
int library_played(Library *l, const char *path, State *s) {
  sqlite3_stmt *q = query(l->db, "UPDATE tracks SET plays=plays+1,"
                                 "last_played=unixepoch() WHERE path=?");
  sqlite3_bind_text(q, 1, path, -1, SQLITE_STATIC);
  bool ok = sqlite3_step(q) == SQLITE_DONE;
  sqlite3_finalize(q);
  if (!ok)
    return -1;
  q = query(l->db, "SELECT favourite,plays FROM tracks WHERE path=?");
  sqlite3_bind_text(q, 1, path, -1, SQLITE_STATIC);
  if (sqlite3_step(q) == SQLITE_ROW) {
    s->favourite = sqlite3_column_int(q, 0);
    s->plays = sqlite3_column_int(q, 1);
  }
  sqlite3_finalize(q);
  q = query(l->db, "SELECT id FROM queue WHERE path=? ORDER BY id LIMIT 1");
  sqlite3_bind_text(q, 1, path, -1, SQLITE_STATIC);
  if (sqlite3_step(q) == SQLITE_ROW)
    l->cursor = sqlite3_column_int64(q, 0);
  sqlite3_finalize(q);
  return 0;
}
int library_stats(Library *l, const char *path, State *s) {
  sqlite3_stmt *q =
      query(l->db, "SELECT favourite,plays FROM tracks WHERE path=?");
  sqlite3_bind_text(q, 1, path, -1, SQLITE_STATIC);
  if (sqlite3_step(q) == SQLITE_ROW) {
    s->favourite = sqlite3_column_int(q, 0);
    s->plays = sqlite3_column_int(q, 1);
  }
  sqlite3_finalize(q);
  return 0;
}
int library_favourite(Library *l, const char *path, State *s) {
  sqlite3_stmt *q = query(l->db, "UPDATE tracks SET favourite=1-favourite "
                                 "WHERE path=?");
  sqlite3_bind_text(q, 1, path, -1, SQLITE_STATIC);
  bool ok = sqlite3_step(q) == SQLITE_DONE && sqlite3_changes(l->db) > 0;
  sqlite3_finalize(q);
  if (!ok)
    return -1;
  q = query(l->db, "SELECT favourite,plays FROM tracks WHERE path=?");
  sqlite3_bind_text(q, 1, path, -1, SQLITE_STATIC);
  if (sqlite3_step(q) == SQLITE_ROW) {
    s->favourite = sqlite3_column_int(q, 0);
    s->plays = sqlite3_column_int(q, 1);
  }
  sqlite3_finalize(q);
  return 0;
}
int queue_move(Library *l, int dir) {
  sqlite3_stmt *q = query(
      l->db, dir > 0
                 ? "SELECT id FROM queue WHERE id>? ORDER BY id LIMIT 1"
                 : "SELECT id FROM queue WHERE id<? ORDER BY id DESC LIMIT 1");
  sqlite3_bind_int64(q, 1, l->cursor);
  if (sqlite3_step(q) != SQLITE_ROW) {
    sqlite3_finalize(q);
    return -1;
  }
  int64_t target = sqlite3_column_int64(q, 0);
  sqlite3_finalize(q);
  int64_t moved = l->cursor;
  if (sql(l->db, "BEGIN IMMEDIATE") < 0)
    return -1;
  q = query(l->db, "UPDATE queue SET id=? WHERE id=?");
  bool ok = true;
  int64_t temporary = -moved;
  sqlite3_bind_int64(q, 1, temporary);
  sqlite3_bind_int64(q, 2, moved);
  ok = sqlite3_step(q) == SQLITE_DONE;
  sqlite3_reset(q);
  sqlite3_bind_int64(q, 1, moved);
  sqlite3_bind_int64(q, 2, target);
  ok = ok && sqlite3_step(q) == SQLITE_DONE;
  sqlite3_reset(q);
  sqlite3_bind_int64(q, 1, target);
  sqlite3_bind_int64(q, 2, temporary);
  ok = ok && sqlite3_step(q) == SQLITE_DONE;
  sqlite3_finalize(q);
  if (sql(l->db, ok ? "COMMIT" : "ROLLBACK") < 0)
    return -1;
  if (ok)
    l->cursor = target;
  return ok ? 0 : -1;
}

static int playlist_id(Library *l, const char *name, int64_t *id) {
  sqlite3_stmt *q = query(l->db, "SELECT id FROM playlists WHERE name=?");
  sqlite3_bind_text(q, 1, name, -1, SQLITE_STATIC);
  bool found = q && sqlite3_step(q) == SQLITE_ROW;
  if (found)
    *id = sqlite3_column_int64(q, 0);
  sqlite3_finalize(q);
  return found ? 0 : -1;
}
int playlist_create(Library *l, const char *name, State *s) {
  size_t length = strnlen(name, 129);
  if (!length || length > 128)
    return -1;
  for (const unsigned char *p = (const unsigned char *)name; *p; p++)
    if (*p < 32 || *p == 127)
      return -1;
  sqlite3_stmt *q = query(l->db, "INSERT INTO playlists(name) VALUES(?)");
  if (!q)
    return -1;
  sqlite3_bind_text(q, 1, name, -1, SQLITE_STATIC);
  bool ok = sqlite3_step(q) == SQLITE_DONE;
  sqlite3_finalize(q);
  if (!ok)
    return -1;
  s->error = 0;
  return 0;
}
int playlist_add(Library *l, const char *name, const State *s) {
  int64_t list, track;
  if (playlist_id(l, name, &list) < 0 || !s->track[0])
    return -1;
  sqlite3_stmt *q = query(l->db, "SELECT id FROM tracks WHERE path=?");
  sqlite3_bind_text(q, 1, s->track, -1, SQLITE_STATIC);
  bool found = q && sqlite3_step(q) == SQLITE_ROW;
  if (found)
    track = sqlite3_column_int64(q, 0);
  sqlite3_finalize(q);
  if (!found) {
    q = query(l->db, "INSERT INTO tracks(path,title,artist,album) "
                     "VALUES(?,?,?,?)");
    if (!q)
      return -1;
    sqlite3_bind_text(q, 1, s->track, -1, SQLITE_STATIC);
    sqlite3_bind_text(q, 2, s->title, -1, SQLITE_STATIC);
    sqlite3_bind_text(q, 3, s->artist, -1, SQLITE_STATIC);
    sqlite3_bind_text(q, 4, s->album, -1, SQLITE_STATIC);
    bool inserted = sqlite3_step(q) == SQLITE_DONE;
    sqlite3_finalize(q);
    if (!inserted)
      return -1;
    track = sqlite3_last_insert_rowid(l->db);
  }
  q = query(l->db, "INSERT OR IGNORE INTO playlist_tracks(playlist,track,"
                   "position) SELECT ?1,?2,coalesce(max(position),0)+1 FROM "
                   "playlist_tracks WHERE playlist=?1");
  sqlite3_bind_int64(q, 1, list);
  sqlite3_bind_int64(q, 2, track);
  bool ok = q && sqlite3_step(q) == SQLITE_DONE;
  sqlite3_finalize(q);
  return ok ? 0 : -1;
}
int playlist_queue(Library *l, const char *name, State *s) {
  int64_t list;
  if (playlist_id(l, name, &list) < 0)
    return -1;
  sqlite3_stmt *q = query(l->db, "SELECT count(*) FROM playlist_tracks WHERE "
                                 "playlist=?");
  sqlite3_bind_int64(q, 1, list);
  bool empty =
      !q || sqlite3_step(q) != SQLITE_ROW || sqlite3_column_int(q, 0) == 0;
  sqlite3_finalize(q);
  if (empty)
    return -1;
  if (sql(l->db, "BEGIN IMMEDIATE") < 0)
    return -1;
  sqlite3_exec(l->db, "DELETE FROM queue", NULL, NULL, NULL);
  q = query(l->db, "INSERT INTO queue(path) SELECT t.path FROM "
                   "playlist_tracks p JOIN tracks t ON t.id=p.track WHERE "
                   "p.playlist=? ORDER BY p.position,p.track");
  sqlite3_bind_int64(q, 1, list);
  bool ok = q && sqlite3_step(q) == SQLITE_DONE;
  sqlite3_finalize(q);
  l->cursor = 0;
  q = query(l->db, "SELECT min(id) FROM queue");
  if (q && sqlite3_step(q) == SQLITE_ROW)
    l->cursor = sqlite3_column_int64(q, 0);
  sqlite3_finalize(q);
  if (sql(l->db, ok ? "COMMIT" : "ROLLBACK") < 0)
    return -1;
  if (!ok)
    return -1;
  return queue_step(l, 1, s->track);
}
