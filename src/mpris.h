#pragma once
#include "player.h"
typedef struct Desktop Desktop;
Desktop *desktop_start(void);
void desktop_update(Desktop *desktop, const State *state);
void desktop_stop(Desktop *desktop);
