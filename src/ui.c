#include "commands.h"
#include "editor.h"
#include "motion.h"
#include "player.h"
#include "theme.h"
#include "visual.h"
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <notcurses/notcurses.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

#define FRAME_MS 16
#define MAX_TILES 4
#define MAX_PALETTE 8

typedef struct {
  int64_t id;
  char path[PATH_MAX];
  char artist[256];
  struct ncvisual *image;
  struct ncplane *plane;
} Tile;

typedef struct {
  Tile tiles[MAX_TILES];
  int rows, cols, control, last_view;
  Images *images;
  Transition theme;
  Motion selection, view_mix, lyric_fade;
  float spectrum[32];
  struct ncplane *title;
  struct ncvisual *title_image;
  char title_text[48];
  int title_rows, title_cols;
  char album[32], search[256], playlist[32], playlist_name[129];
  char last_lyric[384];
} Collection;

typedef struct {
  int mode;
  char text[PATH_MAX], notice[192];
  struct ncplane *plane;
} Prompt;

typedef struct {
  bool open;
  char text[256], notice[160];
  int selected, count;
  const Command *matches[MAX_PALETTE];
  Motion slide;
  struct ncplane *plane;
} Palette;

enum { FILE_PROMPT = 1, SEARCH_PROMPT, PLAYLIST_PROMPT };

/* ---------- text and colour helpers ---------- */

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

static int cells(const char *s) {
  mbstate_t mb = {0};
  int total = 0;
  while (*s) {
    wchar_t ch;
    size_t n = mbrtowc(&ch, s, MB_CUR_MAX, &mb);
    if (n == (size_t)-1 || n == (size_t)-2) {
      mb = (mbstate_t){0};
      n = 1;
      ch = 0xfffd;
    }
    s += n;
    int width = wcwidth(ch);
    if (width > 0)
      total += width;
  }
  return total;
}

static void fill(struct ncplane *p, int y, int x, int rows, int cols,
                 unsigned bg) {
  if (rows < 1 || cols < 1 || y < 0 || x < 0)
    return;
  int height = (int)ncplane_dim_y(p), width = (int)ncplane_dim_x(p);
  if (y >= height || x >= width)
    return;
  if (y + rows > height)
    rows = height - y;
  if (x + cols > width)
    cols = width - x;
  ncplane_set_bg_rgb(p, bg);
  ncplane_set_fg_rgb(p, bg);
  ncplane_set_styles(p, NCSTYLE_NONE);
  char spaces[257];
  memset(spaces, ' ', sizeof(spaces) - 1);
  spaces[sizeof(spaces) - 1] = 0;
  for (int i = 0; i < rows; i++)
    for (int done = 0; done < cols;) {
      int take = cols - done;
      if (take > 256)
        take = 256;
      ncplane_putnstr_yx(p, y + i, x + done, (size_t)take, spaces);
      done += take;
    }
}

/* Cider-style eyebrows use wide uppercase tracking. */
static void eyebrow(struct ncplane *p, int y, int x, int width, const char *s,
                    unsigned color) {
  char spaced[160];
  size_t out = 0;
  for (const unsigned char *c = (const unsigned char *)s;
       *c && out + 2 < sizeof(spaced); c++) {
    if (*c == ' ') {
      if (out && spaced[out - 1] != ' ')
        spaced[out++] = ' ';
      spaced[out++] = ' ';
    } else {
      if (out && spaced[out - 1] != ' ')
        spaced[out++] = ' ';
      spaced[out++] = (char)toupper(*c);
    }
  }
  spaced[out] = 0;
  label(p, y, x, 2, "●", color, true);
  label(p, y, x + 2, width - 2, spaced, color, false);
}

static void label_right(struct ncplane *p, int y, int right, int width,
                        const char *s, unsigned color, bool bold) {
  int used = cells(s);
  int x = right - used;
  if (x < 0)
    x = 0;
  label(p, y, x, width, s, color, bold);
}

static void format_time(char *out, size_t size, int64_t us) {
  if (us < 0)
    us = 0;
  int sec = (int)(us / 1000000);
  snprintf(out, size, "%d:%02d", sec / 60, sec % 60);
}

static void metrics(int cols, int *x, int *w) {
  int left = cols >= 90 ? 7 : 3;
  int width = cols - 2 * left;
  if (width > 140) {
    left += (width - 140) / 2;
    width = 140;
  }
  *x = left;
  *w = width;
}

static bool cards_invalid(int width, int height) {
  return width < 6 || height < 5;
}

static int rows_spacing(int height, int count) {
  if (count < 1)
    return 1;
  int spacing = height / count;
  if (spacing < 1)
    spacing = 1;
  if (spacing > 2)
    spacing = 2;
  return spacing;
}

static int64_t audible_position(const State *s, int64_t state_ms, int64_t now) {
  if (!s->playing || s->duration_us <= 0)
    return s->position_us;
  int64_t position = s->position_us + (now - state_ms) * 1000;
  if (position > s->duration_us)
    position = s->duration_us;
  return position;
}

static bool on_off(const char *arg, int *value) {
  if (!strcasecmp(arg, "on") || !strcasecmp(arg, "true") ||
      !strcasecmp(arg, "yes")) {
    *value = 1;
    return true;
  }
  if (!strcasecmp(arg, "off") || !strcasecmp(arg, "false") ||
      !strcasecmp(arg, "no")) {
    *value = 0;
    return true;
  }
  return false;
}

/* ---------- animations and view titles ---------- */

static bool animations_active(Collection *c, Palette *p, const State *s) {
  return s->playing || c->theme.moving || motion_active(&c->selection) ||
         motion_active(&c->view_mix) || motion_active(&c->lyric_fade) ||
         motion_active(&p->slide);
}

static const char *view_name(int view) {
  switch (view) {
  case BROWSE:
    return "Tracks";
  case ALBUMS:
    return "Albums";
  case ALBUM_TRACKS:
    return "Album";
  case FAVOURITES:
    return "Favourites";
  case RECENT:
    return "Recently Played";
  case PLAYLISTS:
    return "Playlists";
  case PLAYLIST_TRACKS:
    return "Playlist";
  case QUEUE:
    return "Up Next";
  case FETCH:
    return "Lyrics";
  case EQ:
    return "Equalizer";
  case BACKGROUND:
    return "Settings";
  default:
    return "Now Playing";
  }
}

static void title_destroy(Collection *c) {
  if (c->title)
    ncplane_destroy(c->title);
  ncvisual_destroy(c->title_image);
  c->title = NULL;
  c->title_text[0] = 0;
}

