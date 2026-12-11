#include "config.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static const char key[] = "continue_playback_after_close";
static int location(char *dir, char *file) {
  const char *base = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
  if (base && *base != '/')
    base = NULL;
  if (!base && (!home || *home != '/'))
    return -1;
  if (snprintf(dir, PATH_MAX, "%s/%sasdfg", base ? base : home,
               base ? "" : ".config/") >= PATH_MAX ||
      snprintf(file, PATH_MAX, "%s/config.toml", dir) >= PATH_MAX)
    return -1;
  return 0;
}
// Keep all unrelated TOML lines, including comments, when updating this key.
static int value(const char *line, bool *enabled) {
  while (isspace((unsigned char)*line))
    line++;
  if (strncmp(line, key, sizeof(key) - 1))
    return 0;
  line += sizeof(key) - 1;
  while (isspace((unsigned char)*line))
    line++;
  if (*line++ != '=')
    return 0;
  while (isspace((unsigned char)*line))
    line++;
  if (!strncmp(line, "true", 4)) {
    *enabled = true;
    line += 4;
  } else if (!strncmp(line, "false", 5)) {
    *enabled = false;
    line += 5;
  } else
    return -1;
  while (isspace((unsigned char)*line))
    line++;
  return !*line || *line == '#' ? 1 : -1;
}
int background_setting(void) {
  char dir[PATH_MAX], file[PATH_MAX];
  if (location(dir, file) < 0)
    return 0;
  FILE *f = fopen(file, "r");
  if (!f)
    return 0;
  bool enabled = false;
  char line[4096];
  while (fgets(line, sizeof(line), f)) {
    const char *p = line;
    while (isspace((unsigned char)*p))
      ++p;
    if (*p == '[')
      break;
    if (value(p, &enabled) < 0) {
      fprintf(stderr, "Invalid boolean in %s\n", file);
      enabled = false;
      break;
    }
  }
  fclose(f);
  return enabled;
}
int background_write(bool enabled) {
  char dir[PATH_MAX], file[PATH_MAX], tmp[PATH_MAX];
  if (location(dir, file) < 0)
    return -1;
  for (char *p = dir + 1;; p++)
    if (!*p || *p == '/') {
      char c = *p;
      *p = 0;
      int ret = mkdir(dir, 0700);
      *p = c;
      if (ret < 0 && errno != EEXIST)
        return -1;
      if (!c)
        break;
    }
  FILE *input = fopen(file, "r");
  if (!input && errno != ENOENT)
    return -1;
  if (snprintf(tmp, sizeof(tmp), "%s/.config.XXXXXX", dir) >=
      (int)sizeof(tmp)) {
    if (input)
      fclose(input);
    return -1;
  }
  int fd = mkstemp(tmp);
  FILE *out = fd < 0 ? NULL : fdopen(fd, "w");
  if (!out) {
    if (fd >= 0) {
      close(fd);
      unlink(tmp);
    }
    if (input)
      fclose(input);
    return -1;
  }
  bool ok = fprintf(out, "%s = %s\n", key, enabled ? "true" : "false") > 0,
       root = true;
  if (input) {
    char line[4096];
    while (ok && fgets(line, sizeof(line), input)) {
      char *p = line;
      while (isspace((unsigned char)*p))
        p++;
      if (*p == '[')
        root = false;
      bool old;
      if (!root || value(p, &old) == 0)
        ok = fputs(line, out) >= 0;
    }
    ok = ok && !ferror(input);
    fclose(input);
  }
  if (fflush(out) || fsync(fd))
    ok = false;
  if (fclose(out))
    ok = false;
  if (!ok || rename(tmp, file) < 0) {
    unlink(tmp);
    return -1;
  }
  return 0;
}
