#include "audio.h"
#include "config.h"
#include "library.h"
#include "lyrics.h"
#include "mpris.h"
#include "player.h"
#include "theme.h"
#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static volatile sig_atomic_t ending;
static void terminate(int sig) {
  (void)sig;
  ending = 1;
}

int serve(int ready) {
  struct sigaction action = {.sa_handler = terminate};
  sigaction(SIGTERM, &action, NULL);
  sigaction(SIGINT, &action, NULL);
  struct pollfd slots[68];
  bool interactive[65] = {0}, internal[65] = {0};
  for (size_t i = 0; i < 65; i++)
    slots[i] = (struct pollfd){.fd = -1, .events = POLLIN};
  slots[0].fd = endpoint(true);
  if (slots[0].fd < 0)
    return 1;
  State state = {.version = 1, .volume = 80};
  eq_flat(&state.eq);
  state.visualize = 1;
  state.background = background_setting();
  Library library = {0};
  if (library_open(&library, &state) < 0)
    return 1;
  if (state.track[0])
    library_stats(&library, state.track, &state);
  slots[65] = (struct pollfd){.fd = library.notify, .events = POLLIN};
  Fetcher *fetcher = fetcher_new();
  if (!fetcher)
    return 1;
  slots[66] = (struct pollfd){.fd = fetcher_fd(fetcher), .events = POLLIN};
  slots[67] = (struct pollfd){.fd = library.inotify, .events = POLLIN};
  if (ready >= 0) {
    if (write(ready, "1", 1) != 1)
      return 1;
    close(ready);
  }
  int leases = 0, clients = 0;
  bool explicit_service = false, had_client = false, startup_scan = false;
  Audio *audio = NULL;
  Desktop *desktop = desktop_start();
  State broadcast = {0};
  int64_t rescan_at = 0;
  while (!ending) {
    int timeout = audio && state.playing ? 150 : -1;
    if (rescan_at) {
      int64_t wait = rescan_at - monotonic_ms();
      if (wait < 0)
        wait = 0;
      if (timeout < 0 || wait < timeout)
        timeout = (int)wait;
    }
    if (poll(slots, 68, timeout) < 0) {
      if (errno == EINTR)
        continue;
      return 1;
    }
    if (slots[67].revents && library_watch_drain(&library))
      rescan_at = monotonic_ms() + 500;
    if (rescan_at && monotonic_ms() >= rescan_at) {
      rescan_at = 0;
      if (library_rescan(&library) == 0)
        state.scanning = 1;
    }
    bool advance = false;
    if (slots[65].revents) {
      int result = library_finish(&library);
      state.scanning = 0;
      advance = result > 0;
      if (result < 0) {
        state.error = 1;
        strcpy(state.message, "Library scan incomplete or no playable tracks");
      }
    }
    if (audio && !audio_snapshot(audio, &state)) {
      advance |= !state.error;
      audio_close(audio);
      audio = NULL;
      state.playing = 0;
    }
    bool playback_ended = !audio && !state.playing;
    if (advance) {
      char path[PATH_MAX];
      bool replay = state.repeat == 1 && *state.track && !slots[65].revents;
      if (replay)
        strcpy(path, state.track);
      int step = replay ? 0 : queue_step(&library, state.shuffle ? 2 : 1, path);
      if (step < 0 && state.repeat == 2) {
        library.cursor = 0;
        step = queue_step(&library, 1, path);
      }
      if (step == 0) {
        Audio *next = audio_open(path, 0, false, &state);
        if (next) {
          audio_close(audio);
          audio = next;
          state.playing = 1;
          state.position_us = 0;
          strcpy(state.track, path);
          library_played(&library, path, &state);
        }
      }
    }
    if (playback_ended && had_client && clients == 0 && !background_setting() &&
        !explicit_service && state.scanning == 0)
      ending = 1;
    if (slots[0].revents & POLLIN) {
      int fd = accept4(slots[0].fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
      if (fd >= 0) {
        ++clients;
        had_client = true;
        size_t i = 1;
        while (i < 65 && slots[i].fd >= 0)
          ++i;
        if (i < 65)
          slots[i].fd = fd;
        else
          close(fd);
      }
    }
    for (size_t i = 1; i < 65; i++) {
      if (!slots[i].revents)
        continue;
      Request req;
      int fd = slots[i].fd;
      if (recv(fd, &req, sizeof(req), MSG_TRUNC) != sizeof(req) ||
          req.version != 1 || !memchr(req.path, 0, sizeof(req.path)))
        goto disconnected;
      state.id = req.id;
      state.error = 0;
      state.message[0] = 0;
      switch (req.cmd) {
      case INTERNAL:
        if (!internal[i]) {
          internal[i] = true;
          if (clients > 0)
            --clients;
          if (clients == 0)
            had_client = false;
        }
        break;
      case DEVICE:
      case REPLAYGAIN:
      case RESAMPLER: {
        State next = state;
        if (req.cmd == DEVICE) {
          if (strlen(req.path) >= sizeof(next.device)) {
            state.error = 1;
            strcpy(state.message, "Node name too long");
            break;
          }
          strcpy(next.device, req.path);
        } else if (req.cmd == REPLAYGAIN)
          next.replaygain = !!req.number;
        else
          next.resampler = !!req.number;
        if (audio) {
          Audio *replacement =
              audio_open(state.track, state.position_us, !state.playing, &next);
          if (!replacement) {
            state.error = next.error;
            strcpy(state.message, next.message);
            break;
          }
          audio_close(audio);
          audio = replacement;
        }
        state = next;
        break;
      }
      case MOTION:
        state.reduced_motion = !!req.number;
        break;
      case SPECTRUM:
        state.visualize = !!req.number;
        break;
      case LYRIC_OFFSET:
        if (req.number >= -60000 && req.number <= 60000)
          state.offset_ms = req.number;
        break;
      case BACKGROUND:
        if (background_write(!!req.number) < 0) {
          state.error = 1;
          strcpy(state.message, "Could not save configuration");
        } else
          state.background = !!req.number;
        break;
      case PLAYLIST_CREATE:
        if (playlist_create(&library, req.path, &state) < 0) {
          state.error = 1;
          strcpy(state.message, "Playlist name is invalid or already used");
        }
        break;
      case PLAYLIST_ADD:
        if (playlist_add(&library, req.path, &state) < 0) {
          state.error = 1;
          strcpy(state.message, "Could not add the current track");
        }
        break;
      case FAVORITE:
        if (!state.track[0] ||
            library_favourite(&library, state.track, &state) < 0) {
          state.error = 1;
          strcpy(state.message, "This track is not in the library");
        }
        break;
      case QUEUE_MOVE:
        if (queue_move(&library, req.number < 0 ? -1 : 1) < 0) {
          state.error = 1;
          strcpy(state.message, "Queue item cannot move further");
        }
        break;
      case SHUFFLE:
        state.shuffle = !!req.number;
        break;
      case REPEAT:
        if (req.number >= 0 && req.number <= 2)
          state.repeat = req.number;
        else {
          state.error = 1;
          strcpy(state.message, "Invalid loop mode");
        }
        break;
      case EQ:
      case EQ_IMPORT:
      case EQ_BYPASS:
      case EQ_FLAT: {
        Equalizer eq = state.eq;
        if (req.cmd == EQ_IMPORT) {
          if (eq_import(&eq, req.path) < 0) {
            state.error = 1;
            strcpy(state.message, "Unsupported or invalid AutoEQ preset");
            break;
          }
        } else if (req.cmd == EQ_FLAT)
          eq_flat(&eq);
        else if (req.cmd == EQ_BYPASS)
          eq.bypass = !eq.bypass;
        else {
          char *end;
          double gain = strtod(req.path, &end);
          if (*end || end == req.path || req.number < 0 ||
              req.number >= eq.count) {
            state.error = 1;
            strcpy(state.message, "Invalid EQ band or gain");
            break;
          }
          eq.band[req.number].gain = gain;
        }
        if (!eq_valid(&eq)) {
          state.error = 1;
          strcpy(state.message, "EQ value outside supported range");
          break;
        }
        state.eq = eq;
        if (audio)
          audio_eq(audio, &eq);
        break;
      }
      case FETCH:
        fetcher_request(fetcher, &state);
        break;
      case DETAIL: {
        State detail = state;
        if (library_path(&library, req.number, detail.track) < 0)
          detail.error = 1;
        else
          library_stats(&library, detail.track, &detail);
        if (send(fd, &detail, sizeof(detail), MSG_NOSIGNAL) != sizeof(detail))
          goto disconnected;
        continue;
      }
      case QUEUE:
      case ALBUMS:
      case ALBUM_TRACKS:
      case FAVOURITES:
      case RECENT:
      case PLAYLISTS:
      case PLAYLIST_TRACKS:
      case BROWSE: {
        State page = state;
        if (library_page(&library, &req, &page) < 0) {
          page.error = 1;
          strcpy(page.message, "Invalid search query");
        }
        if (send(fd, &page, sizeof(page), MSG_NOSIGNAL) != sizeof(page))
          goto disconnected;
        continue;
      }
      case ENQUEUE:
      case REMOVE:
      case CLEAR:
        if (queue_modify(&library, &req) < 0) {
          state.error = 1;
          strcpy(state.message, "Queue update failed");
        }
        break;
      case SCAN:
        if (library_scan(&library, req.path, false) < 0) {
          state.error = 1;
          strcpy(state.message,
                 "Cannot scan directory or scan already running");
        } else
          state.scanning = 1;
        break;
      case PLAYLIST_PLAY:
        if (playlist_queue(&library, req.path, &state) < 0) {
          state.error = 1;
          strcpy(state.message, "Playlist is empty or does not exist");
          break;
        }
        snprintf(req.path, sizeof(req.path), "%s", state.track);
        [[fallthrough]];
      case PICK:
      case PREVIOUS:
      case NEXT:
        if ((req.cmd == PICK
                 ? library_path(&library, req.number, req.path)
                 : queue_step(&library,
                              req.cmd == NEXT ? (state.shuffle ? 2 : 1) : -1,
                              req.path)) < 0) {
          state.error = 1;
          strcpy(state.message, "No track at that position");
          break;
        }
        req.cmd = PLAY;
        [[fallthrough]];
      case PLAY:
      case SEEK:
      case SEEK_ABS:
      case RESUME:
      case PAUSE:
      case TOGGLE: {
        struct stat st;
        if (req.cmd == PLAY && stat(req.path, &st) == 0 &&
            S_ISDIR(st.st_mode)) {
          if (library_scan(&library, req.path, true) < 0) {
            state.error = 1;
            strcpy(state.message, "Cannot start directory scan");
          } else
            state.scanning = 1;
          break;
        }
        bool paused =
            req.cmd == PAUSE || (req.cmd == TOGGLE && state.playing) ||
            ((req.cmd == SEEK || req.cmd == SEEK_ABS) && !state.playing);
        if (req.cmd != PLAY && !state.track[0]) {
          state.error = 1;
          strcpy(state.message, "No track selected");
          break;
        }
        if (req.cmd == PLAY || req.cmd == SEEK || req.cmd == SEEK_ABS ||
            !audio) {
          int64_t start =
              req.cmd == SEEK
                  ? state.position_us + (int64_t)req.number * 1000000
                  : (req.cmd == PLAY || state.position_us >= state.duration_us
                         ? 0
                         : state.position_us);
          if (req.cmd == SEEK_ABS) {
            char *end;
            errno = 0;
            start = strtoll(req.path, &end, 10);
            if (errno || end == req.path || *end ||
                start > INT64_C(31536000000000)) {
              state.error = 1;
              strcpy(state.message, "Invalid position");
              break;
            }
          }
          if (start < 0)
            start = 0;
          if (state.duration_us && start > state.duration_us)
            start = state.duration_us;
          Audio *replacement = audio_open(
              req.cmd == PLAY ? req.path : state.track, start, paused, &state);
          if (!replacement)
            break;
          audio_close(audio);
          audio = replacement;
          state.position_us = start;
          if (req.cmd == PLAY) {
            strcpy(state.track, req.path);
            library_played(&library, req.path, &state);
          }
        } else
          audio_pause(audio, paused);
        state.playing = !paused;
        break;
      }
      case STOP:
        audio_close(audio);
        audio = NULL;
        state.playing = 0;
        state.position_us = state.duration_us = 0;
        state.track[0] = 0;
        break;
      case VOLUME:
        if (req.number < 0 || req.number > 100) {
          state.error = 1;
          strcpy(state.message, "Volume must be 0–100");
          break;
        }
        state.volume = req.number;
        if (audio)
          audio_volume(audio, state.volume);
        break;
      case ATTACH:
        if (req.number == 1) {
          explicit_service = true;
        } else if (!interactive[i]) {
          interactive[i] = true;
          ++leases;
        }
        if (!startup_scan && library.root_count > 0 && !library.scanning &&
            library_rescan(&library) == 0) {
          state.scanning = 1;
          startup_scan = true;
        }
        break;
      case STATUS:
        break;
      case SHUTDOWN:
        ending = 1;
        break;
      default:
        state.error = EINVAL;
        strcpy(state.message, "Unsupported command");
        break;
      }
      if (send(fd, &state, sizeof(state), MSG_NOSIGNAL) == sizeof(state))
        continue;
    disconnected:
      close(fd);
      slots[i].fd = -1;
      if (!internal[i] && clients > 0)
        --clients;
      if (internal[i]) {
        internal[i] = false;
      } else if (interactive[i]) {
        interactive[i] = false;
        if (!--leases && !background_setting())
          ending = 1;
      } else if (clients == 0 && !background_setting() && !explicit_service &&
                 (!audio || !state.playing)) {
        ending = 1;
      }
    }
    if (strcmp(state.track, broadcast.track))
      fetcher_request(fetcher, &state);
    fetcher_update(fetcher, &state);
    State update = state;
    update.id = 0;
    if (memcmp(&update, &broadcast, sizeof(update))) {
      broadcast = update;
      desktop_update(desktop, &state);
      for (size_t i = 1; i < 65; i++)
        if (interactive[i])
          if (send(slots[i].fd, &update, sizeof(update), MSG_NOSIGNAL) !=
              sizeof(update))
            shutdown(slots[i].fd, SHUT_RDWR);
    }
  }
  audio_close(audio);
  desktop_stop(desktop);
  library_close(&library, &state);
  fetcher_free(fetcher);
  return 0;
}
