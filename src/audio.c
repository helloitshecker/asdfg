#include "audio.h"
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>
#include <math.h>
#include <pipewire/pipewire.h>
#include <pthread.h>
#include <spa/param/audio/format-utils.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { RATE = 48000, CAP = 16384 };
struct Audio {
  AVFormatContext *format;
  AVCodecContext *codec;
  SwrContext *swr;
  int index;
  struct pw_thread_loop *loop;
  struct pw_stream *stream;
  bool running, spawned;
  pthread_t worker;
  atomic_bool cancel, paused, done;
  atomic_int volume, failure;
  atomic_uint_fast64_t read, write, latency;
  int64_t start;
  float ring[CAP][2];
};

static void output(void *data) {
  Audio *a = data;
  struct pw_buffer *pb = pw_stream_dequeue_buffer(a->stream);
  if (!pb)
    return;
  struct spa_data *buf = &pb->buffer->datas[0];
  if (!buf->data || !buf->chunk)
    goto out;
  size_t n = buf->maxsize / sizeof(a->ring[0]);
  if (pb->requested && pb->requested < n)
    n = pb->requested;
  uint64_t r = atomic_load(&a->read);
  size_t count = atomic_load(&a->write) - r;
  if (count > n)
    count = n;
  if (atomic_load(&a->paused))
    count = 0;
  float *dst = buf->data, gain = atomic_load(&a->volume) * 0.01f;
  for (size_t i = 0; i < count; i++) {
    dst[2 * i] = a->ring[(r + i) % CAP][0] * gain;
    dst[2 * i + 1] = a->ring[(r + i) % CAP][1] * gain;
  }
  memset(dst + 2 * count, 0, (n - count) * 8);
  struct pw_time timing;
  if (pw_stream_get_time_n(a->stream, &timing, sizeof(timing)) == 0 &&
      timing.rate.denom)
    atomic_store(&a->latency,
                 timing.queued + timing.buffered +
                     (uint64_t)(fmax(0, (double)timing.delay) *
                                timing.rate.num * RATE / timing.rate.denom));
  atomic_store(&a->read, r + count);
  pb->size = n;
  buf->chunk->offset = 0;
  buf->chunk->stride = 8;
  buf->chunk->size = n * 8;
out:
  pw_stream_queue_buffer(a->stream, pb);
}
static void stream_state(void *data, enum pw_stream_state old,
                         enum pw_stream_state state, const char *error) {
  (void)old;
  (void)error;
  if (state == PW_STREAM_STATE_ERROR)
    atomic_store(&((Audio *)data)->failure, AVERROR(EIO));
}
static const struct pw_stream_events events = {.version =
                                                   PW_VERSION_STREAM_EVENTS,
                                               .process = output,
                                               .state_changed = stream_state};

