#pragma once
#include "player.h"
#include <notcurses/notcurses.h>
typedef struct {
  char path[PATH_MAX];
  struct ncvisual *image;
  struct ncplane *art, *type;
  int rows, cols, text_x;
  unsigned accent;
} Sleeve;
void sleeve_layout(Sleeve *v, struct notcurses *nc, const State *s,
                   bool hidden);
void sleeve_destroy(Sleeve *v);
