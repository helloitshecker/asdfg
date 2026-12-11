#include "motion.h"
#include <math.h>
#include <time.h>

int64_t motion_now(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

void motion_set(Motion *motion, double value) {
  *motion = (Motion){.from = value, .to = value, .value = value};
}

void motion_to(Motion *motion, double target, int duration_ms, int easing,
               int64_t now) {
  if (fabs(target - motion->to) < 1e-6 && motion->active)
    return;
  motion->from = motion->value;
  motion->to = target;
  motion->start_ms = now;
  motion->duration_ms = duration_ms > 0 ? duration_ms : 1;
  motion->easing = easing;
  motion->active = fabs(target - motion->value) > 1e-6;
  if (!motion->active)
    motion->value = target;
}

double motion_ease(int easing, double t) {
  if (t <= 0)
    return 0;
  if (t >= 1)
    return 1;
  switch (easing) {
  case MOTION_OUT_CUBIC:
    return 1 - pow(1 - t, 3);
  case MOTION_IN_OUT_CUBIC:
    return t < .5 ? 4 * t * t * t : 1 - pow(-2 * t + 2, 3) / 2;
  case MOTION_OUT_EXPO:
    return t >= 1 ? 1 : 1 - pow(2, -10 * t);
  default:
    return t;
  }
}

double motion_value(Motion *motion, int64_t now) {
  if (!motion->active)
    return motion->to;
  double t = (now - motion->start_ms) / (double)motion->duration_ms;
  if (t >= 1) {
    motion->value = motion->to;
    motion->active = false;
    return motion->value;
  }
  motion->value = motion->from +
                  (motion->to - motion->from) * motion_ease(motion->easing, t);
  return motion->value;
}

bool motion_active(const Motion *motion) { return motion->active; }
