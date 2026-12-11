#pragma once
#include "player.h"
typedef struct Audio Audio;
Audio *audio_open(const char *path, int64_t start, bool paused, State *state);
void audio_close(Audio *audio);
void audio_pause(Audio *audio, bool paused);
void audio_volume(Audio *audio, int volume);
void audio_eq(Audio *audio, const Equalizer *eq);
bool audio_snapshot(Audio *audio, State *state);
