#pragma once
#include "lyrics.h"
#include <notcurses/notcurses.h>
int editor_run(struct notcurses *nc, int events, int control, State *s);
