#pragma once

#include <stdbool.h>
#include <stdint.h>

enum MotionEasing {
  MOTION_LINEAR = 0,
  MOTION_OUT_CUBIC,
  MOTION_IN_OUT_CUBIC,
  MOTION_OUT_EXPO,
};

/* A time-based scalar animation. Values are recomputed from the monotonic
 * clock, so rendering at 30 or 60 fps produces the same motion. */
typedef struct {
  double from, to, value;
  int64_t start_ms;
  int duration_ms;
  int easing;
  bool active;
} Motion;

int64_t motion_now(void);
void motion_set(Motion *motion, double value);
void motion_to(Motion *motion, double target, int duration_ms, int easing,
               int64_t now);
double motion_value(Motion *motion, int64_t now);
bool motion_active(const Motion *motion);
double motion_ease(int easing, double t);
