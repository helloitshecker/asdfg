#include "player.h"
#include "visual.h"
#include <errno.h>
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
static void draw(struct notcurses *nc, const State *s, bool help, Sleeve *v) {
  struct ncplane *p = notcurses_stdplane(nc);
  int rows = ncplane_dim_y(p), cols = ncplane_dim_x(p);
  int x = cols >= 60 ? 4 : 1, w = cols - 2 * x;
  ncplane_set_bg_rgb(p, 0x161620);
  ncplane_set_base(p, " ", 0, ncplane_channels(p));
  ncplane_erase(p);
  if (w <= 0)
    return;
  sleeve_layout(v, nc, s, help);
  unsigned accent = v->accent ? v->accent : 0xc5abfc;
  uint64_t corners[4]={0};
  unsigned tones[]={((accent>>2)&0x3f3f3f),0x191823,0x14121b,0x19151d};
  for(int i=0;i<4;i++) ncchannels_set_bg_rgb(&corners[i],tones[i]);
  ncplane_gradient(p,0,0,rows,cols," ",0,corners[0],corners[1],corners[2],corners[3]);
  label(p, 1, x, w, help ? "REFERENCE" : "NOW PLAYING", accent, true);
  if (help) {
    const char *keys[] = {"Space      Play / pause",
                          "←  →       Seek five seconds",
                          "+  −       Adjust volume", "?          Shortcuts",
                          "Q          Close interface"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); i++)
      label(p, 4 + (int)i * 2, x, w, keys[i], 0xece4fb, false);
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
    if (rows >= 10) {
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
  int result = 0;
  struct pollfd fds[] = {{fd, POLLIN, 0},
                         {notcurses_inputready_fd(nc), POLLIN, 0}};
  while (!quit) {
    if (dirty) {
      draw(nc, &s, help, &sleeve);
      dirty = false;
    }
    if (poll(fds, 2, -1) < 0) {
      if (errno == EINTR)
        continue;
      result = 1;
      break;
    }
    if (fds[0].revents) {
      if (recv(fd, &s, sizeof(s), MSG_TRUNC) != sizeof(s)) {
        result = 1;
        break;
      }
      dirty = true;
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
        case 'q':
        case 'Q':
          quit = true;
          break;
        case '?':
          help = !help;
          break;
        case NCKEY_ESC:
          help = false;
          break;
        case NCKEY_RESIZE:
          notcurses_refresh(nc, NULL, NULL);
          break;
        case ' ':
          cmd.cmd = TOGGLE;
          break;
        case NCKEY_LEFT:
        case NCKEY_RIGHT:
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
