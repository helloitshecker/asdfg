#include "mpris.h"
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <systemd/sd-bus.h>
#include <unistd.h>
#define ROOT "org.mpris.MediaPlayer2"
#define PLAYER ROOT ".Player"
#define OBJECT "/org/mpris/MediaPlayer2"
struct Desktop {
  sd_bus *bus;
  pthread_t worker;
  pthread_mutex_t lock;
  State pending, current;
  int notify, fd;
  atomic_bool stop;
};
static void track_id(const State *s, char out[80]) {
  uint64_t hash = 14695981039346656037ULL;
  for (const unsigned char *p = (const unsigned char *)s->track; *p; p++)
    hash = (hash ^ *p) * 1099511628211ULL;
  snprintf(out, 80, OBJECT "/track/t%llx", (unsigned long long)hash);
}
static int send_command(Desktop *d, Request req, sd_bus_error *error) {
  State response;
  if (exchange(d->fd, req, &response) < 0)
    return sd_bus_error_set_const(error, SD_BUS_ERROR_FAILED,
                                  "Playback disconnected");
  if (response.error)
    return sd_bus_error_setf(error, SD_BUS_ERROR_FAILED, "%s",
                             response.message);
  d->current = response;
  return 1;
}
static int method(sd_bus_message *m, void *data, sd_bus_error *error) {
  Desktop *d = data;
  const char *name = sd_bus_message_get_member(m);
  Request r = {0};
  if (!strcmp(name, "Play"))
    r.cmd = RESUME;
  else if (!strcmp(name, "Pause"))
    r.cmd = PAUSE;
  else if (!strcmp(name, "PlayPause"))
    r.cmd = TOGGLE;
  else if (!strcmp(name, "Stop"))
    r.cmd = STOP;
  else if (!strcmp(name, "Next"))
    r.cmd = NEXT;
  else if (!strcmp(name, "Previous"))
    r.cmd = PREVIOUS;
  else {
    int64_t us;
    int ret;
    if (!strcmp(name, "SetPosition")) {
      const char *id;
      char current[80];
      track_id(&d->current, current);
      if ((ret = sd_bus_message_read(m, "ox", &id, &us)) < 0)
        return ret;
      if (strcmp(id, current) || us < 0 || us > d->current.duration_us)
        return sd_bus_reply_method_return(m, "");
    } else {
      if ((ret = sd_bus_message_read(m, "x", &us)) < 0)
        return ret;
      if (__builtin_add_overflow(us, d->current.position_us, &us))
        return -ERANGE;
    }
    r.cmd = SEEK_ABS;
    snprintf(r.path, sizeof(r.path), "%lld", (long long)us);
  }
  int ret = send_command(d, r, error);
  if (ret < 0)
    return ret;
  if (r.cmd == SEEK_ABS)
    sd_bus_emit_signal(d->bus, OBJECT, PLAYER, "Seeked", "x",
                       d->current.position_us);
  return sd_bus_reply_method_return(m, "");
}
static const char *loop_name(int repeat) {
  return repeat == 1 ? "Track" : repeat == 2 ? "Playlist" : "None";
}
static int get(sd_bus *bus, const char *path, const char *interface,
               const char *name, sd_bus_message *reply, void *data,
               sd_bus_error *error) {
  (void)bus;
  (void)path;
  (void)interface;
  (void)error;
  State *s = &((Desktop *)data)->current;
  if (!strcmp(name, "Identity"))
    return sd_bus_message_append(reply, "s", "Music");
  if (!strcmp(name, "PlaybackStatus"))
    return sd_bus_message_append(reply, "s",
                                 s->playing    ? "Playing"
                                 : s->track[0] ? "Paused"
                                               : "Stopped");
  if (!strcmp(name, "Volume"))
    return sd_bus_message_append(reply, "d", s->volume / 100.);
  if (!strcmp(name, "LoopStatus"))
    return sd_bus_message_append(reply, "s", loop_name(s->repeat));
  if (!strcmp(name, "Rate") || !strcmp(name, "MinimumRate") ||
      !strcmp(name, "MaximumRate"))
    return sd_bus_message_append(reply, "d", 1.);
  if (!strcmp(name, "Position"))
    return sd_bus_message_append(reply, "x", s->position_us);
  if (!strcmp(name, "Shuffle"))
    return sd_bus_message_append(reply, "b", s->shuffle);
  if (!strcmp(name, "SupportedUriSchemes") ||
      !strcmp(name, "SupportedMimeTypes"))
    return sd_bus_message_append(reply, "as", 0);
  if (!strcmp(name, "Metadata")) {
    int ret = sd_bus_message_open_container(reply, 'a', "{sv}");
    if (ret < 0)
      return ret;
    if (s->track[0]) {
      char id[80];
      track_id(s, id);
      const char *file = strrchr(s->track, '/');
      if ((ret = sd_bus_message_append(reply, "{sv}{sv}{sv}{sv}{sv}",
                                       "mpris:trackid", "o", id, "mpris:length",
                                       "x", s->duration_us, "xesam:title", "s",
                                       s->title[0] ? s->title
                                       : file      ? file + 1
                                                   : s->track,
                                       "xesam:artist", "as", 1, s->artist,
                                       "xesam:album", "s", s->album)) < 0)
        return ret;
    }
    return sd_bus_message_close_container(reply);
  }
  return sd_bus_message_append(reply, "b", !strcmp(interface, PLAYER));
}
static int set(sd_bus *bus, const char *path, const char *interface,
               const char *name, sd_bus_message *value, void *data,
               sd_bus_error *error) {
  (void)bus;
  (void)path;
  (void)interface;
  Request r = {0};
  int ret;
  if (!strcmp(name, "Volume")) {
    double v;
    if ((ret = sd_bus_message_read(value, "d", &v)) < 0)
      return ret;
    if (!isfinite(v))
      return -EINVAL;
    r.cmd = VOLUME;
    r.number = (int)round(fmin(1, fmax(0, v)) * 100);
  } else if (!strcmp(name, "Shuffle")) {
    r.cmd = SHUFFLE;
    if ((ret = sd_bus_message_read(value, "b", &r.number)) < 0)
      return ret;
  } else {
    const char *v;
    if ((ret = sd_bus_message_read(value, "s", &v)) < 0)
      return ret;
    r.cmd = REPEAT;
    r.number = !strcmp(v, "None")       ? 0
               : !strcmp(v, "Track")    ? 1
               : !strcmp(v, "Playlist") ? 2
                                        : -1;
  }
  return send_command(data, r, error);
}
#define PROP(name, type)                                                       \
  SD_BUS_PROPERTY(name, type, get, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE)
