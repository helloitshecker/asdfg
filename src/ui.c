#include "editor.h"
#include "player.h"
#include "visual.h"
#include <errno.h>
#include <math.h>
#include <notcurses/notcurses.h>
#include <poll.h>
#include <string.h>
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
static void draw(struct notcurses *nc, const State *s, bool help, Sleeve *v,
                 const State *page, int selected, int view) {
  struct ncplane *p = notcurses_stdplane(nc);
  int rows = ncplane_dim_y(p), cols = ncplane_dim_x(p);
  int x = cols >= 60 ? 4 : 1, w = cols - 2 * x;
  ncplane_set_bg_rgb(p, 0x161620);
  ncplane_set_base(p, " ", 0, ncplane_channels(p));
  ncplane_erase(p);
  if (w <= 0)
    return;
  sleeve_layout(v, nc, s, help || view);
  unsigned accent = v->accent ? v->accent : 0xc5abfc;
  uint64_t corners[4] = {0};
  unsigned tones[] = {((accent >> 2) & 0x3f3f3f), 0x191823, 0x14121b, 0x19151d};
  for (int i = 0; i < 4; i++)
    ncchannels_set_bg_rgb(&corners[i], tones[i]);
  ncplane_gradient(p, 0, 0, rows, cols, " ", 0, corners[0], corners[1],
                   corners[2], corners[3]);
  label(p, 1, x, w,
        help                 ? "REFERENCE"
        : view == BROWSE     ? "COLLECTION"
        : view == QUEUE      ? "UP NEXT"
        : view == FETCH      ? "LYRICS"
        : view == EQ         ? "FREQUENCY RESPONSE"
        : view == BACKGROUND ? "SETTINGS"
                             : "NOW PLAYING",
        accent, true);
  if (help) {
    const char *keys[] = {
        "Space      Play / pause",       "←  →       Seek five seconds",
        "+  −       Adjust volume",      "?          Shortcuts",
        "B / U      Collection / queue", "N / P      Next / previous",
        "Q          Close interface"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); i++)
      label(p, 4 + (int)i * 2, x, w, keys[i], 0xece4fb, false);
  } else if (view == BACKGROUND) {
    const char *names[] = {"Continue playback after closing the interface",
                           "Shuffle", "Repeat", "Audio output"};
    const char *values[] = {
        s->background ? "On" : "Off", s->shuffle ? "On" : "Off",
        s->repeat == 1   ? "Track"
        : s->repeat == 2 ? "Queue"
                         : "Off",
        s->format[0] ? s->format : "PipeWire · 48000 Hz · float stereo"};
    for (int i = 0; i < 4; i++) {
      int y = 4 + i * 3;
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
    label(p, rows - 2, x, w, s->source, accent, false);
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
      if (rows >= 25 && s->playing) {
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
      int sec = (int)(s->position_us / 1000000),
          end = (int)(s->duration_us / 1000000);
      snprintf(line, sizeof(line), "%s     %d:%02d  /  %d:%02d     %d%%",
               s->playing ? "Ⅱ" : "▶", sec / 60, sec % 60, end / 60, end % 60,
               s->volume);
      label(p, rows - 2, x, w, line, 0xece4fb, false);
    }
  }
  notcurses_render(nc);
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
  State page = {0};
  int view = 0, selected = 0, offset = 0;
  int result = 0;
  struct pollfd fds[] = {{fd, POLLIN, 0},
                         {notcurses_inputready_fd(nc), POLLIN, 0}};
  while (!quit) {
    if (dirty) {
      draw(nc, &s, help, &sleeve, &page, selected, view);
      dirty = false;
    }
    if (poll(fds, 2, -1) < 0) {
      if (errno == EINTR)
        continue;
      result = 1;
      break;
    }
    if (fds[0].revents) {
      int scanning = s.scanning;
      if (recv(fd, &s, sizeof(s), MSG_TRUNC) != sizeof(s)) {
        result = 1;
        break;
      }
      dirty = true;
      if ((view == QUEUE || view == BROWSE) && scanning != s.scanning)
        exchange(controls, (Request){.cmd = view, .number = offset}, &page);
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
        switch (key) {
        case 'i':
        case 'I':
          sleeve_destroy(&sleeve);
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
          else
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
        case 'u':
        case 'U':
          view = (key == 'b' || key == 'B') ? BROWSE : QUEUE;
          help = false;
          offset = selected = 0;
          if (exchange(controls, (Request){.cmd = view}, &page) < 0)
            quit = true;
          break;
        case NCKEY_UP:
        case NCKEY_DOWN:
          if (view == BACKGROUND) {
            selected = (selected + 4 + (key == NCKEY_UP ? -1 : 1)) % 4;
            break;
          }
          if (view == EQ && selected < s.eq.count) {
            cmd.cmd = EQ;
            cmd.number = selected;
            snprintf(cmd.path, sizeof(cmd.path), "%.1f",
                     s.eq.band[selected].gain + (key == NCKEY_UP ? .5 : -.5));
            break;
          }
          if (view != BROWSE && view != QUEUE)
            continue;
          if (key == NCKEY_UP && selected > 0)
            --selected;
          else if (key == NCKEY_DOWN && selected + 1 < page.count)
            ++selected;
          else {
            int next = offset + (key == NCKEY_UP ? -8 : 8);
            State candidate;
            if (next >= 0 &&
                exchange(controls, (Request){.cmd = view, .number = next},
                         &candidate) == 0 &&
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
            break;
          }
          if (view != BROWSE || !page.count)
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
        dirty = true;
      }
    }
  }
  sleeve_destroy(&sleeve);
  notcurses_stop(nc);
  close(controls);
  return result;
}
