#include "paths.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
int app_path(enum Location kind, const char *name, bool create,
             char path[PATH_MAX]) {
  const char *vars[] = {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME",
                        "XDG_STATE_HOME"};
  const char *fallbacks[] = {".config/", ".local/share/", ".cache/",
                             ".local/state/"};
  const char *base = getenv(vars[kind]), *prefix = "";
  if (!base || *base != '/') {
    base = getenv("HOME");
    prefix = fallbacks[kind];
  }
  if (!base || *base != '/') {
    errno = EINVAL;
    return -1;
  }
  char dir[PATH_MAX];
  if (snprintf(dir, sizeof(dir), "%s/%sasdfg", base, prefix) >=
          (int)sizeof(dir) ||
      snprintf(path, PATH_MAX, "%s/%s", dir, name) >= PATH_MAX) {
    errno = ENAMETOOLONG;
    return -1;
  }
  if (create)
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
  return 0;
}