static void title_layout(Collection *c, struct notcurses *nc, int view,
                         int rows, int cols, int x, int width) {
  if (view == 0 || rows < 22 || !notcurses_canpixel(nc)) {
    title_destroy(c);
    return;
  }
  const char *text = view_name(view);
  if (!c->title || strcmp(c->title_text, text) || c->title_rows != rows ||
      c->title_cols != cols) {
    title_destroy(c);
    c->title = headline_plane(nc, text, 2, x, 4, width, &c->title_image);
    snprintf(c->title_text, sizeof(c->title_text), "%s", text);
    c->title_rows = rows;
    c->title_cols = cols;
  }
}

/* ---------- artwork and gallery ---------- */

static void gallery_clear(Collection *c) {
  for (int i = 0; i < MAX_TILES; i++)
    if (c->tiles[i].plane) {
      ncplane_destroy(c->tiles[i].plane);
      c->tiles[i].plane = NULL;
    }
}

static void gallery(struct notcurses *nc, Collection *c, const State *page,
                    int top, int bottom) {
  int cols = (int)ncplane_dim_x(notcurses_stdplane(nc));
  int gx, gw;
  metrics(cols, &gx, &gw);
  int columns = gw >= 110 ? 4 : gw >= 56 ? 2 : 1;
  int lines = (MAX_TILES + columns - 1) / columns;
  int gapx = 3, gapy = 2;
  int card_w = (gw - gapx * (columns - 1)) / columns;
  int area_h = bottom - top;
  double cell = 0.45;
  ncvgeom geo;
  if (ncvisual_geom(nc, NULL, NULL, &geo) == 0 && geo.cdimx && geo.cdimy)
    cell = (double)geo.cdimx / geo.cdimy;
  int image_w = card_w - 2;
  int image_h = (int)lround(image_w * cell);
  int card_h = image_h + 4;
  int max_card_h = (area_h - gapy * (lines - 1)) / lines;
  if (card_h > max_card_h) {
    card_h = max_card_h;
    image_h = card_h - 4;
  }
  if (cards_invalid(card_w, card_h)) {
    struct ncplane *p = notcurses_stdplane(nc);
    int64_t now = motion_now();
    double glide = motion_value(&c->selection, now);
    if (!page->count)
      label(p, top, 3, cols - 6, "Your collection is waiting.", 0xf3ebfa, true);
    for (int i = 0; i < page->count && i < 8; i++) {
      int y = top + i;
      double near = 1.0 - fabs(glide - i);
      if (near < 0)
        near = 0;
      label(p, y, 3, cols - 6, page->items[i],
            perceptual_mix(0xb5a7c1, 0xfff8ff, near), near > .5);
    }
    return;
  }
  if (c->rows != (int)ncplane_dim_y(notcurses_stdplane(nc)) ||
      c->cols != cols) {
    gallery_clear(c);
    c->rows = (int)ncplane_dim_y(notcurses_stdplane(nc));
    c->cols = cols;
  }
  int y0 = top;
  int64_t now = motion_now();
  double glide = motion_value(&c->selection, now);
  for (int i = 0; i < MAX_TILES; i++) {
    Tile *t = &c->tiles[i];
    int64_t id = i < page->count ? page->ids[i] : 0;
    if (t->id != id) {
      if (t->plane)
        ncplane_destroy(t->plane);
      *t = (Tile){.id = id};
      State detail;
      if (id &&
          exchange(c->control, (Request){.cmd = DETAIL, .number = (int)id},
                   &detail) == 0 &&
          !detail.error) {
        snprintf(t->path, sizeof(t->path), "%s", detail.track);
        snprintf(t->artist, sizeof(t->artist), "%s", detail.artist);
      }
    }
    if (!id)
      continue;
    int x = gx + (i % columns) * (card_w + gapx);
    int y = y0 + (i / columns) * (card_h + gapy);
    unsigned accent = 0;
    struct ncvisual *img = image_get(c->images, i + 1, t->path, &accent);
    if (img != t->image && t->plane) {
      ncplane_destroy(t->plane);
      t->plane = NULL;
    }
    t->image = img;
    if (!t->plane && img && card_w >= 4 && image_h >= 2)
      t->plane = image_place(nc, img, y + 1, x + 1, image_h, card_w - 2);
    double near = 1.0 - fabs(glide - i);
    if (near < 0)
      near = 0;
    if (near > 1)
      near = 1;
    unsigned base = 0x191622;
    unsigned card =
        perceptual_mix(base, accent ? accent : 0x8e6cab, .035 + .10 * near);
    struct ncplane *p = notcurses_stdplane(nc);
    fill(p, y, x, card_h, card_w, card);
    if (near > .02)
      fill(p, y - 1, x, 1, (int)round((card_w - 2) * near) + 2,
           perceptual_mix(base, accent ? accent : 0x8e6cab, .55));
    if (!img && image_h >= 3)
      label(p, y + image_h / 2 + 1, x + 2, card_w - 4, "♪", 0x8d7aa0, true);
    label(p, y + card_h - 2, x + 1, card_w - 2, page->items[i],
          perceptual_mix(0xb6a8c2, 0xfff8ff, near), near > .5);
    label(p, y + card_h - 1, x + 1, card_w - 2, t->artist, 0x8f819c, false);
  }
  if (!page->count) {
    struct ncplane *p = notcurses_stdplane(nc);
    int middle = (top + bottom) / 2;
    label(p, middle - 1, 2, cols - 4, "Your collection is waiting.", 0xf3ebfa,
          true);
    label(p, middle + 1, 2, cols - 4,
          "Press O to choose a folder, or : and run scan.", 0xa79ab2, false);
  }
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

/* ---------- playback bar ---------- */

static int bar_top(int rows) { return rows - 4; }

static void playbar(struct notcurses *nc, const State *s, int64_t state_ms,
                    int64_t now, unsigned accent) {
  struct ncplane *p = notcurses_stdplane(nc);
  int rows = (int)ncplane_dim_y(p), cols = (int)ncplane_dim_x(p);
  if (rows < 13)
    return;
  int x, w;
  metrics(cols, &x, &w);
  int bar = bar_top(rows);
  int64_t position = audible_position(s, state_ms, now);
  double played = s->duration_us > 0
                      ? fmin(1, fmax(0, position / (double)s->duration_us))
                      : 0;
  unsigned surface = 0x14111a;
  fill(p, bar, 0, 4, cols, surface);
  fill(p, bar - 1, x, 1, w, 0x241d2d);
  int head = x + (int)round(played * (w - 1));
  for (int i = 0; i < w; i++) {
    if (i == head - x)
      continue;
    label(p, bar, x + i, 1, "━",
          i < head - x ? perceptual_mix(accent, 0xffffff, .12) : 0x3a3047,
          false);
  }
  if (w > 0)
    label(p, bar, head, 1, "●", accent, true);

  char left[64], right[64];
  format_time(left, sizeof(left), position);
  format_time(right, sizeof(right), s->duration_us);
  label(p, bar + 1, x, 10, left, 0x9d91aa, false);
  label_right(p, bar + 1, x + w, 10, right, 0x9d91aa, false);

  const char *title = s->title[0] ? s->title : "Nothing playing";
  char meta[600];
  if (s->artist[0])
    snprintf(meta, sizeof(meta), "%s  ·  %s", title, s->artist);
  else
    snprintf(meta, sizeof(meta), "%s", title);
  int side = w >= 96 ? w / 3 : 0;
  if (side > 8)
    label(p, bar + 2, x, side, meta, s->track[0] ? 0xf6effb : 0x8d8199, true);

  int center = cols / 2;
  unsigned control = perceptual_mix(accent, 0xffffff, .1);
  label(p, bar + 2, center - 10, 2, "⏮", 0xe9dff3, false);
  label(p, bar + 2, center, 2, s->playing ? "⏸" : "▶", control, true);
  label(p, bar + 2, center + 10, 2, "⏭", 0xe9dff3, false);
  if (side > 0) {
    label(p, bar + 2, center - 16, 2, s->shuffle ? "⇄" : " ", accent, false);
    label(p, bar + 2, center + 16, 2,
          s->repeat == 1   ? "↺"
          : s->repeat == 2 ? "∞"
                           : " ",
          accent, false);
  }
  if (cols >= 64) {
    int volume = s->volume;
    char vbuf[32];
    snprintf(vbuf, sizeof(vbuf), "%d%%", volume);
    int vx = x + w - 18;
    fill(p, bar + 2, vx, 1, 8, surface);
    for (int i = 0; i < 5; i++)
      label(p, bar + 2, vx + i, 1, i * 20 < volume ? "█" : "░",
            i * 20 < volume ? accent : 0x4a4053, false);
    label(p, bar + 2, vx + 7, 10, vbuf, 0xa99bb5, false);
    label(p, bar + 2, x + w - 2, 2, s->favourite ? "♥" : "♡",
          s->favourite ? accent : 0x6f637d, false);
  }
}

/* ---------- page content ---------- */

static void draw_list(struct notcurses *nc, Collection *c, const State *page,
                      int top, int bottom, unsigned accent) {
  struct ncplane *p = notcurses_stdplane(nc);
  int cols = (int)ncplane_dim_x(p);
  int x, w;
  metrics(cols, &x, &w);
  if (!page->count) {
    int middle = (top + bottom) / 2;
    label(p, middle - 1, 3, cols - 6, "Nothing here yet.", 0xf3ebfa, true);
    label(p, middle + 1, 3, cols - 6,
          "Press : to run a command, or O to open a folder.", 0xa79ab2, false);
    return;
  }
  int row_h = rows_spacing(bottom - top, page->count);
  int64_t now = motion_now();
  double glide = motion_value(&c->selection, now);
  for (int i = 0; i < page->count; i++) {
    int y = top + i * row_h;
    double near = 1.0 - fabs(glide - i);
    if (near < 0)
      near = 0;
    if (near > 1)
      near = 1;
    if (near > .02 && row_h == 1)
      fill(p, y, x - 2, 1, w + 2, perceptual_mix(0x17131f, accent, .10 * near));
    if (near > .02 && row_h > 1)
      fill(p, y - 1, x - 2, row_h, w + 2,
           perceptual_mix(0x17131f, accent, .08 * near));
    if (near > .02)
      label(p, y, x - 2, 2, "▌", perceptual_mix(0x4b3d5f, accent, near), true);
    label(p, y, x, w, page->items[i], perceptual_mix(0xb5a7c1, 0xfff8ff, near),
          near > .5);
  }
}

static void settings_view(struct notcurses *nc, Collection *c, const State *s,
                          int top, int bottom, unsigned accent) {
  struct ncplane *p = notcurses_stdplane(nc);
  int cols = (int)ncplane_dim_x(p);
  int x, w;
  metrics(cols, &x, &w);
  const char *names[] = {
      "Continue after closing", "Shuffle",          "Repeat",
      "Audio output",           "Track ReplayGain", "Resampling filter",
      "Reduced motion",         "Spectrum",         "Lyric offset"};
  char offset[32];
  snprintf(offset, sizeof(offset), "%+d ms", s->offset_ms);
  const char *values[] = {s->background ? "On" : "Off",
                          s->shuffle ? "On" : "Off",
                          s->repeat == 1   ? "Track"
                          : s->repeat == 2 ? "Queue"
                                           : "Off",
                          s->format[0] ? s->format
                                       : "PipeWire · 48 kHz · F32 stereo",
                          s->replaygain ? "On" : "Off",
                          s->resampler ? "64 taps" : "32 taps",
                          s->reduced_motion ? "On" : "Off",
                          s->visualize ? "On" : "Off",
                          offset};
  int row_h = rows_spacing(bottom - top, 9);
  int64_t now = motion_now();
  double glide = motion_value(&c->selection, now);
  for (int i = 0; i < 9; i++) {
    int y = top + i * row_h;
    double near = 1.0 - fabs(glide - i);
    if (near < 0)
      near = 0;
    if (near > 1)
      near = 1;
    if (near > .02)
      fill(p, y - 1, x - 2, row_h + 1, w + 4,
           perceptual_mix(0x17131f, accent, .085 * near));
    if (near > .02)
      label(p, y, x - 2, 2, "▌", perceptual_mix(0x4b3d5f, accent, near), true);
    label(p, y, x, w - 30, names[i], perceptual_mix(0xb8a9c4, 0xfff8ff, near),
          near > .45);
    label_right(p, y, x + w, 29, values[i], 0x9b8da8, false);
    if (i != 8)
      fill(p, y + row_h - 1, x, 1, w, 0x231d2d);
  }
  label(p, bottom - 1, x, w,
        "Enter changes   ·   ← → adjusts value   ·   : for commands", 0x7f738c,
        false);
}

static void eq_view(struct notcurses *nc, const State *s, int selected, int top,
                    int bottom, unsigned accent) {
  struct ncplane *p = notcurses_stdplane(nc);
  int cols = (int)ncplane_dim_x(p);
  int x, w;
  metrics(cols, &x, &w);
  int mid = (top + bottom) / 2;
  int h = (bottom - top) / 2 - 1;
  if (h < 2)
    h = 2;
  Bank bank = eq_design(&s->eq);
  for (int i = 0; i < w; i++) {
    double hz = 20 * pow(1000., i / (double)(w > 1 ? w - 1 : 1));
    double db = eq_response(&bank, hz);
    int y = mid - (int)round(fmin(1, fmax(-1, db / 18)) * h);
    if (y < top)
      y = top;
    if (y > bottom - 2)
      y = bottom - 2;
    for (int yy = y; yy < mid; yy++)
      fill(p, yy, x + i, 1, 1,
           perceptual_mix(0x1a1423,
                          perceptual_mix(accent, 0xc084fc,
                                         (double)i / (w > 1 ? w - 1 : 1)),
                          .18));
    label(p, y, x + i, 1, "━", perceptual_mix(accent, 0xffffff, .06), true);
  }
  for (int grid = -12; grid <= 12; grid += 6) {
    int y = mid - (int)round(grid / 18. * h);
    fill(p, y, x, 1, w, 0x231d2d);
  }
  label_right(p, mid, x + w, 5, "0 dB", 0x615768, false);
  label(
      p, bottom - 2, x, w,
      "20 Hz                              1 kHz                        20 kHz",
      0x7f738c, false);
  if (selected >= 0 && selected < s->eq.count) {
    Band b = s->eq.band[selected];
    char desc[160];
    snprintf(desc, sizeof(desc), "%s  ·  %.0f Hz  ·  %+.1f dB  ·  Q %.2f",
             s->eq.bypass ? "Bypassed" : "Peaking", b.hz, b.gain, b.q);
    label(p, bottom, x, w, desc, 0xf8ecff, true);
  }
  label(p, top - 1, x, w, "↑ ↓ gain    ← → band    X bypass    : commands",
        0x8b7d97, false);
}

static void lyrics_view(struct notcurses *nc, Collection *c, const State *s,
                        int top, int bottom, unsigned accent) {
  struct ncplane *p = notcurses_stdplane(nc);
  int cols = (int)ncplane_dim_x(p);
  int x, w;
  metrics(cols, &x, &w);
  const char *title = s->title[0] ? s->title : "Lyrics";
  int64_t now = motion_now();
  double glow = motion_value(&c->lyric_fade, now);
  label(p, top + 1, x, w, title, 0xf6effb, true);
  if (s->artist[0])
    label(p, top + 2, x, w, s->artist, 0x9f92ab, false);
  fill(p, top + 3, x, 1, 40, perceptual_mix(0x17131f, accent, .55));
  if (!s->lyric[1][0]) {
    label(p, (top + bottom) / 2, x, w,
          s->source[0] && strcmp(s->source, "No lyrics available")
              ? s->source
              : "No lyrics yet.",
          0xcfc3d9, false);
    label(p, (top + bottom) / 2 + 2, x, w,
          "Press : and run lyrics to search again.", 0x8f829b, false);
  } else {
    int mid = (top + bottom) / 2;
    label(p, mid - 3, x, w, s->lyric[0], 0x786d85, false);
    label(p, mid, x, w, s->lyric[1], 0xf2e9fa, true);
    if (s->lit > 0) {
      char prefix[384];
      snprintf(prefix, sizeof(prefix), "%.*s", s->lit, s->lyric[1]);
      label(p, mid, x, w, prefix,
            perceptual_mix(accent, 0xffffff, .10 + .12 * glow), true);
    }
    label(p, mid + 3, x, w, s->lyric[2], 0x786d85, false);
  }
  if (s->lyric[1][0]) {
    if (s->credit[0])
      label(p, bottom - 5, x, w, s->credit, accent, false);
    else
      label(p, bottom - 5, x, w, s->source, accent, false);
    label(p, bottom - 4, x, w, s->song_url, 0x8f7e9d, false);
    label(p, bottom - 3, x, w, s->curator_url, 0x8f7e9d, false);
  }
}

static void help_view(struct notcurses *nc) {
  struct ncplane *p = notcurses_stdplane(nc);
  int rows = (int)ncplane_dim_y(p), cols = (int)ncplane_dim_x(p);
  int x, w;
  metrics(cols, &x, &w);
  int top = rows >= 26 ? 5 : 3;
  const char *keys[] = {"Space           Play / pause",
                        "← →             Seek",
                        "↑ ↓ / J K       Navigate",
                        "Enter           Activate",
                        "Esc             Back",
                        "B               Albums",
                        "T               Tracks",
                        "U               Queue",
                        "G               Playlists",
                        "L               Lyrics",
                        "E               Equalizer",
                        "S               Settings",
                        "I               Lyrics editor",
                        "N / P           Next / previous",
                        "F / H           Favourites / history",
                        "A               Add to playlist",
                        "C               Create playlist",
                        ":               Command palette",
                        "/               Search",
                        "O               Open folder",
                        "Q               Close interface"};
  int columns = cols >= 90 ? 2 : 1;
  int rows_per = (sizeof(keys) / sizeof(*keys) + columns - 1) / columns;
  for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); i++)
    label(p, top + (int)(i % rows_per) * 2,
          x + (int)(i / rows_per) * (w / columns + 2), w / columns, keys[i],
          0xd8ccdf, false);
  label(p, rows - 6, x, w,
        "The interface is intentionally quiet. Press ? to close this card.",
        0x8b7d97, false);
}

