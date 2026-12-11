#pragma once

#include "player.h"
#include <stddef.h>

typedef enum {
  COMMAND_VIEW,
  COMMAND_SEARCH,
  COMMAND_PLAY,
  COMMAND_SEEK,
  COMMAND_VOLUME,
  COMMAND_TRANSPORT,
  COMMAND_CLEAR_QUEUE,
  COMMAND_FAVOURITE,
  COMMAND_SHUFFLE,
  COMMAND_REPEAT,
  COMMAND_SPECTRUM,
  COMMAND_MOTION,
  COMMAND_EQ,
  COMMAND_BACKGROUND,
  COMMAND_SCAN,
  COMMAND_HELP,
  COMMAND_QUIT,
} CommandKind;

typedef struct {
  const char *name;
  const char *args;
  const char *description;
  CommandKind kind;
  int value;
} Command;

const Command *command_list(size_t *count);
/* Returns up to limit matching commands, best first. The query is matched
 * against the command name with prefix and subsequence ranking. */
int command_suggest(const char *query, const Command *out[], int limit);
const Command *command_find(const char *name);
