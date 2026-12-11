#pragma once
#include <limits.h>
#include <stdbool.h>
enum Location { CONFIG_HOME, DATA_HOME, CACHE_HOME, STATE_HOME };
int app_path(enum Location kind, const char *name, bool create,
             char path[PATH_MAX]);