/* ---------- palette ---------- */

static void palette_refresh(Palette *p) {
  p->count = command_suggest(p->text, p->matches, MAX_PALETTE);
  if (p->selected >= p->count)
    p->selected = p->count ? p->count - 1 : 0;
}

static void palette_open(Palette *p, int64_t now) {
  p->open = true;
  p->text[0] = 0;
  p->selected = 0;
  p->notice[0] = 0;
  motion_set(&p->slide, 0);
  motion_to(&p->slide, 1, 170, MOTION_OUT_CUBIC, now);
  palette_refresh(p);
}

static const Command *palette_choice(Palette *p) {
  if (!p->count)
    return NULL;
  return p->matches[p->selected];
}

static void palette_draw(Palette *p, struct notcurses *nc) {
  if (p->plane) {
    ncplane_destroy(p->plane);
    p->plane = NULL;
  }
  if (!p->open)
    return;
  int rows = (int)ncplane_dim_y(notcurses_stdplane(nc));
  int cols = (int)ncplane_dim_x(notcurses_stdplane(nc));
  int width = cols > 84 ? 78 : cols - 4;
  int height = 4 + (p->count ? p->count : 1);
  if (height > rows - 6)
    height = rows - 6;
  if (height < 4 || width < 20)
    return;
  int64_t now = motion_now();
  double slide = motion_value(&p->slide, now);
  int y = rows - 3 - height + (int)round((1 - slide) * 4);
  if (y < 0)
    y = 0;
  int x = (cols - width) / 2;
  struct ncplane_options opt = {.y = y, .x = x, .rows = height, .cols = width};
  struct ncplane *plane = ncplane_create(notcurses_stdplane(nc), &opt);
  if (!plane)
    return;
  p->plane = plane;
  ncplane_set_bg_rgb(plane, 0x211a2b);
  ncplane_set_base(plane, " ", 0, ncplane_channels(plane));
  fill(plane, 0, 0, height, width, 0x211a2b);
  fill(plane, 0, 0, 1, width, 0x8e6cab);
  unsigned accent = 0xd1a9ff;
  label(plane, 1, 2, 2, ":", accent, true);
  char input[300];
  snprintf(input, sizeof(input), "%s▏", p->text);
  label(plane, 1, 4, width - 6, input, 0xfff8ff, false);
  fill(plane, 2, 2, 1, width - 4, 0x332941);
  int slot = 0;
  for (int i = 0; i < p->count && i < height - 4; i++, slot++) {
    const Command *command = p->matches[i];
    int row = 3 + slot;
    bool chosen = i == p->selected;
    if (chosen) {
      fill(plane, row, 1, 1, width - 2, 0x3b2e4c);
      fill(plane, row, 1, 1, 2, accent);
    }
    char name[96];
    if (command->args[0])
      snprintf(name, sizeof(name), "%s  %s", command->name, command->args);
    else
      snprintf(name, sizeof(name), "%s", command->name);
    label(plane, row, 4, 32, name, chosen ? 0xfff8ff : 0xcbbdd8, chosen);
    label(plane, row, 38, width - 42, command->description,
          chosen ? 0xd8c3ef : 0x8d7f99, false);
  }
  if (!p->count)
    label(plane, 3, 4, width - 8, "No matching command", 0x9b8aa7, false);
  label(plane, height - 1, 2, width - 4,
        p->notice[0] ? p->notice
                     : "↑↓ choose   ⇥ complete   ↵ run   esc dismiss",
        p->notice[0] ? 0xf0a7b8 : 0x887a95, false);
}

