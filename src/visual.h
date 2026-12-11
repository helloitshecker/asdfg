#pragma once
#include "player.h"
#include <notcurses/notcurses.h>
typedef struct Images Images;
Images *images_open(void);
int images_fd(Images *images);
void images_close(Images *images);
struct ncvisual *image_get(Images *images, int slot, const char *path,
                           unsigned *color);
struct ncplane *image_place(struct notcurses *nc, struct ncvisual *image, int y,
                            int x, int rows, int cols);
typedef struct {
  char path[PATH_MAX];
  struct ncvisual *image;
  struct ncplane *art, *type;
  int rows, cols, text_x;
  unsigned accent;
} Sleeve;
void sleeve_layout(Sleeve *v, struct notcurses *nc, const State *s, bool hidden,
                   Images *images);
void sleeve_destroy(Sleeve *v);