static int convert(Audio *a, AVFrame *frame, int skip) {
  int samples = frame ? frame->nb_samples : 0;
  int bound = swr_get_out_samples(a->swr, samples);
  if (bound < 0 || bound > RATE * 20)
    return AVERROR_INVALIDDATA;
  float (*out)[2] = av_malloc_array(bound ? bound : 1, sizeof(*out));
  if (!out)
    return AVERROR(ENOMEM);
  uint8_t *planes[] = {(uint8_t *)out};
  int n = swr_convert(a->swr, planes, bound,
                      frame ? (const uint8_t **)frame->extended_data : NULL,
                      samples);
  for (int i = skip; i < n && !atomic_load(&a->cancel);) {
    uint64_t w = atomic_load(&a->write);
    size_t room = CAP - (w - atomic_load(&a->read));
    if (!room) {
      usleep(5000);
      continue;
    }
    size_t take = FFMIN(room, (size_t)(n - i));
    take = FFMIN(take, CAP - w % CAP);
    memcpy(a->ring[w % CAP], out + i, take * sizeof(*out));
    i += (int)take;
    atomic_store(&a->write, w + take);
  }
  av_free(out);
  return n;
}
static void *decode(void *data) {
  Audio *a = data;
  AVFrame *frame = av_frame_alloc();
  AVPacket *pkt = av_packet_alloc();
  int ret = AVERROR(ENOMEM);
  if (!frame || !pkt)
    goto end;
  AVStream *st = a->format->streams[a->index];
  int64_t origin = st->start_time == AV_NOPTS_VALUE ? 0 : st->start_time;
  if (a->start &&
      (ret = av_seek_frame(
           a->format, a->index,
           origin + av_rescale_q(a->start, AV_TIME_BASE_Q, st->time_base),
           AVSEEK_FLAG_BACKWARD)) < 0)
    goto end;
  while (!atomic_load(&a->cancel)) {
    ret = av_read_frame(a->format, pkt);
    bool eof = ret == AVERROR_EOF;
    if (ret < 0 && !eof)
      break;
    if (!eof && pkt->stream_index != a->index) {
      av_packet_unref(pkt);
      continue;
    }
    ret = avcodec_send_packet(a->codec, eof ? NULL : pkt);
    av_packet_unref(pkt);
    if (ret < 0)
      break;
    while ((ret = avcodec_receive_frame(a->codec, frame)) == 0 &&
           !atomic_load(&a->cancel)) {
      int skip = 0;
      if (a->start && frame->best_effort_timestamp != AV_NOPTS_VALUE) {
        int64_t delta =
            a->start - av_rescale_q(frame->best_effort_timestamp - origin,
                                    st->time_base, AV_TIME_BASE_Q);
        if (delta > 0)
          skip = (int)FFMIN(INT_MAX, av_rescale(delta, RATE, AV_TIME_BASE));
      }
      ret = convert(a, frame, skip);
      av_frame_unref(frame);
      if (ret < 0)
        break;
    }
    if (eof) {
      if (ret == AVERROR_EOF)
        ret = convert(a, NULL, 0);
      break;
    }
    if (ret != AVERROR(EAGAIN))
      break;
  }
end:
  if (ret < 0 && !atomic_load(&a->cancel))
    atomic_store(&a->failure, ret);
  av_frame_free(&frame);
  av_packet_free(&pkt);
  atomic_store(&a->done, true);
  return NULL;
}
static int interrupted(void *data) {
  return atomic_load(&((Audio *)data)->cancel);
}