/* ---------- command execution ---------- */

static int parse_int(const char *text, int *value) {
  char *end;
  errno = 0;
  long result = strtol(text, &end, 10);
  if (errno || end == text || *end || result < INT32_MIN || result > INT32_MAX)
    return -1;
  *value = (int)result;
  return 0;
}

static void palette_execute(Palette *p, Collection *c, State *s, State *page,
                            int *view, int *selected, int *offset, bool *help,
                            bool *quit) {
  char line[256];
  snprintf(line, sizeof(line), "%s", p->text);
  char *start = line;
  while (isspace((unsigned char)*start))
    start++;
  char *name = start;
  while (*start && !isspace((unsigned char)*start))
    start++;
  if (*start)
    *start++ = 0;
  while (isspace((unsigned char)*start))
    start++;
  const Command *chosen = name[0] ? command_find(name) : NULL;
  if (!chosen)
    chosen = palette_choice(p);
  if (!chosen) {
    snprintf(p->notice, sizeof(p->notice), "No matching command");
    return;
  }
  if ((!name[0] || !command_find(name)) && !*start) {
    snprintf(p->text, sizeof(p->text), "%s%s", chosen->name,
             chosen->args[0] && chosen->args[0] != '[' ? " " : "");
    if (chosen->args[0] && chosen->args[0] != '[') {
      palette_refresh(p);
      snprintf(p->notice, sizeof(p->notice), "Add arguments, then press enter");
      return;
    }
  }
  Request command = {0};
  bool close = true;
  switch (chosen->kind) {
  case COMMAND_VIEW:
    *view = chosen->value;
    *selected = *offset = 0;
    page_request(c, *view, 0, page);
    break;
  case COMMAND_SEARCH:
    if (!*start) {
      snprintf(p->notice, sizeof(p->notice), "Type a search query");
      close = false;
      break;
    }
    snprintf(c->search, sizeof(c->search), "%.*s", 255, start);
    *view = BROWSE;
    *selected = *offset = 0;
    page_request(c, *view, 0, page);
    break;
  case COMMAND_PLAY: {
    if (!*start) {
      snprintf(p->notice, sizeof(p->notice), "Type a path");
      close = false;
      break;
    }
    char absolute[PATH_MAX];
    if (!realpath(start, absolute)) {
      snprintf(p->notice, sizeof(p->notice), "Cannot open: %s",
               strerror(errno));
      close = false;
      break;
    }
    command.cmd = PLAY;
    snprintf(command.path, sizeof(command.path), "%s", absolute);
    break;
  }
  case COMMAND_SEEK: {
    int seconds;
    if (parse_int(start, &seconds) < 0) {
      snprintf(p->notice, sizeof(p->notice), "Seek takes whole seconds");
      close = false;
      break;
    }
    command.cmd = SEEK;
    command.number = seconds;
    break;
  }
  case COMMAND_VOLUME: {
    int volume;
    if (parse_int(start, &volume) < 0 || volume < 0 || volume > 100) {
      snprintf(p->notice, sizeof(p->notice), "Volume is 0–100");
      close = false;
      break;
    }
    command.cmd = VOLUME;
    command.number = volume;
    break;
  }
  case COMMAND_TRANSPORT:
    command.cmd = chosen->value;
    break;
  case COMMAND_CLEAR_QUEUE:
    command.cmd = CLEAR;
    break;
  case COMMAND_FAVOURITE:
    command.cmd = FAVORITE;
    break;
  case COMMAND_SHUFFLE:
  case COMMAND_SPECTRUM:
  case COMMAND_MOTION:
  case COMMAND_BACKGROUND: {
    int value;
    if (!on_off(start, &value)) {
      snprintf(p->notice, sizeof(p->notice), "Expected on or off");
      close = false;
      break;
    }
    command.cmd = chosen->kind == COMMAND_SHUFFLE    ? SHUFFLE
                  : chosen->kind == COMMAND_SPECTRUM ? SPECTRUM
                  : chosen->kind == COMMAND_MOTION   ? MOTION
                                                     : BACKGROUND;
    command.number = value;
    break;
  }
  case COMMAND_REPEAT: {
    int mode = !strcasecmp(start, "track")   ? 1
               : !strcasecmp(start, "queue") ? 2
               : !strcasecmp(start, "off")   ? 0
                                             : -1;
    if (mode < 0) {
      snprintf(p->notice, sizeof(p->notice), "Use off, track or queue");
      close = false;
      break;
    }
    command.cmd = REPEAT;
    command.number = mode;
    break;
  }
  case COMMAND_EQ:
    if (!strcasecmp(start, "bypass"))
      command.cmd = EQ_BYPASS;
    else if (!strcasecmp(start, "flat"))
      command.cmd = EQ_FLAT;
    else {
      snprintf(p->notice, sizeof(p->notice), "Use eq flat or eq bypass");
      close = false;
    }
    break;
  case COMMAND_SCAN: {
    char directory[PATH_MAX];
    if (*start)
      snprintf(directory, sizeof(directory), "%s", start);
    else {
      const char *home = getenv("HOME");
      if (!home || snprintf(directory, sizeof(directory), "%s/Music", home) >=
                       (int)sizeof(directory)) {
        snprintf(p->notice, sizeof(p->notice), "No music directory");
        close = false;
        break;
      }
    }
    if (!realpath(directory, command.path)) {
      snprintf(p->notice, sizeof(p->notice), "Cannot scan: %s",
               strerror(errno));
      close = false;
      break;
    }
    command.cmd = SCAN;
    break;
  }
  case COMMAND_HELP:
    *help = true;
    break;
  case COMMAND_QUIT:
    *quit = true;
    break;
  }
  if (command.cmd && exchange(c->control, command, s) < 0)
    *quit = true;
  if (s->error) {
    snprintf(p->notice, sizeof(p->notice), "%.*s", 150, s->message);
    close = false;
  }
  if (close)
    p->open = false;
}

