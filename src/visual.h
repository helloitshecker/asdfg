#pragma once
#include "player.h"
#include <notcurses/notcurses.h>
typedef struct Images Images;
Images *images_open(void);
int images_fd(Images *images);
void images_close(Images *images);
struct ncvisual *image_get(Images *images, int slot, const char *path,
                           unsigned *color);
void image_fit(struct notcurses *nc, struct ncvisual *image, int rows, int cols,
               int *fit_rows, int *fit_cols);
struct ncplane *image_place(struct notcurses *nc, struct ncvisual *image, int y,
                            int x, int rows, int cols);
typedef struct {
  char path[PATH_MAX];
  struct ncvisual *image;
  struct ncplane *art, *type, *sub;
  struct ncvisual *type_image, *sub_image;
  int rows, cols, text_x, text_y;
  int mat_y, mat_x, mat_h, mat_w;
  unsigned accent;
} Sleeve;
void sleeve_layout(Sleeve *v, struct notcurses *nc, const State *s, bool hidden,
                   Images *images);
void sleeve_destroy(Sleeve *v);
void sleeve_mat(struct ncplane *stdplane, const Sleeve *v);
int image_refresh(struct notcurses *nc, struct ncplane *plane,
                  struct ncvisual *image);
struct ncplane *headline_plane(struct notcurses *nc, const char *text, int y,
                               int x, int rows, int cols,
                               struct ncvisual **image);
