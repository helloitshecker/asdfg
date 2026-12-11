#include "editor.h"
#include "player.h"
#include "theme.h"
#include "visual.h"
#include <errno.h>
#include <math.h>
#include <notcurses/notcurses.h>
#include <poll.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

// Decode by scalar so a truncated tag cannot split UTF-8 or insert controls.
static void label(struct ncplane *p, int y, int x, int width, const char *s,
                  unsigned color, bool bold) {
  if (width <= 0 || y < 0 || y >= (int)ncplane_dim_y(p))
    return;
  ncplane_set_fg_rgb(p, color);
  nccell base = NCCELL_TRIVIAL_INITIALIZER;
  if (ncplane_at_yx_cell(p, y, x, &base) >= 0) {
    ncplane_set_bg_rgb(p, ncchannels_bg_rgb(base.channels));
    nccell_release(p, &base);
  }
  ncplane_set_styles(p, bold ? NCSTYLE_BOLD : NCSTYLE_NONE);
  mbstate_t mb = {0};
  int used = 0;
  while (*s) {
    wchar_t ch;
    size_t n = mbrtowc(&ch, s, MB_CUR_MAX, &mb);
    if (n == (size_t)-1 || n == (size_t)-2) {
      mb = (mbstate_t){0};
      n = 1;
      ch = 0xfffd;
    }
    s += n;
    int cells = wcwidth(ch);
    if (cells < 0 || iswcntrl(ch))
      continue;
    if (used + cells > width)
      break;
    wchar_t text[] = {ch, 0};
    ncplane_putwstr_yx(p, y, x + used, text);
    used += cells;
  }
}
typedef struct {
  int64_t id;
  char path[PATH_MAX];
  struct ncvisual *image;
  struct ncplane *plane;
} Tile;
typedef struct {
  Tile tiles[4];
  int rows, cols, control;
  Images *images;
  Transition theme;
  char album[32], search[256], playlist[32], playlist_name[129];
} Collection;
static void gallery_clear(Collection *c) {
  for (int i = 0; i < 4; i++)
    if (c->tiles[i].plane) {
      ncplane_destroy(c->tiles[i].plane);
      c->tiles[i].plane = NULL;
    }
}
static void gallery(struct notcurses *nc, Collection *c, const State *page,
                    int selected, int rows, int cols) {
  int columns = cols >= 64 ? 2 : 1, lines = (4 + columns - 1) / columns;
  int w = (cols - 4) / columns, h = (rows - 4) / lines;
  int image_h = h > 4 ? h - 3 : h;
  if (rows != c->rows || cols != c->cols) {
    gallery_clear(c);
    c->rows = rows;
    c->cols = cols;
  }
  for (int i = 0; i < 4; i++) {
    Tile *t = &c->tiles[i];
    int64_t id = i < page->count ? page->ids[i] : 0;
    bool changed = t->id != id;
    if (changed) {
      if (t->plane)
        ncplane_destroy(t->plane);
      *t = (Tile){.id = id};
      State detail;
      if (id &&
          exchange(c->control, (Request){.cmd = DETAIL, .number = (int)id},
                   &detail) == 0 &&
          !detail.error)
        strcpy(t->path, detail.track);
    }
    if (!id)
      continue;
    int x = 2 + i % columns * w, y = 3 + i / columns * h;
    unsigned accent = 0;
    struct ncvisual *img = image_get(c->images, i + 1, t->path, &accent);
    if (img != t->image && t->plane) {
      ncplane_destroy(t->plane);
      t->plane = NULL;
    }
    t->image = img;
    if (!t->plane && img && w >= 4 && image_h >= 2)
      t->plane = image_place(nc, img, y, x, image_h, w - 2);
    struct ncplane *p = notcurses_stdplane(nc);
    if (!img && image_h >= 3)
      label(p, y + image_h / 2, x + 2, w - 4, "♪", 0xa389b1, true);
    label(p, y + image_h + 1, x, w - 1, page->items[i],
          selected == i ? 0xffe5ff : 0xc4b4cb, selected == i);
    if (selected == i)
      label(p, y + image_h + 2, x, w - 1, "━━━━", accent ? accent : 0xbd9bdd,
            true);
  }
  if (!page->count)
    label(notcurses_stdplane(nc), 4, 2, cols - 4,
          "No albums yet. Press O to open a music folder.", 0xc4bcca, false);
}
static bool is_page(int view) {
  return view == QUEUE || view == BROWSE || view == ALBUMS ||
         view == ALBUM_TRACKS || view == FAVOURITES || view == RECENT ||
         view == PLAYLISTS || view == PLAYLIST_TRACKS;
}
static int page_request(Collection *c, int view, int offset, State *page) {
  Request r = {.cmd = view, .number = offset};
  if (view == ALBUM_TRACKS)
    strcpy(r.path, c->album);
  if (view == PLAYLIST_TRACKS)
    strcpy(r.path, c->playlist);
  if (view == BROWSE)
    strcpy(r.path, c->search);
  return exchange(c->control, r, page);
}
static void draw(struct notcurses *nc, const State *s, bool help, Sleeve *v,
                 const State *page, int selected, int view,
                 Collection *collection) {
  struct ncplane *p = notcurses_stdplane(nc);
  int rows = ncplane_dim_y(p), cols = ncplane_dim_x(p);
  int x = cols >= 60 ? 4 : 1, w = cols - 2 * x;
  ncplane_set_bg_rgb(p, 0x161620);
  ncplane_set_base(p, " ", 0, ncplane_channels(p));
  ncplane_erase(p);
  if (w <= 0)
    return;
  sleeve_layout(v, nc, s, help || view, collection->images);
  if (help || view != ALBUMS)
    gallery_clear(collection);
  unsigned target = v->accent ? v->accent : 0xc5abfc;
  if (view && collection->theme.to)
    target = collection->theme.to;
  unsigned accent =
      theme_tick(&collection->theme, target, monotonic_ms(), s->reduced_motion);
  uint64_t corners[4] = {0};
  unsigned tones[] = {perceptual_mix(0x211a27, accent, .24),
                      perceptual_mix(0x191823, accent, .025), 0x14121b,
                      0x19151d};
  for (int i = 0; i < 4; i++)
    ncchannels_set_bg_rgb(&corners[i], tones[i]);
  ncplane_gradient(p, 0, 0, rows, cols, " ", 0, corners[0], corners[1],
                   corners[2], corners[3]);
  label(p, 1, x, w,
        help                      ? "REFERENCE"
        : view == BROWSE          ? "COLLECTION"
        : view == ALBUMS          ? "ALBUMS"
        : view == ALBUM_TRACKS    ? "TRACKLIST"
        : view == FAVOURITES      ? "FAVOURITES"
        : view == RECENT          ? "RECENTLY PLAYED"
        : view == PLAYLISTS       ? "PLAYLISTS"
        : view == PLAYLIST_TRACKS ? "PLAYLIST"
        : view == QUEUE           ? "UP NEXT"
        : view == FETCH           ? "LYRICS"
        : view == EQ              ? "FREQUENCY RESPONSE"
        : view == BACKGROUND      ? "SETTINGS"
                                  : "NOW PLAYING",
        accent, true);
  if (help) {
    const char *keys[] = {
        "Space      Play / pause",   "←  →       Seek five seconds",
        "+  −       Adjust volume",  "?          Shortcuts",
        "B / U      Albums / queue", "G          Playlists",
        "I          Lyrics editor",  "N / P      Next / previous",
        "Q          Close interface"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); i++)
      label(p, 4 + (int)i * 2, x, w, keys[i], 0xece4fb, false);
  } else if (view == ALBUMS) {
    gallery(nc, collection, page, selected, rows, cols);
  } else if (view == BACKGROUND) {
    const char *names[] = {"Continue playback after closing the interface",
                           "Shuffle",
                           "Repeat",
                           "Audio output",
                           "Track ReplayGain",
                           "Resampling filter",
                           "Reduced motion",
                           "Spectrum",
                           "Lyric timing offset"};
    char offset[48];
    snprintf(offset, sizeof(offset), "%+d ms   ·   ← / →", s->offset_ms);
    const char *values[] = {s->background ? "On" : "Off",
                            s->shuffle ? "On" : "Off",
                            s->repeat == 1   ? "Track"
                            : s->repeat == 2 ? "Queue"
                                             : "Off",
                            s->format[0] ? s->format
                                         : "PipeWire · 48000 Hz · float stereo",
                            s->replaygain ? "On" : "Off",
                            s->resampler ? "64 taps" : "32 taps",
                            s->reduced_motion ? "On" : "Off",
                            s->visualize ? "On" : "Off",
                            offset};
    int first = selected - (rows - 4) / 3 + 1;
    if (first < 0)
      first = 0;
    for (int i = first; i < 9; i++) {
      int y = 4 + (i - first) * 3;
      label(p, y, x, w, names[i], i == selected ? accent : 0xc9bbce,
            i == selected);
      label(p, y + 1, x + 2, w - 2, values[i], 0xf6ecfa, false);
    }
  } else if (view == EQ) {
    Bank bank = eq_design(&s->eq);
    int mid = rows / 2, h = rows > 12 ? (rows - 9) / 2 : 1;
    for (int i = 0; i < w; i++) {
      double hz = 20 * pow(1000., i / (double)(w > 1 ? w - 1 : 1)),
             db = eq_response(&bank, hz);
      int y = mid - (int)round(fmin(1, fmax(-1, db / 18)) * h);
      label(p, mid, x + i, 1, "·", 0x615768, false);
      label(p, y, x + i, 1, "━", accent, true);
    }
    if (selected >= 0 && selected < s->eq.count) {
      Band b = s->eq.band[selected];
      char desc[140];
      snprintf(desc, sizeof(desc), "%s    %.0f Hz     %+.1f dB     Q %.2f",
               s->eq.bypass ? "Bypassed" : "Filter", b.hz, b.gain, b.q);
      label(p, rows - 3, x, w, desc, 0xf8ecff, true);
    }
  } else if (view == FETCH) {
    label(p, rows / 2 - 3, x, w, s->lyric[0], 0xa396a9, false);
    label(p, rows / 2, x, w, s->lyric[1], s->lit ? 0xb1a0b7 : 0xfff5ff, true);
    if (s->lit > 0) {
      char prefix[384];
      snprintf(prefix, sizeof(prefix), "%.*s", s->lit, s->lyric[1]);
      label(p, rows / 2, x, w, prefix, accent, true);
    }
    label(p, rows / 2 + 3, x, w, s->lyric[2], 0xa396a9, false);
    label(p, rows - 4, x, w, s->credit[0] ? s->credit : s->source, accent,
          false);
    label(p, rows - 3, x, w, s->song_url, accent, false);
    label(p, rows - 2, x, w, s->curator_url, accent, false);
  } else if (view) {
    if (!page->count)
      label(p, 4, x, w,
            view == QUEUE ? "The queue is empty."
                          : "Scan a music directory to fill your collection.",
            0xc4bcca, false);
    for (int i = 0; i < page->count; i++) {
      int y = 3 + i * (rows >= 23 ? 2 : 1);
      if (i == selected)
        label(p, y, x, 2, "▌", accent, true);
      label(p, y, x + 3, w - 3, page->items[i],
            i == selected ? 0xfff8ff : 0xa79eaf, i == selected);
    }
  } else {
    const char *file = strrchr(s->track, '/');
    int y = rows > 11 ? rows / 2 - 1 : 2;
    if (!v->type)
      label(p, y, v->text_x, cols - v->text_x - 1,
            s->track[0] ? (s->title[0] ? s->title
                           : file      ? file + 1
                                       : s->track)
                        : "Nothing playing",
            0xfcf5ff, true);
    label(p, y + 2, v->text_x, cols - v->text_x - 1,
          s->track[0] ? s->artist : "Choose a track with the play command.",
          0xc4bcca, false);
    if (s->track[0])
      label(p, y + 3, v->text_x, cols - v->text_x - 1, s->album, 0xad9daf,
            false);
    if (rows >= 22)
      label(p, y + 6, v->text_x, cols - v->text_x - 1, s->lyric[1], accent,
            true);
    if (rows >= 10) {
      if (rows >= 25 && s->playing && s->visualize) {
        const char *bars[] = {" ", "▁", "▂", "▃", "▄", "▅", "▆", "▇", "█"};
        for (int i = 0; i < 32 && i < w; i++)
          label(p, rows - 6, x + i, 1, bars[(int)(s->spectrum[i] * 8)], accent,
                false);
      }
      int progress = s->duration_us
                         ? (int)(w * (double)s->position_us / s->duration_us)
                         : 0;
      for (int i = 0; i < w; i++)
        label(p, rows - 4, x + i, 1, "━", i < progress ? 0xd4b1ff : 0x514556,
              false);
      char line[160];
      char heart[24] = "";
      if (s->track[0])
        snprintf(heart, sizeof(heart), "%s  %d plays", s->favourite ? "♥" : "♡",
                 s->plays);
      int sec = (int)(s->position_us / 1000000),
          end = (int)(s->duration_us / 1000000);
      snprintf(line, sizeof(line), "%s     %d:%02d  /  %d:%02d     %d%%",
               s->playing ? "Ⅱ" : "▶", sec / 60, sec % 60, end / 60, end % 60,
               s->volume);
      label(p, rows - 2, x, w, line, 0xece4fb, false);
      if (w > 24)
        label(p, rows - 2, x + w - 18, 18, heart, 0xc9b5dc, false);
    }
  }
}
typedef struct {
  int mode;
  char text[PATH_MAX], notice[192];
  struct ncplane *plane;
} Prompt;
enum { FILE_PROMPT = 1, SEARCH_PROMPT, COMMAND_PROMPT, PLAYLIST_PROMPT };
static void prompt_draw(Prompt *p, struct notcurses *nc) {
  if (p->plane) {
    ncplane_destroy(p->plane);
    p->plane = NULL;
  }
  if (!p->mode && !p->notice[0])
    return;
  unsigned h, w;
  notcurses_term_dim_yx(nc, &h, &w);
  if (h < 4 || w < 8)
    return;
  unsigned width = w > 80 ? 76 : w - 4;
  struct ncplane_options opt = {
      .y = (int)h - 4, .x = (int)(w - width) / 2, .rows = 3, .cols = width};
  p->plane = ncplane_create(notcurses_stdplane(nc), &opt);
  if (!p->plane)
    return;
  ncplane_set_bg_rgb(p->plane, 0x372e42);
  ncplane_set_base(p->plane, " ", 0, ncplane_channels(p->plane));
  label(p->plane, 0, 1, width - 2,
        p->mode == FILE_PROMPT      ? "OPEN TRACK OR FOLDER"
        : p->mode == SEARCH_PROMPT  ? "SEARCH COLLECTION"
        : p->mode == COMMAND_PROMPT ? "GO TO"
                                    : "NOTICE",
        0xd6adf8, true);
  label(p->plane, 1, 1, width - 2, p->mode ? p->text : p->notice, 0xfff7ff,
        false);
  if (p->mode == COMMAND_PROMPT)
    label(p->plane, 2, 1, width - 2,
          "Albums · Tracks · Queue · Lyrics · Equalizer · Settings", 0xb5a8c0,
          false);
}
int interface_run(int fd) {
  State s;
  if (exchange(fd, (Request){.cmd = ATTACH}, &s) < 0)
    return 1;
  int controls = endpoint(false);
  if (controls < 0)
    return 1;
  notcurses_options options = {.flags = NCOPTION_SUPPRESS_BANNERS |
                                        NCOPTION_NO_FONT_CHANGES};
  struct notcurses *nc = notcurses_init(&options, stdout);
  if (!nc) {
    close(controls);
    return 1;
  }
  bool help = false, quit = false, dirty = true;
  Sleeve sleeve = {0};
  Collection collection = {.control = controls, .images = images_open()};
  Prompt prompt = {0};
  notcurses_mice_enable(nc, NCMICE_BUTTON_EVENT | NCMICE_DRAG_EVENT);
  State page = {0};
  int view = 0, selected = 0, offset = 0;
  int result = 0;
  struct pollfd fds[] = {{fd, POLLIN, 0},
                         {notcurses_inputready_fd(nc), POLLIN, 0},
                         {images_fd(collection.images), POLLIN, 0}};
  while (!quit) {
    if (dirty) {
      draw(nc, &s, help, &sleeve, &page, selected, view, &collection);
      prompt_draw(&prompt, nc);
      notcurses_render(nc);
      dirty = false;
    }
    int wake = poll(fds, 3, collection.theme.moving ? 17 : -1);
    if (!wake) {
      dirty = true;
      continue;
    }
    if (wake < 0) {
      if (errno == EINTR)
        continue;
      result = 1;
      break;
    }
    if (fds[2].revents) {
      eventfd_t n;
      eventfd_read(fds[2].fd, &n);
      dirty = true;
    }
    if (fds[0].revents) {
      int scanning = s.scanning;
      if (recv(fd, &s, sizeof(s), MSG_TRUNC) != sizeof(s)) {
        result = 1;
        break;
      }
      dirty = true;
      if (is_page(view) && scanning != s.scanning)
        page_request(&collection, view, offset, &page);
    }
    if (fds[1].revents) {
      ncinput input;
      uint32_t key;
      while ((key = notcurses_get_nblock(nc, &input)) != 0) {
        if (key == (uint32_t)-1) {
          quit = true;
          break;
        }
        if (input.evtype == NCTYPE_RELEASE)
          continue;
        Request cmd = {0};
        if (prompt.mode) {
          if (key == NCKEY_ESC) {
            prompt.mode = 0;
            dirty = true;
            continue;
          }
          if (key == NCKEY_ENTER || key == '\n') {
            switch (prompt.mode) {
            case FILE_PROMPT: {
              char file[PATH_MAX];
              const char *path = prompt.text, *home = getenv("HOME");
              if (!strncmp(path, "~/", 2) && home &&
                  snprintf(file, sizeof(file), "%s/%s", home, path + 2) <
                      (int)sizeof(file))
                path = file;
              if (realpath(path, cmd.path)) {
                cmd.cmd = PLAY;
                view = 0;
              } else
                snprintf(prompt.notice, sizeof(prompt.notice),
                         "Cannot open path: %s", strerror(errno));
              break;
            }
            case SEARCH_PROMPT:
              view = BROWSE;
              snprintf(collection.search, sizeof(collection.search), "%.*s",
                       255, prompt.text);
              break;
            case PLAYLIST_PROMPT:
              cmd.cmd = PLAYLIST_CREATE;
              snprintf(cmd.path, sizeof(cmd.path), "%.*s", 128, prompt.text);
              view = PLAYLISTS;
              break;
            case COMMAND_PROMPT: {
              const char *names[] = {"albums", "tracks",    "queue",
                                     "lyrics", "equalizer", "settings"};
              int views[] = {ALBUMS, BROWSE, QUEUE, FETCH, EQ, BACKGROUND};
              for (int i = 0; i < 6; i++)
                if (!strncasecmp(names[i], prompt.text, strlen(prompt.text))) {
                  view = views[i];
                  break;
                }
              break;
            }
            }
            prompt.mode = 0;
            if (cmd.cmd && exchange(controls, cmd, &s) < 0) {
              quit = true;
              result = 1;
            }
            if (s.error)
              snprintf(prompt.notice, sizeof(prompt.notice), "%.*s", 191,
                       s.message);
            if (is_page(view)) {
              selected = offset = 0;
              page_request(&collection, view, 0, &page);
            }
          } else if (key == NCKEY_BACKSPACE || key == 127) {
            size_t len = strlen(prompt.text);
            if (len) {
              while (--len &&
                     ((unsigned char)prompt.text[len] & 0xc0) == 0x80) {
              }
              prompt.text[len] = 0;
            }
          } else if (key >= 32 && key < 0x110000 &&
                     strlen(prompt.text) + strlen(input.utf8) <
                         sizeof(prompt.text))
            strcat(prompt.text, input.utf8);
          dirty = true;
          continue;
        }
        prompt.notice[0] = 0;
        if (ncinput_ctrl_p(&input) && (key == 'k' || key == 'K'))
          key = 11;
        if (key == NCKEY_SCROLL_UP)
          key = NCKEY_UP;
        if (key == NCKEY_SCROLL_DOWN)
          key = NCKEY_DOWN;
        // Basic Vim-style navigation; the rest of the bindings stay literal.
        if (key == 'j')
          key = NCKEY_DOWN;
        else if (key == 'k')
          key = NCKEY_UP;
        switch (key) {
        case 'g':
        case 'G':
          view = PLAYLISTS;
          help = false;
          offset = selected = 0;
          if (page_request(&collection, view, 0, &page) < 0)
            quit = true;
          break;
        case 'c':
          if (view != PLAYLISTS)
            continue;
          prompt.mode = PLAYLIST_PROMPT;
          prompt.text[0] = 0;
          break;
        case 'a':
          if (view == PLAYLISTS && page.count) {
            cmd.cmd = PLAYLIST_ADD;
            snprintf(cmd.path, sizeof(cmd.path), "%s", page.items[selected]);
          } else if (view == PLAYLIST_TRACKS && collection.playlist_name[0]) {
            cmd.cmd = PLAYLIST_PLAY;
            snprintf(cmd.path, sizeof(cmd.path), "%s",
                     collection.playlist_name);
          } else
            continue;
          break;
        case 'f':
          if (view)
            continue;
          cmd.cmd = FAVORITE;
          break;
        case 'F':
          view = FAVOURITES;
          help = false;
          offset = selected = 0;
          if (page_request(&collection, view, 0, &page) < 0)
            quit = true;
          break;
        case 'h':
        case 'H':
          view = RECENT;
          help = false;
          offset = selected = 0;
          if (page_request(&collection, view, 0, &page) < 0)
            quit = true;
          break;
        case '/':
        case 'o':
        case 'O':
        case 11:
          prompt.mode = key == '/'  ? SEARCH_PROMPT
                        : key == 11 ? COMMAND_PROMPT
                                    : FILE_PROMPT;
          prompt.text[0] = 0;
          help = false;
          break;
        case NCKEY_BUTTON1: {
          int rows = ncplane_dim_y(notcurses_stdplane(nc)),
              cols = ncplane_dim_x(notcurses_stdplane(nc));
          int x = cols >= 60 ? 4 : 1, w = cols - 2 * x;
          if (!view && s.duration_us > 0 && input.y == rows - 4 &&
              input.x >= x && input.x < x + w) {
            cmd.cmd = SEEK_ABS;
            snprintf(
                cmd.path, sizeof(cmd.path), "%lld",
                (long long)(s.duration_us *
                            ((input.x - x) / (double)(w > 1 ? w - 1 : 1))));
          } else if (!view && input.y == rows - 2)
            cmd.cmd = TOGGLE;
          else if (view == EQ && w > 1 && s.eq.count) {
            double hz =
                20 *
                pow(1000., fmax(0, fmin(1, (input.x - x) / (double)(w - 1))));
            selected = 0;
            for (int i = 1; i < s.eq.count; i++)
              if (fabs(log(s.eq.band[i].hz / hz)) <
                  fabs(log(s.eq.band[selected].hz / hz)))
                selected = i;
            cmd.cmd = EQ;
            cmd.number = selected;
            double gain =
                (rows / 2 - input.y) * 18. / (rows > 12 ? (rows - 9) / 2 : 1);
            snprintf(cmd.path, sizeof(cmd.path), "%.1f",
                     fmax(-18, fmin(18, gain)));
          }
          break;
        }
        case 'i':
        case 'I':
          sleeve_destroy(&sleeve);
          gallery_clear(&collection);
          editor_run(nc, fd, controls, &s);
          break;
        case 's':
        case 'S':
          view = BACKGROUND;
          selected = 0;
          help = false;
          break;
        case 'q':
        case 'Q':
          quit = true;
          break;
        case '?':
          help = !help;
          break;
        case NCKEY_ESC:
          if (help)
            help = false;
          else if (view == ALBUM_TRACKS || view == PLAYLIST_TRACKS) {
            view = ALBUMS;
            selected = offset = 0;
            page_request(&collection, view, offset, &page);
          } else
            view = 0;
          break;
        case 'e':
        case 'E':
          view = EQ;
          selected = 0;
          help = false;
          break;
        case 'x':
          if (view != EQ)
            continue;
          cmd.cmd = EQ_BYPASS;
          break;
        case 'l':
        case 'L':
          view = FETCH;
          help = false;
          break;
        case 'b':
        case 'B':
        case 't':
        case 'T':
        case 'u':
        case 'U':
          view = (key == 'b' || key == 'B')   ? ALBUMS
                 : (key == 't' || key == 'T') ? BROWSE
                                              : QUEUE;
          help = false;
          offset = selected = 0;
          if (page_request(&collection, view, 0, &page) < 0)
            quit = true;
          break;
        case NCKEY_UP:
        case NCKEY_DOWN:
          if (view == QUEUE && ncinput_ctrl_p(&input)) {
            cmd.cmd = QUEUE_MOVE;
            cmd.number = key == NCKEY_UP ? -1 : 1;
            if (exchange(controls, cmd, &s) >= 0)
              page_request(&collection, view, offset, &page);
            cmd.cmd = 0;
            break;
          }
          if (view == BACKGROUND) {
            selected = (selected + 9 + (key == NCKEY_UP ? -1 : 1)) % 9;
            break;
          }
          if (view == EQ && selected < s.eq.count) {
            cmd.cmd = EQ;
            cmd.number = selected;
            snprintf(cmd.path, sizeof(cmd.path), "%.1f",
                     s.eq.band[selected].gain + (key == NCKEY_UP ? .5 : -.5));
            break;
          }
          if (!is_page(view))
            continue;
          if (key == NCKEY_UP && selected > 0)
            --selected;
          else if (key == NCKEY_DOWN && selected + 1 < page.count)
            ++selected;
          else {
            int step = view == ALBUMS ? 4 : 8;
            int next = offset + (key == NCKEY_UP ? -step : step);
            State candidate;
            if (next >= 0 &&
                page_request(&collection, view, next, &candidate) == 0 &&
                candidate.count) {
              offset = next;
              page = candidate;
              selected = key == NCKEY_UP ? page.count - 1 : 0;
            }
          }
          break;
        case NCKEY_ENTER:
        case '\n':
          if (view == BACKGROUND) {
            if (selected == 0) {
              cmd.cmd = BACKGROUND;
              cmd.number = !s.background;
            }
            if (selected == 1) {
              cmd.cmd = SHUFFLE;
              cmd.number = !s.shuffle;
            }
            if (selected == 2) {
              cmd.cmd = REPEAT;
              cmd.number = (s.repeat + 1) % 3;
            }
            if (selected == 4) {
              cmd.cmd = REPLAYGAIN;
              cmd.number = !s.replaygain;
            }
            if (selected == 5) {
              cmd.cmd = RESAMPLER;
              cmd.number = !s.resampler;
            }
            if (selected == 6) {
              cmd.cmd = MOTION;
              cmd.number = !s.reduced_motion;
            }
            if (selected == 7) {
              cmd.cmd = SPECTRUM;
              cmd.number = !s.visualize;
            }
            break;
          }
          if (view == PLAYLISTS && page.count) {
            snprintf(collection.playlist, sizeof(collection.playlist), "%lld",
                     (long long)page.ids[selected]);
            snprintf(collection.playlist_name, sizeof(collection.playlist_name),
                     "%.128s", page.items[selected]);
            view = PLAYLIST_TRACKS;
            selected = offset = 0;
            page_request(&collection, view, offset, &page);
            break;
          }
          if (view == ALBUMS && page.count) {
            snprintf(collection.album, sizeof(collection.album), "%lld",
                     (long long)page.ids[selected]);
            view = ALBUM_TRACKS;
            selected = offset = 0;
            page_request(&collection, view, offset, &page);
            break;
          }
          if ((view != BROWSE && view != ALBUM_TRACKS &&
               view != PLAYLIST_TRACKS) ||
              !page.count)
            continue;
          cmd.cmd = PICK;
          cmd.number = (int)page.ids[selected];
          view = 0;
          break;
        case 'd':
          if (view != QUEUE || !page.count)
            continue;
          if (exchange(
                  controls,
                  (Request){.cmd = REMOVE, .number = (int)page.ids[selected]},
                  &s) < 0)
            quit = true;
          selected = 0;
          exchange(controls, (Request){.cmd = view, .number = offset}, &page);
          break;
        case 'n':
        case 'N':
          cmd.cmd = NEXT;
          break;
        case 'p':
        case 'P':
          cmd.cmd = PREVIOUS;
          break;
        case NCKEY_RESIZE:
          notcurses_refresh(nc, NULL, NULL);
          break;
        case ' ':
          cmd.cmd = TOGGLE;
          break;
        case NCKEY_LEFT:
        case NCKEY_RIGHT:
          if (view == BACKGROUND && selected == 8) {
            cmd.cmd = LYRIC_OFFSET;
            cmd.number = s.offset_ms + (key == NCKEY_LEFT ? -50 : 50);
            break;
          }
          if (view == EQ && s.eq.count) {
            selected = (selected + s.eq.count + (key == NCKEY_LEFT ? -1 : 1)) %
                       s.eq.count;
            break;
          }
          cmd.cmd = SEEK;
          cmd.number = key == NCKEY_LEFT ? -5 : 5;
          break;
        case '+':
        case '-':
          cmd.cmd = VOLUME;
          cmd.number = s.volume + (key == '+' ? 5 : -5);
          if (cmd.number > 100)
            cmd.number = 100;
          if (cmd.number < 0)
            cmd.number = 0;
          break;
        default:
          continue;
        }
        if (cmd.cmd && exchange(controls, cmd, &s) < 0) {
          result = 1;
          quit = true;
          break;
        }
        if (cmd.cmd && s.error)
          snprintf(prompt.notice, sizeof(prompt.notice), "%.*s", 191,
                   s.message);
        dirty = true;
      }
    }
  }
  if (prompt.plane)
    ncplane_destroy(prompt.plane);
  sleeve_destroy(&sleeve);
  gallery_clear(&collection);
  images_close(collection.images);
  notcurses_stop(nc);
  close(controls);
  return result;
}
