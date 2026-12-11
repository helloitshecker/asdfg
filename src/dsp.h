#pragma once
#include <stdbool.h>
#include <stddef.h>
enum { EQ_BANDS = 16 };
enum FilterType { PEAK, LOW_SHELF, HIGH_SHELF };
typedef struct {
  double hz, gain, q;
  int type;
} Band;
typedef struct {
  int count, bypass;
  double preamp;
  Band band[EQ_BANDS];
} Equalizer;
typedef struct {
  double b0, b1, b2, a1, a2, z1[2], z2[2];
} Biquad;
typedef struct {
  int count;
  double scale;
  Biquad filters[EQ_BANDS];
} Bank;
void eq_flat(Equalizer *e);
bool eq_valid(const Equalizer *e);
int eq_import(Equalizer *e, const char *path);
Bank eq_design(const Equalizer *e);
double eq_response(const Bank *b, double hz);
void eq_frame(Bank *b, float pcm[2]);
