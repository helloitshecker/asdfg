#include "player.h"
#include <errno.h>
#include <locale.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/pidfd.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <yyjson.h>

static int print_state(State *s, bool json) {
  if (json) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc)
      return 1;
    yyjson_mut_val *o = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, o);
    yyjson_mut_obj_add_str(doc, o, "track", s->track);
    yyjson_mut_obj_add_bool(doc, o, "playing", s->playing);
    yyjson_mut_obj_add_int(doc, o, "volume", s->volume);
    yyjson_mut_obj_add_int(doc, o, "position_us", s->position_us);
    yyjson_mut_obj_add_int(doc, o, "duration_us", s->duration_us);
    char *text =
        yyjson_mut_write(doc, YYJSON_WRITE_ALLOW_INVALID_UNICODE, NULL);
    if (text)
      puts(text);
    bool ok = text != NULL;
    free(text);
    yyjson_mut_doc_free(doc);
    return !ok;
  }
  printf("%s  %lld s  %d%%\n",
         s->playing    ? "Playing"
         : s->track[0] ? "Paused"
                       : "Stopped",
         (long long)s->position_us / 1000000, s->volume);
  return 0;
}
int main(int argc, char **argv) {
  setlocale(LC_ALL, "");
  if (argc == 2 && !strcmp(argv[1], "--about")) {
    puts("asdfg · Native Linux terminal music player");
    return 0;
  }
  Request req = {0};
  bool start = true, json = false;
  if (argc == 3 && !strcmp(argv[1], "device")) {
    req.cmd = DEVICE;
    if (strcmp(argv[2], "default"))
      snprintf(req.path, sizeof(req.path), "%s", argv[2]);
  } else if (argc == 3 && !strcmp(argv[1], "background") &&
             (!strcmp(argv[2], "on") || !strcmp(argv[2], "off"))) {
    req.cmd = BACKGROUND;
    req.number = !strcmp(argv[2], "on");
  } else if (argc == 4 && !strcmp(argv[1], "eq") &&
             !strcmp(argv[2], "import")) {
    req.cmd = EQ_IMPORT;
    if (!realpath(argv[3], req.path)) {
      perror("Preset");
      return 1;
    }
  } else if (argc == 3 && !strcmp(argv[1], "eq") &&
             (!strcmp(argv[2], "flat") || !strcmp(argv[2], "bypass")))
    req.cmd = !strcmp(argv[2], "flat") ? EQ_FLAT : EQ_BYPASS;
  else if (argc == 1) {
    if (!isatty(0) || !isatty(1)) {
      fputs("An interactive terminal is required\n", stderr);
      return 2;
    }
    int session = connect_daemon(true);
    if (session < 0) {
      perror("Playback daemon");
      return 1;
    }
    int result = interface_run(session);
    close(session);
    return result;
  } else if (argc == 3 && !strcmp(argv[1], "daemon")) {
    if (!strcmp(argv[2], "stop")) {
      req.cmd = SHUTDOWN;
      start = false;
    } else if (!strcmp(argv[2], "status"))
      start = false;
    else if (!strcmp(argv[2], "start")) {
      req.cmd = ATTACH;
      req.number = 1;
    } else
      goto usage;
  } else if (argc >= 2 && !strcmp(argv[1], "status") &&
             (argc == 2 || (argc == 3 && !strcmp(argv[2], "--json"))))
    json = argc == 3;
  else if ((argc == 3 &&
            (!strcmp(argv[1], "play") || !strcmp(argv[1], "add"))) ||
           (argc >= 3 && argc <= 4 && !strcmp(argv[1], "library") &&
            !strcmp(argv[2], "scan"))) {
    req.cmd = !strcmp(argv[1], "library") ? SCAN
              : !strcmp(argv[1], "add")   ? ENQUEUE
                                          : PLAY;
    const char *path = argv[argc - 1];
    char music[PATH_MAX];
    if (req.cmd == SCAN && argc == 3) {
      const char *home = getenv("HOME");
      if (!home || snprintf(music, sizeof(music), "%s/Music", home) >=
                       (int)sizeof(music))
        goto usage;
      path = music;
    }
    if (!realpath(path, req.path)) {
      perror("Audio path");
      return 1;
    }
  } else if (argc == 3 &&
             (!strcmp(argv[1], "volume") || !strcmp(argv[1], "seek"))) {
    req.cmd = !strcmp(argv[1], "volume") ? VOLUME : SEEK;
    char *end;
    errno = 0;
    long value = strtol(argv[2], &end, 10);
    if (errno || end == argv[2] || *end || value > INT_MAX || value < INT_MIN)
      goto usage;
    req.number = (int)value;
  } else if (argc == 2 && !strcmp(argv[1], "pause"))
    req.cmd = PAUSE;
  else if (argc == 2 && !strcmp(argv[1], "resume"))
    req.cmd = RESUME;
  else if (argc == 2 && !strcmp(argv[1], "toggle"))
    req.cmd = TOGGLE;
  else if (argc == 2 && !strcmp(argv[1], "stop"))
    req.cmd = STOP;
  else if (argc == 3 && !strcmp(argv[1], "lyrics") && !strcmp(argv[2], "fetch"))
    req.cmd = FETCH;
  else if (argc == 2 && !strcmp(argv[1], "next"))
    req.cmd = NEXT;
  else if (argc == 2 && !strcmp(argv[1], "previous"))
    req.cmd = PREVIOUS;
  else if (argc == 3 && !strcmp(argv[1], "playlist") &&
           !strcmp(argv[2], "list"))
    req.cmd = PLAYLISTS;
  else if (argc == 4 && !strcmp(argv[1], "playlist") &&
           !strcmp(argv[2], "create")) {
    req.cmd = PLAYLIST_CREATE;
    snprintf(req.path, sizeof(req.path), "%s", argv[3]);
  } else if (argc == 4 && !strcmp(argv[1], "playlist") &&
             !strcmp(argv[2], "add")) {
    req.cmd = PLAYLIST_ADD;
    snprintf(req.path, sizeof(req.path), "%s", argv[3]);
  } else if (argc == 4 && !strcmp(argv[1], "playlist") &&
             !strcmp(argv[2], "play")) {
    req.cmd = PLAYLIST_PLAY;
    snprintf(req.path, sizeof(req.path), "%s", argv[3]);
  } else if (argc == 2 && !strcmp(argv[1], "queue"))
    req.cmd = QUEUE;
  else if (argc == 2 && !strcmp(argv[1], "favourite"))
    req.cmd = FAVORITE;
  else if (argc == 2 && !strcmp(argv[1], "favourites"))
    req.cmd = FAVOURITES;
  else if (argc == 2 && !strcmp(argv[1], "recent"))
    req.cmd = RECENT;
  else if (argc == 3 && !strcmp(argv[1], "queue") && !strcmp(argv[2], "clear"))
    req.cmd = CLEAR;
  else if ((argc == 2 || argc == 3) && !strcmp(argv[1], "library")) {
    req.cmd = BROWSE;
    if (argc == 3)
      snprintf(req.path, sizeof(req.path), "%s", argv[2]);
  } else
    goto usage;
  int fd = connect_daemon(start);
  if (fd < 0) {
    perror("Playback daemon");
    return 1;
  }
  State state;
  int process = -1;
  if (req.cmd == SHUTDOWN) {
    struct ucred peer;
    socklen_t len = sizeof(peer);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &len) == 0 &&
        peer.uid == getuid())
      process = pidfd_open(peer.pid, 0);
  }
  if (exchange(fd, req, &state) < 0) {
    fputs("Playback daemon disconnected\n", stderr);
    return 1;
  }
  if (state.error) {
    fprintf(stderr, "%s\n", state.message);
    return 1;
  }
  if (process >= 0) {
    struct pollfd death = {process, POLLIN, 0};
    int ret;
    do
      ret = poll(&death, 1, 10000);
    while (ret < 0 && errno == EINTR);
    close(process);
    if (ret <= 0) {
      fputs("Timed out waiting for daemon shutdown\n", stderr);
      return 1;
    }
  }
  if (req.cmd == QUEUE || req.cmd == BROWSE || req.cmd == ALBUMS ||
      req.cmd == FAVOURITES || req.cmd == RECENT || req.cmd == PLAYLISTS ||
      req.cmd == PLAYLIST_TRACKS) {
    for (;;) {
      for (int i = 0; i < state.count; i++) {
        printf("%lld  ", (long long)state.ids[i]);
        for (const unsigned char *p = (unsigned char *)state.items[i]; *p; p++)
          if (*p >= 32 && *p != 127)
            putchar(*p);
        putchar('\n');
      }
      if (state.count < 8)
        break;
      req.number += 8;
      if (exchange(fd, req, &state) < 0 || state.error)
        return 1;
    }
    return 0;
  }
  if (req.cmd == PLAYLIST_CREATE) {
    puts("Playlist created");
    return 0;
  }
  if (req.cmd == PLAYLIST_ADD) {
    puts("Added to playlist");
    return 0;
  }
  if (req.cmd == SCAN) {
    puts("Scanning…");
    struct timespec pause = {.tv_nsec = 100000000};
    for (int attempt = 0; attempt < 1200 && state.scanning; attempt++) {
      nanosleep(&pause, NULL);
      Request status = {.cmd = STATUS};
      if (exchange(fd, status, &state) < 0)
        return 1;
    }
    if (state.scanning) {
      fputs("Scan is still running in the background\n", stderr);
      return 1;
    }
    if (state.error) {
      fprintf(stderr, "%s\n", state.message);
      return 1;
    }
    puts("Scan complete");
    return 0;
  }
  return print_state(&state, json);
usage:
  fputs("Usage: asdfg status [--json] | daemon start|stop|status | --about\n",
        stderr);
  return 2;
}
