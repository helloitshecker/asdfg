#include "commands.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

static const Command catalogue[] = {
    {"albums", "", "Browse artwork", COMMAND_VIEW, ALBUMS},
    {"tracks", "", "Search and list tracks", COMMAND_VIEW, BROWSE},
    {"queue", "", "Open the playback queue", COMMAND_VIEW, QUEUE},
    {"playlists", "", "Saved playlists", COMMAND_VIEW, PLAYLISTS},
    {"favourites", "", "Loved tracks", COMMAND_VIEW, FAVOURITES},
    {"recent", "", "Recently played", COMMAND_VIEW, RECENT},
    {"lyrics", "", "Immersive synchronized lyrics", COMMAND_VIEW, FETCH},
    {"equalizer", "", "Frequency response editor", COMMAND_VIEW, EQ},
    {"settings", "", "Playback and interface settings", COMMAND_VIEW,
     BACKGROUND},
    {"search", "QUERY", "Search the library", COMMAND_SEARCH, 0},
    {"play", "PATH", "Play a file or folder", COMMAND_PLAY, 0},
    {"open", "PATH", "Open a file or folder", COMMAND_PLAY, 0},
    {"seek", "±SECONDS", "Seek relative to the audible position", COMMAND_SEEK,
     0},
    {"volume", "0-100", "Set software volume", COMMAND_VOLUME, 0},
    {"pause", "", "Pause playback", COMMAND_TRANSPORT, PAUSE},
    {"resume", "", "Resume playback", COMMAND_TRANSPORT, RESUME},
    {"toggle", "", "Play or pause", COMMAND_TRANSPORT, TOGGLE},
    {"stop", "", "Stop playback", COMMAND_TRANSPORT, STOP},
    {"next", "", "Play the next queue item", COMMAND_TRANSPORT, NEXT},
    {"previous", "", "Play the previous queue item", COMMAND_TRANSPORT,
     PREVIOUS},
    {"clear", "", "Empty the playback queue", COMMAND_CLEAR_QUEUE, 0},
    {"favourite", "", "Love or unlove the current track", COMMAND_FAVOURITE, 0},
    {"shuffle", "on|off", "Toggle shuffled queue order", COMMAND_SHUFFLE, 0},
    {"repeat", "off|track|queue", "Set loop mode", COMMAND_REPEAT, 0},
    {"spectrum", "on|off", "Toggle the live spectrum", COMMAND_SPECTRUM, 0},
    {"motion", "on|off", "Toggle reduced motion", COMMAND_MOTION, 0},
    {"eq", "flat|bypass", "Reset or bypass the equalizer", COMMAND_EQ, 0},
    {"background", "on|off", "Keep playing after the interface closes",
     COMMAND_BACKGROUND, 0},
    {"scan", "[DIRECTORY]", "Index a music directory", COMMAND_SCAN, 0},
    {"help", "", "Show the shortcut reference", COMMAND_HELP, 0},
    {"quit", "", "Close the interface", COMMAND_QUIT, 0},
};

const Command *command_list(size_t *count) {
  if (count)
    *count = sizeof(catalogue) / sizeof(*catalogue);
  return catalogue;
}

static bool subsequence(const char *name, const char *query) {
  while (*query) {
    while (*name &&
           tolower((unsigned char)*name) != tolower((unsigned char)*query))
      name++;
    if (!*name)
      return false;
    name++;
    query++;
  }
  return true;
}

int command_suggest(const char *query, const Command *out[], int limit) {
  if (!out || limit <= 0)
    return 0;
  if (limit > 64)
    limit = 64;
  size_t length = strcspn(query, " ");
  char name[32];
  snprintf(name, sizeof(name), "%.*s", (int)length, query);
  const Command *best[64];
  int score[64];
  int count = 0;
  size_t total;
  const Command *list = command_list(&total);
  for (size_t i = 0; i < total; i++) {
    int rank;
    if (!length)
      rank = 3;
    else if (!strncasecmp(list[i].name, name, length))
      rank = strlen(list[i].name) == length ? 5 : 4;
    else if (subsequence(list[i].name, name))
      rank = 2;
    else
      continue;
    int at = count < limit ? count : limit - 1;
    while (at > 0 && score[at - 1] < rank) {
      best[at] = best[at - 1];
      score[at] = score[at - 1];
      at--;
    }
    best[at] = &list[i];
    score[at] = rank;
    if (count < limit)
      count++;
  }
  for (int i = 0; i < count; i++)
    out[i] = best[i];
  return count;
}

const Command *command_find(const char *name) {
  size_t count;
  const Command *list = command_list(&count);
  for (size_t i = 0; i < count; i++)
    if (!strcasecmp(list[i].name, name))
      return &list[i];
  return NULL;
}
