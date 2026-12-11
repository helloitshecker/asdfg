#include "player.h"
#include <errno.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
  if (argc == 1) {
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
    else if (strcmp(argv[2], "start"))
      goto usage;
  } else if (argc >= 2 && !strcmp(argv[1], "status") &&
             (argc == 2 || (argc == 3 && !strcmp(argv[2], "--json"))))
    json = argc == 3;
  else if (argc == 3 && !strcmp(argv[1], "play")) {
    req.cmd = PLAY;
    if (!realpath(argv[2], req.path)) {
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
  else
    goto usage;
  int fd = connect_daemon(start);
  if (fd < 0) {
    perror("Playback daemon");
    return 1;
  }
  State state;
  if (exchange(fd, req, &state) < 0) {
    fputs("Playback daemon disconnected\n", stderr);
    return 1;
  }
  if (state.error) {
    fprintf(stderr, "%s\n", state.message);
    return 1;
  }
  return print_state(&state, json);
usage:
  fputs("Usage: asdfg status [--json] | daemon start|stop|status | --about\n",
        stderr);
  return 2;
}
