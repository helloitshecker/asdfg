#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef struct {
  unsigned from, to, color;
  int64_t since;
  bool moving;
} Transition;
unsigned perceptual_mix(unsigned a, unsigned b, double fraction);
unsigned theme_tick(Transition *t, unsigned target, int64_t ms, bool reduced);
int64_t monotonic_ms(void);