Audio *audio_open(const char *path, int64_t start, bool paused, State *s) {
  struct stat st;
  int ret = AVERROR(EINVAL);
  Audio *a = NULL;
  if (*path != '/' || stat(path, &st) < 0 || !S_ISREG(st.st_mode))
    goto fail;
  a = calloc(1, sizeof(*a));
  ret = AVERROR(ENOMEM);
  if (!a || !(a->format = avformat_alloc_context()))
    goto fail;
  a->start = start;
  atomic_store(&a->volume, s->volume);
  atomic_store(&a->paused, paused);
  a->format->interrupt_callback = (AVIOInterruptCB){interrupted, a};
  AVDictionary *opts = NULL;
  av_dict_set(&opts, "protocol_whitelist", "file", 0);
  av_dict_set(&opts, "format_whitelist",
              "flac,wav,mp3,aac,ogg,aiff,mov,matroska,asf,ape,wv,tta,au,ac3",
              0);
  ret = avformat_open_input(&a->format, path, NULL, &opts);
  av_dict_free(&opts);
  if (ret < 0 || (ret = avformat_find_stream_info(a->format, NULL)) < 0)
    goto fail;
  const AVCodec *decoder;
  if ((ret = av_find_best_stream(a->format, AVMEDIA_TYPE_AUDIO, -1, -1,
                                 &decoder, 0)) < 0)
    goto fail;
  a->index = ret;
  a->codec = avcodec_alloc_context3(decoder);
  if (!a->codec) {
    ret = AVERROR(ENOMEM);
    goto fail;
  }
  if ((ret = avcodec_parameters_to_context(
           a->codec, a->format->streams[a->index]->codecpar)) < 0 ||
      (ret = avcodec_open2(a->codec, decoder, NULL)) < 0)
    goto fail;
  AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
  if ((ret = swr_alloc_set_opts2(&a->swr, &stereo, AV_SAMPLE_FMT_FLT, RATE,
                                 &a->codec->ch_layout, a->codec->sample_fmt,
                                 a->codec->sample_rate, 0, NULL)) < 0 ||
      (ret = swr_init(a->swr)) < 0)
    goto fail;
  pw_init(NULL, NULL);
  a->loop = pw_thread_loop_new("audio-output", NULL);
  ret = AVERROR(EIO);
  if (!a->loop)
    goto fail;
  a->stream = pw_stream_new_simple(
      pw_thread_loop_get_loop(a->loop), "Music",
      pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY,
                        "Playback", PW_KEY_MEDIA_ROLE, "Music", NULL),
      &events, a);
  if (!a->stream)
    goto fail;
  uint8_t storage[512];
  struct spa_pod_builder builder =
      SPA_POD_BUILDER_INIT(storage, sizeof(storage));
  struct spa_audio_info_raw info = {
      .format = SPA_AUDIO_FORMAT_F32,
      .rate = RATE,
      .channels = 2,
      .position = {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR}};
  const struct spa_pod *param =
      spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info);
  if ((ret = pw_stream_connect(a->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                               PW_STREAM_FLAG_AUTOCONNECT |
                                   PW_STREAM_FLAG_MAP_BUFFERS |
                                   PW_STREAM_FLAG_RT_PROCESS,
                               &param, 1)) < 0 ||
      (ret = pw_thread_loop_start(a->loop)) < 0)
    goto fail;
  a->running = true;
  ret = pthread_create(&a->worker, NULL, decode, a);
  if (ret) {
    ret = AVERROR(ret);
    goto fail;
  }
  a->spawned = true;
  const char *tags[] = {"title", "artist", "album"};
  char *fields[] = {s->title, s->artist, s->album};
  for (int i = 0; i < 3; i++) {
    AVDictionaryEntry *entry =
        av_dict_get(a->format->metadata, tags[i], NULL, 0);
    if (!entry)
      entry =
          av_dict_get(a->format->streams[a->index]->metadata, tags[i], NULL, 0);
    snprintf(fields[i], 256, "%s", entry ? entry->value : "");
  }
  s->duration_us = FFMAX(0, a->format->duration);
  return a;
fail:
  s->error = 1;
  av_strerror(ret, s->message, sizeof(s->message));
  audio_close(a);
  return NULL;
}
void audio_close(Audio *a) {
  if (!a)
    return;
  atomic_store(&a->cancel, true);
  if (a->running)
    pw_thread_loop_stop(a->loop);
  if (a->spawned)
    pthread_join(a->worker, NULL);
  if (a->stream)
    pw_stream_destroy(a->stream);
  if (a->loop)
    pw_thread_loop_destroy(a->loop);
  swr_free(&a->swr);
  avcodec_free_context(&a->codec);
  avformat_close_input(&a->format);
  free(a);
}
void audio_pause(Audio *a, bool paused) { atomic_store(&a->paused, paused); }
void audio_volume(Audio *a, int volume) { atomic_store(&a->volume, volume); }
bool audio_snapshot(Audio *a, State *s) {
  uint64_t frames = atomic_load(&a->read), latency = atomic_load(&a->latency);
  s->position_us =
      a->start +
      av_rescale(frames > latency ? frames - latency : 0, AV_TIME_BASE, RATE);
  int error = atomic_load(&a->failure);
  if (error) {
    s->error = 1;
    av_strerror(error, s->message, sizeof(s->message));
    return false;
  }
  return !(atomic_load(&a->done) && frames == atomic_load(&a->write));
}
