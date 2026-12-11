#include "theme.h"
#include <math.h>
#include <time.h>
typedef struct {
  double l, a, b;
} Lab;
static double linear(unsigned byte) {
  double v = byte / 255.;
  return v <= .04045 ? v / 12.92 : pow((v + .055) / 1.055, 2.4);
}
static unsigned channel(double x) {
  double v = x <= .0031308 ? 12.92 * x : 1.055 * pow(x, 1 / 2.4) - .055;
  return (unsigned)round(255 * fmin(1, fmax(0, v)));
}
static Lab lab(unsigned rgb) {
  double r = linear(rgb >> 16), g = linear((rgb >> 8) & 255),
         b = linear(rgb & 255);
  double l = cbrt(.4122214708 * r + .5363325363 * g + .0514459929 * b);
  double m = cbrt(.2119034982 * r + .6806995451 * g + .1073969566 * b);
  double s = cbrt(.0883024619 * r + .2817188376 * g + .6299787005 * b);
  return (Lab){.2104542553 * l + .793617785 * m - .0040720468 * s,
               1.9779984951 * l - 2.428592205 * m + .4505937099 * s,
               .0259040371 * l + .7827717662 * m - .808675766 * s};
}
unsigned perceptual_mix(unsigned first, unsigned second, double f) {
  if (f <= 0)
    return first;
  if (f >= 1)
    return second;
  Lab x = lab(first), y = lab(second);
  double L = x.l + f * (y.l - x.l), A = x.a + f * (y.a - x.a),
         B = x.b + f * (y.b - x.b);
  double l = L + .3963377774 * A + .2158037573 * B,
         m = L - .1055613458 * A - .0638541728 * B,
         s = L - .0894841775 * A - 1.291485548 * B;
  l = l * l * l;
  m = m * m * m;
  s = s * s * s;
  return channel(4.0767416621 * l - 3.3077115913 * m + .2309699292 * s) << 16 |
         channel(-1.2684380046 * l + 2.6097574011 * m - .3413193965 * s) << 8 |
         channel(-.0041960863 * l - .7034186147 * m + 1.707614701 * s);
}
int64_t monotonic_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
unsigned theme_tick(Transition *t, unsigned goal, int64_t now, bool reduced) {
  if (!t->since || reduced) {
    *t = (Transition){goal, goal, goal, now, false};
    return goal;
  }
  if (goal != t->to) {
    t->from = t->color;
    t->to = goal;
    t->since = now;
    t->moving = true;
  }
  if (t->moving) {
    double f = fmin(1, fmax(0, (now - t->since) / 800.));
    t->color = perceptual_mix(t->from, t->to, f * f * (3 - 2 * f));
    t->moving = f < 1;
  }
  return t->color;
}