/* ---------- main composition ---------- */

static void draw(struct notcurses *nc, const State *s, int64_t state_ms,
                 bool help, Sleeve *v, const State *page, int selected,
                 int view, Collection *c, bool full) {
  struct ncplane *p = notcurses_stdplane(nc);
  int rows = (int)ncplane_dim_y(p), cols = (int)ncplane_dim_x(p);
  int x, w;
  metrics(cols, &x, &w);
  int64_t now = motion_now();
  if (view != c->last_view) {
    c->last_view = view;
    if (s->reduced_motion)
      motion_set(&c->view_mix, 1);
    else {
      motion_set(&c->view_mix, 0);
      motion_to(&c->view_mix, 1, 220, MOTION_OUT_CUBIC, now);
    }
    motion_set(&c->selection, selected);
  }
  if (selected != (int)lround(c->selection.to)) {
    if (s->reduced_motion)
      motion_set(&c->selection, selected);
    else
      motion_to(&c->selection, selected, 120, MOTION_OUT_CUBIC, now);
  }
  double reveal = motion_value(&c->view_mix, now);
  int slide = (int)round((1 - reveal) * 3);
  for (int i = 0; i < 32; i++) {
    c->spectrum[i] = s->spectrum[i] > c->spectrum[i] ? s->spectrum[i]
                                                     : c->spectrum[i] * .90f;
  }

  if (w <= 0)
    return;
  unsigned target = v->accent ? v->accent : 0xb18cff;
  if (view && c->theme.to)
    target = c->theme.to;
  unsigned accent = theme_tick(&c->theme, target, now, s->reduced_motion);
  int bar = bar_top(rows);
  int bottom = rows >= 13 ? bar - 2 : rows - 1;
  if (full) {
    ncplane_set_bg_rgb(p, 0x14111b);
    ncplane_set_base(p, " ", 0, ncplane_channels(p));
    ncplane_erase(p);
    double drift = 0.5 + 0.5 * sin(now / 7200.);
    unsigned tones[] = {
        perceptual_mix(0x171320, accent, .18 + .06 * drift),
        perceptual_mix(0x12101a, accent, .05), 0x0f0d16,
        perceptual_mix(0x17131f, accent, .07 + .03 * (1 - drift))};
    uint64_t corners[4] = {0};
    for (int i = 0; i < 4; i++)
      ncchannels_set_bg_rgb(&corners[i], tones[i]);
    ncplane_gradient(p, 0, 0, rows, cols, " ", 0, corners[0], corners[1],
                     corners[2], corners[3]);
    sleeve_layout(v, nc, s, help || view, c->images);
    if (help || view != ALBUMS)
      gallery_clear(c);
    title_layout(c, nc, view, rows, cols, x - 1, w);
    if (c->title) {
      ncplane_move_yx(c->title, (help ? -10 : 2) - slide, x - 1);
      image_refresh(nc, c->title, c->title_image);
    }
  }
  char eyebrow_text[48];
  snprintf(eyebrow_text, sizeof(eyebrow_text), "%s",
           help ? "Keyboard reference" : view_name(view));
  if (full) {
    eyebrow(p, 1, x, w, eyebrow_text, perceptual_mix(accent, 0xffffff, .05));
    if (view == 0 && !help && s->favourite)
      label(p, 1, x + w - 3, 3, "♥", accent, true);

    if (help) {
      help_view(nc);
    } else if (view == ALBUMS) {
      gallery(nc, c, page, c->title ? 8 : 4, bottom);
    } else if (view == BACKGROUND) {
      settings_view(nc, c, s, c->title ? 9 : 4, bottom, accent);
    } else if (view == EQ) {
      eq_view(nc, s, selected, c->title ? 9 : 4, bottom, accent);
    } else if (view == FETCH) {
      lyrics_view(nc, c, s, c->title ? 7 : 3, bottom, accent);
    } else if (is_page(view)) {
      draw_list(nc, c, page, c->title ? 9 : 4, bottom, accent);
      if (view == BROWSE && c->search[0]) {
        char query[280];
        snprintf(query, sizeof(query), "Results for “%s”", c->search);
        label(p, (c->title ? 7 : 2), x + slide, w, query, 0x8f819c, false);
      }
    } else if (s->track[0]) {
      const char *file = strrchr(s->track, '/');
      int y = v->text_y ? v->text_y : (rows > 20 ? rows / 2 - 1 : 3);
      if (!v->type)
        label(p, y + slide, v->text_x, cols - v->text_x - 1,
              s->title[0] ? s->title
              : file      ? file + 1
                          : s->track,
              0xfcf5ff, true);
      bool compact = !v->type && !v->sub;
      if (!v->sub) {
        label(p, y + 2 + slide, v->text_x, cols - v->text_x - 1, s->artist,
              0xc4bcca, false);
        if (s->album[0])
          label(p, y + 3 + slide, v->text_x, cols - v->text_x - 1, s->album,
                0x9c8da8, false);
      } else if (s->album[0]) {
        label(p, y + (v->sub ? 8 : 4) + slide, v->text_x, cols - v->text_x - 1,
              s->album, 0x9c8da8, false);
      }
      if (s->artist[0] || s->album[0])
        fill(p,
             y +
                 (v->sub    ? 10
                  : compact ? 4
                            : 6) +
                 slide,
             v->text_x, 1, 14, perceptual_mix(0x17131f, accent, .65));
    } else {
      int middle = rows / 2;
      label(p, middle - 2, x + slide, w, "The room is quiet.", 0xf6effb, true);
      label(p, middle, x + slide, w,
            "Choose a track from your collection or press :.", 0xa79ab2, false);
      label(p, middle + 2, x + slide, w,
            "O opens a folder · T searches the library", 0x7f738c, false);
    }
  }
  playbar(nc, s, state_ms, now, accent);
  if (view == 0 && s->track[0]) {
    int y = v->text_y ? v->text_y : (rows > 20 ? rows / 2 - 1 : 3);
    int lyric_y = y + (v->sub ? 12 : s->album[0] ? 5 : 8) + slide;
    if (s->lyric[1][0] && lyric_y < bottom) {
      label(p, lyric_y, v->text_x, cols - v->text_x - 1, s->lyric[1], accent,
            true);
      if (s->lit > 0) {
        char prefix[384];
        snprintf(prefix, sizeof(prefix), "%.*s", s->lit, s->lyric[1]);
        label(p, lyric_y, v->text_x, cols - v->text_x - 1, prefix,
              perceptual_mix(accent, 0xffffff, .12), true);
      }
    }
    if (rows >= 22 && s->playing && s->visualize) {
      int base = bottom - 1;
      int bands = 32;
      if (bands > cols - v->text_x - 1)
        bands = cols - v->text_x - 1;
      for (int i = 0; i < bands; i++) {
        label(p, base, v->text_x + i, 1, "·",
              perceptual_mix(accent, 0x0f0d16, .55), false);
        int level = (int)ceilf(c->spectrum[i] * 4);
        for (int j = 0; j < level; j++)
          label(p, base - j, v->text_x + i, 1, "█",
                perceptual_mix(accent, 0xffffff, j == level - 1 ? .18 : 0),
                false);
      }
    }
  }
}

