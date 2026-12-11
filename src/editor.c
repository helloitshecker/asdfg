#include "editor.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

enum { MAX_LINES = 1024, HISTORY = 32 };
typedef struct {
  char text[512];
  int64_t time;
  Cue words[96];
  int count;
} Row;
typedef struct {
  Row row;
  int index, length;
} Change;
typedef struct {
  Row rows[MAX_LINES];
  int length, index, word;
  Change undo[HISTORY], redo[HISTORY];
  int undos, redos;
  bool typing, dirty, confirm;
  char text[512], notice[160];
  char path[PATH_MAX], track[PATH_MAX];
} Editor;
static void push(Change stack[], int *count, const Editor *e) {
  if (*count == HISTORY) {
    memmove(stack, stack + 1, (HISTORY - 1) * sizeof(*stack));
    --*count;
  }
  stack[(*count)++] = (Change){e->rows[e->index], e->index, e->length};
}
static void edit(Editor *e) {
  push(e->undo, &e->undos, e);
  e->redos = 0;
  e->dirty = true;
  e->confirm = false;
}
static void history(Editor *e, bool redo) {
  Change *from = redo ? e->redo : e->undo, *to = redo ? e->undo : e->redo;
  int *n = redo ? &e->redos : &e->undos, *m = redo ? &e->undos : &e->redos;
  if (!*n)
    return;
  Change c = from[--*n];
  e->index = c.index;
  push(to, m, e);
  e->rows[c.index] = c.row;
  e->length = c.length;
  e->dirty = true;
  e->word = 0;
}
static int load(Editor *e, const char *track) {
  const char *dot = strrchr(track, '.'), *slash = strrchr(track, '/');
  int prefix =
      dot && slash && dot > slash ? (int)(dot - track) : (int)strlen(track);
  strcpy(e->track, track);
  if (snprintf(e->path, sizeof(e->path), "%.*s.edited.lrc", prefix, track) >=
      (int)sizeof(e->path))
    return -1;
  const char *exts[] = {".edited.lrc", ".lrc", ".txt"};
  for (int i = 0; i < 3; i++) {
    char file[PATH_MAX];
    if (snprintf(file, sizeof(file), "%.*s%s", prefix, track, exts[i]) >=
        (int)sizeof(file))
      return -1;
    int fd = open(file, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
      if (errno == ENOENT)
        continue;
      return -1;
    }
    struct stat st;
    Lyrics *d = NULL;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 &&
        st.st_size <= 1024 * 1024) {
      char *text = malloc(st.st_size + 1);
      if (text && read(fd, text, st.st_size) == st.st_size) {
        text[st.st_size] = 0;
        d = lyrics_parse(text);
      }
      free(text);
    }
    close(fd);
    if (!d)
      return -1;
    bool ok = d->count <= MAX_LINES;
    for (size_t j = 0; ok && j < d->count; j++) {
      Line *l = &d->lines[j];
      Row *r = &e->rows[j];
      ok = l->count <= 96 && strlen(l->text) < sizeof(r->text);
      if (ok) {
        strcpy(r->text, l->text);
        r->time = l->time < 0 ? -1 : l->time - d->offset;
        r->count = l->count;
        for (int k = 0; k < r->count; k++) {
          r->words[k] = l->words[k];
          r->words[k].time -= d->offset;
        }
      }
    }
    e->length = d->count;
    lyrics_free(d);
    return ok ? 0 : -1;
  }
  e->length = 1;
  e->rows[0].time = -1;
  return 0;
}
static void timestamp(FILE *f, int64_t us, char a, char b) {
  if (us < 0)
    us = 0;
  fprintf(f, "%c%02lld:%02lld.%06lld%c", a, (long long)(us / 60000000),
          (long long)(us / 1000000 % 60), (long long)(us % 1000000), b);
}
static int save(Editor *e, bool words) {
  char tmp[PATH_MAX];
  if (snprintf(tmp, sizeof(tmp), "%s.XXXXXX", e->path) >= (int)sizeof(tmp))
    return -1;
  int fd = mkstemp(tmp);
  if (fd < 0)
    return -1;
  FILE *f = fdopen(fd, "w");
  if (!f) {
    close(fd);
    unlink(tmp);
    return -1;
  }
  for (int i = 0; i < e->length; i++) {
    Row *r = &e->rows[i];
    if (r->time >= 0)
      timestamp(f, r->time, '[', ']');
    int cue = 0;
    for (size_t j = 0;; j++) {
      while (words && cue < r->count && r->words[cue].byte == j)
        timestamp(f, r->words[cue++].time, '<', '>');
      if (!r->text[j])
        break;
      fputc(r->text[j], f);
    }
    fputc('\n', f);
  }
  bool ok = !ferror(f) && fflush(f) == 0 && fsync(fd) == 0;
  if (fclose(f) != 0)
    ok = false;
  if (!ok || rename(tmp, e->path) < 0) {
    unlink(tmp);
    return -1;
  }
  e->dirty = false;
  return 0;
}
static void stamp_word(Editor *e, int64_t us) {
  Row *r = &e->rows[e->index];
  const char *p = r->text;
  int word = 0;
  while (*p) {
    while (*p == ' ')
      p++;
    if (!*p)
      break;
    if (word++ == e->word) {
      if (e->word >= 96 || (e->word && us < r->words[e->word - 1].time))
        return;
      edit(e);
      if (!e->word)
        r->time = us;
      r->words[e->word++] = (Cue){.time = us, .byte = (size_t)(p - r->text)};
      r->count = e->word;
      return;
    }
    while (*p && *p != ' ')
      p++;
  }
}
static void safe_text(struct ncplane *p, int y, int x, int w, const char *s) {
  char text[640];
  size_t n = 0;
  for (const unsigned char *c = (const unsigned char *)s;
       *c && n + 1 < sizeof(text); c++)
    if (*c >= 32 && *c != 127)
      text[n++] = *c;
  text[n] = 0;
  if (w > 0 && y >= 0 && y < (int)ncplane_dim_y(p))
    ncplane_putnstr_yx(p, y, x, (size_t)w < n ? (size_t)w : n, text);
}
static void render(struct notcurses *nc, const Editor *e, const State *s) {
  struct ncplane *p = notcurses_stdplane(nc);
  int h = ncplane_dim_y(p), w = ncplane_dim_x(p) - 4;
  ncplane_erase(p);
  ncplane_set_fg_rgb(p, 0xdfb4fc);
  safe_text(p, 1, 2, w, "LYRIC STUDIO");
  int visible = h > 9 ? h - 8 : 1, first = e->index - visible / 2;
  if (first < 0)
    first = 0;
  for (int i = first; i < e->length && i < first + visible; i++) {
    const Row *r = &e->rows[i];
    char text[640];
    snprintf(text, sizeof(text), "%s %7.2f   %s", e->index == i ? "▌" : " ",
             r->time / 1e6, r->text);
    ncplane_set_fg_rgb(p, i == e->index ? 0xfff7ff : 0xaaa0b5);
    safe_text(p, 3 + i - first, 2, w, text);
  }
  char footer[640];
  snprintf(footer, sizeof(footer), e->typing ? "Edit  ›  %s" : "%s",
           e->typing ? e->text : e->notice);
  ncplane_set_fg_rgb(p, 0xe9c6ff);
  safe_text(p, h - 4, 2, w, footer);
  snprintf(footer, sizeof(footer), "%.2f s   ·   Line %d / %d   ·   Word %d%s",
           s->position_us / 1e6, e->index + 1, e->length, e->word + 1,
           e->dirty ? "   ·   unsaved" : "");
  safe_text(p, h - 3, 2, w, footer);
  safe_text(p, h - 2, 2, w,
            "E edit   A append   T stamp line   W word   U/R history   S save  "
            " Esc back");
  notcurses_render(nc);
}
int editor_run(struct notcurses *nc, int events, int control, State *s) {
  if (!s->track[0])
    return 0;
  Editor *e = calloc(1, sizeof(*e));
  if (!e)
    return -1;
  if (load(e, s->track) < 0) {
    free(e);
    return -1;
  }
  bool exit = false;
  int result = 0;
  struct pollfd fds[] = {{events, POLLIN, 0},
                         {notcurses_inputready_fd(nc), POLLIN, 0}};
  while (!exit) {
    render(nc, e, s);
    if (poll(fds, 2, -1) < 0) {
      if (errno == EINTR)
        continue;
      result = -1;
      break;
    }
    if (fds[0].revents &&
        recv(events, s, sizeof(*s), MSG_TRUNC) != sizeof(*s)) {
      result = -1;
      break;
    }
    if (!fds[1].revents)
      continue;
    ncinput in;
    uint32_t key;
    while ((key = notcurses_get_nblock(nc, &in)) != 0) {
      if (key == (uint32_t)-1) {
        exit = true;
        break;
      }
      if (in.evtype == NCTYPE_RELEASE)
        continue;
      Row *r = &e->rows[e->index];
      if (key == NCKEY_RESIZE) {
        notcurses_refresh(nc, NULL, NULL);
        continue;
      }
      if (e->typing) {
        if (key == NCKEY_ESC)
          e->typing = false;
        else if (key == NCKEY_ENTER || key == '\n') {
          edit(e);
          strcpy(r->text, e->text);
          r->count = 0;
          e->word = 0;
          e->typing = false;
        } else if (key == NCKEY_BACKSPACE || key == 127) {
          size_t n = strlen(e->text);
          if (n) {
            while (--n && ((unsigned char)e->text[n] & 0xc0) == 0x80) {
            }
            e->text[n] = 0;
          }
        } else if (key >= 32 && key < 0x110000 &&
                   strlen(e->text) + strlen(in.utf8) < sizeof(e->text))
          strcat(e->text, in.utf8);
        continue;
      }
      switch (key) {
      case NCKEY_ESC:
        if (e->dirty && !e->confirm) {
          e->confirm = true;
          strcpy(e->notice,
                 "Unsaved changes. Esc again to discard, S to save.");
        } else
          exit = true;
        break;
      case NCKEY_UP:
        if (e->index > 0)
          e->index--;
        e->word = 0;
        break;
      case NCKEY_DOWN:
        if (e->index + 1 < e->length)
          e->index++;
        e->word = 0;
        break;
      case 'a':
        if (e->length >= MAX_LINES)
          break;
        e->index = e->length;
        edit(e);
        e->length++;
        e->rows[e->index] = (Row){.time = -1};
        e->word = 0;
        e->text[0] = 0;
        e->typing = true;
        break;
      case 'e':
        strcpy(e->text, r->text);
        e->typing = true;
        break;
      case 'u':
        history(e, false);
        break;
      case 'r':
        history(e, true);
        break;
      case 't':
      case 'w':
        if (exchange(control, (Request){.cmd = STATUS}, s) < 0 ||
            strcmp(s->track, e->track))
          break;
        if (key == 'w')
          stamp_word(e, s->position_us);
        else {
          edit(e);
          r->time = s->position_us;
          r->count = 0;
          e->word = 0;
          if (e->index + 1 < e->length)
            e->index++;
        }
        break;
      case ' ':
        exchange(control, (Request){.cmd = TOGGLE}, s);
        break;
      case 's':
      case 'S':
        if (save(e, key == 's') == 0) {
          strcpy(e->notice, "Saved .edited.lrc");
          exchange(control, (Request){.cmd = FETCH}, s);
        } else
          strcpy(e->notice, "Could not save edited sidecar");
        break;
      case '[':
      case ']':
        if (r->time >= 0) {
          edit(e);
          int64_t delta = key == ']' ? 10000 : -10000;
          if (r->time + delta < 0)
            delta = -r->time;
          r->time += delta;
          for (int i = 0; i < r->count; i++)
            r->words[i].time += delta;
        }
        break;
      }
      if (exit)
        break;
    }
  }
  free(e);
  return result;
}
