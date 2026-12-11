#pragma once
#include "player.h"
#include <pthread.h>
#include <sqlite3.h>
#include <stdatomic.h>
typedef struct {
  sqlite3 *db;
  char file[PATH_MAX], root[PATH_MAX];
  pthread_t worker;
  atomic_bool cancel;
  bool scanning, autoplay;
  int notify, inotify;
  int64_t cursor;
  char roots[8][PATH_MAX], scan_roots[8][PATH_MAX];
  int root_count, scan_root_count, drain_requested;
} Library;
int library_open(Library *l, State *s);
void library_close(Library *l, const State *s);
int library_scan(Library *l, const char *dir, bool autoplay);
int library_finish(Library *l);
int library_page(Library *l, const Request *r, State *s);
int library_path(Library *l, int id, char *path);
int library_rescan(Library *l);
bool library_watch_drain(Library *l);
int queue_step(Library *l, int dir, char *path);
int queue_modify(Library *l, const Request *req);
int playlist_create(Library *l, const char *name, State *s);
int playlist_add(Library *l, const char *name, const State *s);
int playlist_queue(Library *l, const char *name, State *s);
int queue_move(Library *l, int dir);
int library_played(Library *l, const char *path, State *s);
int library_favourite(Library *l, const char *path, State *s);
int library_stats(Library *l, const char *path, State *s);