/* ---------- prompts ---------- */

static void prompt_draw(Prompt *p, struct notcurses *nc, int64_t now) {
  (void)now;
  if (p->plane) {
    ncplane_destroy(p->plane);
    p->plane = NULL;
  }
  if (!p->mode && !p->notice[0])
    return;
  int h = (int)ncplane_dim_y(notcurses_stdplane(nc));
  int w = (int)ncplane_dim_x(notcurses_stdplane(nc));
  if (h < 4 || w < 8)
    return;
  int width = w > 80 ? 76 : w - 4;
  struct ncplane_options opt = {
      .y = h - 4, .x = (w - width) / 2, .rows = 3, .cols = width};
  p->plane = ncplane_create(notcurses_stdplane(nc), &opt);
  if (!p->plane)
    return;
  ncplane_set_bg_rgb(p->plane, 0x2b2137);
  ncplane_set_base(p->plane, " ", 0, ncplane_channels(p->plane));
  fill(p->plane, 0, 0, 3, width, 0x2b2137);
  fill(p->plane, 0, 0, 1, width, 0xb78cff);
  label(p->plane, 0, 2, width - 4,
        p->mode == FILE_PROMPT     ? "OPEN"
        : p->mode == SEARCH_PROMPT ? "SEARCH"
                                   : "NEW PLAYLIST",
        0xe6cfff, true);
  label(p->plane, 1, 2, width - 4, p->mode ? p->text : p->notice, 0xfff8ff,
        false);
  label(p->plane, 2, 2, width - 4, "Enter confirm   ·   Esc dismiss", 0x9b8aa8,
        false);
}

