#include "dsp.h"
#include <assert.h>
#include <math.h>
int main(void) {
  Equalizer e;
  eq_flat(&e);
  Bank b = eq_design(&e);
  assert(fabs(eq_response(&b, 42)) < 1e-9);
  e.band[5].gain = 6;
  b = eq_design(&e);
  assert(fabs(eq_response(&b, 1000) - 6) < 1e-7);
  double in = 0, out = 0;
  for (int i = 0; i < 4800; i++) {
    float f[2] = {.2f * sinf(i * 2 * M_PI / 48), 0};
    if (i >= 2400)
      in += f[0] * f[0];
    eq_frame(&b, f);
    if (i >= 2400)
      out += f[0] * f[0];
  }
  assert(fabs(10 * log10(out / in) - 6) < .01);
  e.band[5].type = LOW_SHELF;
  b = eq_design(&e);
  assert(fabs(eq_response(&b, 1) - 6) < .01);
  e.band[5].type = HIGH_SHELF;
  b = eq_design(&e);
  assert(fabs(eq_response(&b, 23999) - 6) < .01);
  return 0;
}
