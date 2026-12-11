#include "dsp.h"
#include <complex.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
void eq_flat(Equalizer *e) {
  const int hz[] = {31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000};
  *e = (Equalizer){.count = 10};
  for (int i = 0; i < 10; i++)
    e->band[i] = (Band){hz[i], 0, 1.414, PEAK};
}
bool eq_valid(const Equalizer *e) {
  if (e->count < 0 || e->count > EQ_BANDS ||
      !(e->preamp >= -40 && e->preamp <= 24))
    return false;
  for (int i = 0; i < e->count; i++) {
    Band f = e->band[i];
    if (!(f.hz >= 10 && f.hz <= 22000 && f.gain >= -30 && f.gain <= 30 &&
          f.q >= .05 && f.q <= 30 && f.type >= 0 && f.type <= HIGH_SHELF))
      return false;
  }
  return true;
}
int eq_import(Equalizer *e, const char *path) {
  struct stat st;
  if (stat(path, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size > 65536)
    return -1;
  FILE *fp = fopen(path, "r");
  if (!fp)
    return -1;
  Equalizer imported = {0};
  char line[512], type[16], extra;
  int result = -1;
  while (fgets(line, sizeof(line), fp)) {
    if (strspn(line, " \t\r\n") == strlen(line) || line[0] == '#')
      continue;
    if (sscanf(line, "Preamp: %lf dB %c", &imported.preamp, &extra) == 1)
      continue;
    Band b = {0};
    int id;
    if (sscanf(line, "Filter %d: ON %15s Fc %lf Hz Gain %lf dB Q %lf %c", &id,
               type, &b.hz, &b.gain, &b.q, &extra) != 5 ||
        imported.count >= EQ_BANDS)
      goto done;
    if (!strcmp(type, "PK"))
      b.type = PEAK;
    else if (!strcmp(type, "LSC") || !strcmp(type, "LS"))
      b.type = LOW_SHELF;
    else if (!strcmp(type, "HSC") || !strcmp(type, "HS"))
      b.type = HIGH_SHELF;
    else
      goto done;
    imported.band[imported.count++] = b;
  }
  if (!ferror(fp) && imported.count && eq_valid(&imported)) {
    *e = imported;
    result = 0;
  }
done:
  fclose(fp);
  return result;
}
Bank eq_design(const Equalizer *e) {
  Bank bank = {.scale = 1};
  if (e->bypass || !eq_valid(e))
    return bank;
  bank.scale = pow(10, e->preamp / 20);
  for (int i = 0; i < e->count; i++) {
    Band f = e->band[i];
    if (!f.gain)
      continue;
    double w = 2 * M_PI * f.hz / 48000, c = cos(w), A = pow(10, f.gain / 40),
           alpha = sin(w) / (2 * f.q);
    double a0, a1, a2, b0, b1, b2;
    if (f.type == PEAK) {
      b0 = 1 + alpha * A;
      b1 = -2 * c;
      b2 = 1 - alpha * A;
      a0 = 1 + alpha / A;
      a1 = -2 * c;
      a2 = 1 - alpha / A;
    } else {
      double sign = f.type == LOW_SHELF ? 1 : -1, plus = A + 1, minus = A - 1,
             d = 2 * sqrt(A) * alpha;
      b0 = A * (plus - sign * minus * c + d);
      b1 = 2 * A * (sign * minus - plus * c);
      b2 = A * (plus - sign * minus * c - d);
      a0 = plus + sign * minus * c + d;
      a1 = -2 * (sign * minus + plus * c);
      a2 = plus + sign * minus * c - d;
    }
    bank.filters[bank.count++] = (Biquad){.b0 = b0 / a0,
                                          .b1 = b1 / a0,
                                          .b2 = b2 / a0,
                                          .a1 = a1 / a0,
                                          .a2 = a2 / a0};
  }
  return bank;
}
double eq_response(const Bank *bank, double hz) {
  double complex z = cexp(-I * 2 * M_PI * hz / 48000), h = bank->scale;
  for (int i = 0; i < bank->count; i++) {
    const Biquad *b = &bank->filters[i];
    h *= (b->b0 + b->b1 * z + b->b2 * z * z) / (1 + b->a1 * z + b->a2 * z * z);
  }
  return 20 * log10(cabs(h));
}
void eq_frame(Bank *bank, float pcm[2]) {
  for (int ch = 0; ch < 2; ch++) {
    double x = pcm[ch] * bank->scale;
    for (int i = 0; i < bank->count; i++) {
      Biquad *b = &bank->filters[i];
      double y = b->b0 * x + b->z1[ch];
      b->z1[ch] = b->b1 * x - b->a1 * y + b->z2[ch];
      b->z2[ch] = b->b2 * x - b->a2 * y;
      x = y;
    }
    pcm[ch] = (float)x;
  }
}