static bool structural_change(const State *a, const State *b, int view) {
  if (strcmp(a->track, b->track) || strcmp(a->title, b->title) ||
      strcmp(a->artist, b->artist) || strcmp(a->album, b->album) ||
      strcmp(a->format, b->format) || a->scanning != b->scanning ||
      memcmp(&a->eq, &b->eq, sizeof(a->eq)))
    return true;
  if (view == FETCH &&
      (strcmp(a->lyric[1], b->lyric[1]) || strcmp(a->source, b->source) ||
       strcmp(a->credit, b->credit)))
    return true;
  if (view == BACKGROUND &&
      (a->background != b->background || a->shuffle != b->shuffle ||
       a->repeat != b->repeat || a->replaygain != b->replaygain ||
       a->resampler != b->resampler || a->reduced_motion != b->reduced_motion ||
       a->visualize != b->visualize || a->offset_ms != b->offset_ms))
    return true;
  return false;
}

/* ---------- event loop ---------- */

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
  Palette palette = {0};
  motion_set(&collection.selection, 0);
  motion_set(&collection.view_mix, 1);
  motion_set(&collection.lyric_fade, 1);
  motion_set(&palette.slide, 0);
  notcurses_mice_enable(nc, NCMICE_BUTTON_EVENT | NCMICE_DRAG_EVENT);
  State page = {0};
  int view = 0, selected = 0, offset = 0;
  int result = 0;
  int64_t state_ms = motion_now(), last_full = 0;
  bool force_full = true;
  struct pollfd fds[] = {{fd, POLLIN, 0},
                         {notcurses_inputready_fd(nc), POLLIN, 0},
                         {images_fd(collection.images), POLLIN, 0}};
  while (!quit) {
    int64_t now = motion_now();
    bool animate = animations_active(&collection, &palette, &s);
    bool full = force_full;
    if (!full && motion_active(&collection.selection))
      full = true;
    if (!full && motion_active(&collection.view_mix))
      full = true;
    if (!full && collection.theme.moving && now - last_full >= 100)
      full = true;
    if (full)
      last_full = now;
    if (dirty || animate) {
      draw(nc, &s, state_ms, help, &sleeve, &page, selected, view, &collection,
           full);
      palette_draw(&palette, nc);
      prompt_draw(&prompt, nc, now);
      notcurses_render(nc);
      dirty = false;
      force_full = false;
    }
    animate = animations_active(&collection, &palette, &s);
    int timeout = animate ? FRAME_MS : -1;
    int wake = poll(fds, 3, timeout);
    if (!wake)
      continue;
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
      force_full = true;
    }
    if (fds[0].revents) {
      int scanning = s.scanning;
      State incoming;
      if (recv(fd, &incoming, sizeof(incoming), MSG_TRUNC) !=
          sizeof(incoming)) {
        result = 1;
        break;
      }
      if (structural_change(&s, &incoming, view))
        force_full = true;
      s = incoming;
      state_ms = motion_now();
      if (!strcmp(s.lyric[1], " "))
        memset(s.lyric[1], 0, sizeof(s.lyric[1]));
      if (strcmp(collection.last_lyric, s.lyric[1])) {
        snprintf(collection.last_lyric, sizeof(collection.last_lyric), "%s",
                 s.lyric[1]);
        if (s.reduced_motion)
          motion_set(&collection.lyric_fade, 1);
        else {
          motion_set(&collection.lyric_fade, 0);
          motion_to(&collection.lyric_fade, 1, 350, MOTION_OUT_CUBIC,
                    motion_now());
        }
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

        if (palette.open) {
          if (key == NCKEY_ESC) {
            palette.open = false;
            dirty = true;
            continue;
          }
          if (key == NCKEY_ENTER || key == '\n') {
            palette_execute(&palette, &collection, &s, &page, &view, &selected,
                            &offset, &help, &quit);
            force_full = true;
            if (is_page(view))
              page_request(&collection, view, offset, &page);
            if (help)
              palette.open = false;
            dirty = true;
            continue;
          }
          if (key == NCKEY_UP ||
              (ncinput_ctrl_p(&input) && key == 'p' && palette.count)) {
            if (palette.count)
              palette.selected =
                  (palette.selected + palette.count - 1) % palette.count;
            dirty = true;
            continue;
          }
          if (key == NCKEY_DOWN ||
              (ncinput_ctrl_p(&input) && key == 'n' && palette.count)) {
            if (palette.count)
              palette.selected = (palette.selected + 1) % palette.count;
            dirty = true;
            continue;
          }
          if (key == '\t') {
            const Command *choice = palette_choice(&palette);
            if (choice) {
              snprintf(palette.text, sizeof(palette.text), "%s%s", choice->name,
                       choice->args[0] ? " " : "");
              palette.selected = 0;
              palette_refresh(&palette);
            }
            dirty = true;
            continue;
          }
          if (key == NCKEY_BACKSPACE || key == 127) {
            size_t len = strlen(palette.text);
            if (len) {
              while (--len &&
                     ((unsigned char)palette.text[len] & 0xc0) == 0x80) {
              }
              palette.text[len] = 0;
              palette.notice[0] = 0;
              palette.selected = 0;
              palette_refresh(&palette);
            }
            dirty = true;
            continue;
          }
          if (key >= 32 && key < 0x110000 &&
              strlen(palette.text) + strlen(input.utf8) <
                  sizeof(palette.text)) {
            strcat(palette.text, input.utf8);
            palette.selected = 0;
            palette.notice[0] = 0;
            palette_refresh(&palette);
            dirty = true;
          }
          continue;
        }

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
            }
            prompt.mode = 0;
            if (cmd.cmd && exchange(controls, cmd, &s) < 0) {
              quit = true;
              result = 1;
            }
            if (s.error)
              snprintf(prompt.notice, sizeof(prompt.notice), "%.*s", 191,
                       s.message);
            force_full = true;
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
        force_full = true;
        if (ncinput_ctrl_p(&input) && (key == 'k' || key == 'K'))
          key = 11;
        if (key == NCKEY_SCROLL_UP)
          key = NCKEY_UP;
        if (key == NCKEY_SCROLL_DOWN)
          key = NCKEY_DOWN;
        if (key == 'j')
          key = NCKEY_DOWN;
        else if (key == 'k')
          key = NCKEY_UP;

        switch (key) {
        case ':':
          palette_open(&palette, motion_now());
          if (s.reduced_motion)
            motion_set(&palette.slide, 1);
          help = false;
          break;
        case 11:
          palette_open(&palette, motion_now());
          if (s.reduced_motion)
            motion_set(&palette.slide, 1);
          help = false;
          break;
        case 'g':
        case 'G':
          view = PLAYLISTS;
          help = false;
          offset = selected = 0;
          page_request(&collection, view, 0, &page);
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
          page_request(&collection, view, 0, &page);
          break;
        case 'h':
        case 'H':
          view = RECENT;
          help = false;
          offset = selected = 0;
          page_request(&collection, view, 0, &page);
          break;
        case '/':
        case 'o':
        case 'O':
          prompt.mode = key == '/' ? SEARCH_PROMPT : FILE_PROMPT;
          prompt.text[0] = 0;
          help = false;
          break;
        case NCKEY_BUTTON1: {
          int rows = (int)ncplane_dim_y(notcurses_stdplane(nc));
          int cols = (int)ncplane_dim_x(notcurses_stdplane(nc));
          int x, w;
          metrics(cols, &x, &w);
          int bar = bar_top(rows);
          int cx = cols / 2;
          if (s.duration_us > 0 && input.y == bar && input.x >= x &&
              input.x < x + w) {
            cmd.cmd = SEEK_ABS;
            snprintf(
                cmd.path, sizeof(cmd.path), "%lld",
                (long long)(s.duration_us *
                            ((input.x - x) / (double)(w > 1 ? w - 1 : 1))));
          } else if (input.y == bar + 2 && abs(input.x - (cx - 12)) <= 2)
            cmd.cmd = PREVIOUS;
          else if (input.y == bar + 2 && abs(input.x - cx) <= 2)
            cmd.cmd = TOGGLE;
          else if (input.y == bar + 2 && abs(input.x - (cx + 11)) <= 2)
            cmd.cmd = NEXT;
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
          title_destroy(&collection);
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
          page_request(&collection, view, 0, &page);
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
          if (view)
            continue;
          cmd.cmd = SEEK;
          cmd.number = key == NCKEY_LEFT ? -5 : 5;
          break;
        case ' ':
          cmd.cmd = TOGGLE;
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
        case NCKEY_RESIZE:
          notcurses_refresh(nc, NULL, NULL);
          title_destroy(&collection);
          gallery_clear(&collection);
          sleeve_destroy(&sleeve);
          break;
        default:
          continue;
        }
        if (cmd.cmd && exchange(controls, cmd, &s) < 0) {
          result = 1;
          quit = true;
          break;
        }
        if (cmd.cmd == SEEK || cmd.cmd == SEEK_ABS || cmd.cmd == PICK ||
            cmd.cmd == PLAY)
          state_ms = motion_now();
        if (cmd.cmd && s.error)
          snprintf(prompt.notice, sizeof(prompt.notice), "%.*s", 191,
                   s.message);
        dirty = true;
      }
    }
    state_ms = motion_now();
  }
  if (prompt.plane)
    ncplane_destroy(prompt.plane);
  if (palette.plane)
    ncplane_destroy(palette.plane);
  title_destroy(&collection);
  sleeve_destroy(&sleeve);
  gallery_clear(&collection);
  images_close(collection.images);
  notcurses_stop(nc);
  close(controls);
  return result;
}
