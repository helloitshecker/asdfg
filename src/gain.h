#pragma once
#include <libavformat/avformat.h>
typedef struct Gain Gain;
int gain_open(Gain **gain, AVFormatContext *fmt, int index);
int gain_apply(Gain *gain, float (*pcm)[2], int frames);
void gain_close(Gain *gain);
