#pragma once
#include "dsp.h"
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>

enum command {
  STATUS,
  ATTACH,
  SHUTDOWN,
  PLAY,
  PAUSE,
  RESUME,
  TOGGLE,
  STOP,
  SEEK,
  VOLUME,
  NEXT,
  PREVIOUS,
  QUEUE,
  SCAN,
  BROWSE,
  PICK,
  ENQUEUE,
  REMOVE,
  CLEAR,
  FETCH,
  EQ,
  EQ_IMPORT,
  EQ_BYPASS,
  EQ_FLAT,
  SHUFFLE,
  REPEAT,
  SEEK_ABS,
  BACKGROUND,
  ALBUMS,
  ALBUM_TRACKS,
  DETAIL,
  DEVICE,
  REPLAYGAIN,
  RESAMPLER,
  MOTION,
  SPECTRUM,
  LYRIC_OFFSET,
  FAVORITE,
  FAVOURITES,
  RECENT,
  QUEUE_MOVE,
  PLAYLISTS,
  PLAYLIST_TRACKS,
  PLAYLIST_CREATE,
  PLAYLIST_ADD,
  PLAYLIST_PLAY,
  INTERNAL
};
typedef struct {
  uint32_t version, id, cmd;
  int32_t number;
  char path[PATH_MAX];
} Request;
typedef struct {
  uint32_t version, id;
  int32_t error, playing, volume;
  int64_t position_us, duration_us;
  char track[PATH_MAX], message[256], title[256], artist[256], album[256];
  int32_t count, scanning;
  int64_t ids[8];
  char items[8][192];
  char lyric[3][384], source[48];
  char credit[128], song_url[160], curator_url[192];
  int32_t lit;
  Equalizer eq;
  float spectrum[32];
  char format[128];
  int32_t shuffle, repeat, background;
  int32_t replaygain, resampler, reduced_motion, visualize, offset_ms;
  int32_t favourite, plays;
  char device[256];
} State;
int endpoint(bool server);
int connect_daemon(bool start);
int exchange(int fd, Request request, State *reply);
int serve(int ready);
int background_setting(void);
int interface_run(int fd);
