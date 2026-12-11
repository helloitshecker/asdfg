#include "motion.h"
#include "commands.h"
#include <assert.h>
#include <math.h>
#include <string.h>

int main(void) {
  Motion m;
  motion_set(&m, 4);
  motion_to(&m, 10, 100, MOTION_OUT_CUBIC, 1000);
  assert(motion_active(&m));
  assert(fabs(motion_value(&m, 1000) - 4) < 1e-9);
  double mid = motion_value(&m, 1050);
  double end = motion_value(&m, 1100);
  assert(mid > 4 && mid < 10);
  assert(fabs(end - 10) < 1e-9);
  assert(!motion_active(&m));
  assert(fabs(motion_ease(MOTION_LINEAR, .5) - .5) < 1e-9);
  assert(motion_ease(MOTION_OUT_CUBIC, 0) == 0);
  assert(motion_ease(MOTION_OUT_CUBIC, 1) == 1);
  const Command *matches[8];
  assert(command_suggest("al", matches, 8) >= 1);
  assert(!strcmp(matches[0]->name, "albums"));
  assert(command_suggest("vol", matches, 8) >= 1);
  assert(!strcmp(matches[0]->name, "volume"));
  assert(command_suggest("stng", matches, 8) >= 1);
  assert(!strcmp(matches[0]->name, "settings"));
  assert(command_find("equalizer") != NULL);
  assert(command_find("nope") == NULL);
  return 0;
}