#define WRITABLE(name, type)                                                   \
  SD_BUS_WRITABLE_PROPERTY(name, type, get, set, 0,                            \
                           SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE)
#define METHOD(name, args)                                                     \
  SD_BUS_METHOD(name, args, "", method, SD_BUS_VTABLE_UNPRIVILEGED)
static const sd_bus_vtable root[] = {SD_BUS_VTABLE_START(0),
                                     PROP("Identity", "s"),
                                     PROP("CanQuit", "b"),
                                     PROP("CanRaise", "b"),
                                     PROP("HasTrackList", "b"),
                                     PROP("SupportedUriSchemes", "as"),
                                     PROP("SupportedMimeTypes", "as"),
                                     SD_BUS_VTABLE_END};
static const sd_bus_vtable player[] = {
    SD_BUS_VTABLE_START(0),
    METHOD("Play", ""),
    METHOD("Pause", ""),
    METHOD("PlayPause", ""),
    METHOD("Stop", ""),
    METHOD("Next", ""),
    METHOD("Previous", ""),
    METHOD("Seek", "x"),
    METHOD("SetPosition", "ox"),
    SD_BUS_SIGNAL("Seeked", "x", 0),
    PROP("PlaybackStatus", "s"),
    PROP("Metadata", "a{sv}"),
    SD_BUS_PROPERTY("Position", "x", get, 0, 0),
    PROP("Rate", "d"),
    PROP("MinimumRate", "d"),
    PROP("MaximumRate", "d"),
    PROP("CanControl", "b"),
    PROP("CanGoNext", "b"),
    PROP("CanGoPrevious", "b"),
    PROP("CanPlay", "b"),
    PROP("CanPause", "b"),
    PROP("CanSeek", "b"),
    WRITABLE("Volume", "d"),
    WRITABLE("Shuffle", "b"),
    WRITABLE("LoopStatus", "s"),
    SD_BUS_VTABLE_END};
static void *service(void *ptr) {
  Desktop *d = ptr;
  State hello;
  exchange(d->fd, (Request){.cmd = INTERNAL}, &hello);
  if (sd_bus_open_user(&d->bus) < 0 ||
      sd_bus_add_object_vtable(d->bus, NULL, OBJECT, ROOT, root, d) < 0 ||
      sd_bus_add_object_vtable(d->bus, NULL, OBJECT, PLAYER, player, d) < 0 ||
      sd_bus_request_name(d->bus, ROOT ".asdfg", 0) < 0)
    goto end;
  struct pollfd fds[] = {{sd_bus_get_fd(d->bus), POLLIN, 0},
                         {d->notify, POLLIN, 0}};
  State published = {0};
  while (!atomic_load(&d->stop)) {
    int ret;
    while ((ret = sd_bus_process(d->bus, NULL)) > 0 && !atomic_load(&d->stop)) {
    }
    if (ret < 0)
      break;
    fds[0].events = sd_bus_get_events(d->bus);
    if (poll(fds, 2, -1) < 0) {
      if (errno == EINTR)
        continue;
      break;
    }
    if (fds[1].revents) {
      eventfd_t n;
      eventfd_read(d->notify, &n);
      pthread_mutex_lock(&d->lock);
      d->current = d->pending;
      pthread_mutex_unlock(&d->lock);
      State *s = &d->current;
      if (s->playing != published.playing ||
          strcmp(s->track, published.track) || s->volume != published.volume ||
          s->shuffle != published.shuffle || s->repeat != published.repeat)
        sd_bus_emit_properties_changed(d->bus, OBJECT, PLAYER, "Metadata",
                                       "PlaybackStatus", "Volume", "LoopStatus",
                                       "Shuffle", NULL);
      published = *s;
    }
  }
end:
  sd_bus_flush_close_unref(d->bus);
  return NULL;
}
Desktop *desktop_start(void) {
  Desktop *d = calloc(1, sizeof(*d));
  if (!d)
    return NULL;
  d->fd = endpoint(false);
  d->notify = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (d->fd < 0 || d->notify < 0 || pthread_mutex_init(&d->lock, NULL) ||
      pthread_create(&d->worker, NULL, service, d)) {
    if (d->fd >= 0)
      close(d->fd);
    if (d->notify >= 0)
      close(d->notify);
    free(d);
    return NULL;
  }
  return d;
}
void desktop_update(Desktop *d, const State *s) {
  if (!d)
    return;
  pthread_mutex_lock(&d->lock);
  d->pending = *s;
  pthread_mutex_unlock(&d->lock);
  eventfd_write(d->notify, 1);
}
void desktop_stop(Desktop *d) {
  if (!d)
    return;
  atomic_store(&d->stop, true);
  shutdown(d->fd, SHUT_RDWR);
  eventfd_write(d->notify, 1);
  pthread_join(d->worker, NULL);
  close(d->fd);
  close(d->notify);
  pthread_mutex_destroy(&d->lock);
  free(d);
}
