#include "gain.h"
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/replaygain.h>
#include <math.h>
#include <string.h>
struct Gain {
  AVFilterGraph *graph;
  AVFilterContext *input, *output;
  AVFrame *frame;
  int64_t pts;
};
int gain_open(Gain **out, AVFormatContext *fmt, int index) {
  AVStream *st = fmt->streams[index];
  AVCodecParameters *par = st->codecpar;
  const AVPacketSideData *sd = av_packet_side_data_get(
      par->coded_side_data, par->nb_coded_side_data, AV_PKT_DATA_REPLAYGAIN);
  double db = 0, peak = 0;
  if (sd && sd->size >= sizeof(AVReplayGain)) {
    AVReplayGain rg;
    memcpy(&rg, sd->data, sizeof(rg));
    if (rg.track_gain == INT32_MIN)
      return 0;
    db = rg.track_gain / 100000.;
    peak = rg.track_peak / 100000.;
  } else {
    AVDictionaryEntry *tag =
        av_dict_get(fmt->metadata, "REPLAYGAIN_TRACK_GAIN", NULL, 0);
    if (!tag)
      tag = av_dict_get(st->metadata, "REPLAYGAIN_TRACK_GAIN", NULL, 0);
    if (!tag)
      return 0;
    db = strtod(tag->value, NULL);
    tag = av_dict_get(fmt->metadata, "REPLAYGAIN_TRACK_PEAK", NULL, 0);
    if (tag)
      peak = strtod(tag->value, NULL);
  }
  if (!isfinite(db) || fabs(db) > 40)
    return 0;
  double mult = pow(10, db / 20);
  if (peak > 0 && isfinite(peak))
    mult = fmin(mult, 1 / peak);
  Gain *g = calloc(1, sizeof(*g));
  if (!g)
    return AVERROR(ENOMEM);
  *out = g;
  g->graph = avfilter_graph_alloc();
  g->frame = av_frame_alloc();
  if (!g->graph || !g->frame)
    return AVERROR(ENOMEM);
  g->graph->nb_threads = 1;
  int ret = avfilter_graph_create_filter(
      &g->input, avfilter_get_by_name("abuffer"), "pcm",
      "sample_rate=48000:sample_fmt=flt:time_base=1/"
      "48000:channel_layout=stereo",
      NULL, g->graph);
  if (ret < 0)
    return ret;
  char args[64];
  snprintf(args, sizeof(args), "volume=%.12f:precision=float", mult);
  AVFilterContext *volume = NULL;
  if ((ret = avfilter_graph_create_filter(
           &volume, avfilter_get_by_name("volume"), "replaygain", args, NULL,
           g->graph)) < 0 ||
      (ret = avfilter_graph_create_filter(&g->output,
                                          avfilter_get_by_name("abuffersink"),
                                          "out", NULL, NULL, g->graph)) < 0 ||
      (ret = avfilter_link(g->input, 0, volume, 0)) < 0 ||
      (ret = avfilter_link(volume, 0, g->output, 0)) < 0)
    return ret;
  return avfilter_graph_config(g->graph, NULL);
}
int gain_apply(Gain *g, float (*pcm)[2], int n) {
  AVFrame *f = g->frame;
  f->format = AV_SAMPLE_FMT_FLT;
  f->sample_rate = 48000;
  f->ch_layout = (AVChannelLayout)AV_CHANNEL_LAYOUT_STEREO;
  f->nb_samples = n;
  f->pts = g->pts;
  g->pts += n;
  int ret = av_frame_get_buffer(f, 0);
  if (ret < 0)
    return ret;
  memcpy(f->data[0], pcm, (size_t)n * 8);
  if ((ret = av_buffersrc_add_frame_flags(g->input, f, 0)) >= 0 &&
      (ret = av_buffersink_get_frame(g->output, f)) >= 0) {
    if (f->nb_samples != n || f->format != AV_SAMPLE_FMT_FLT)
      ret = AVERROR_INVALIDDATA;
    else
      memcpy(pcm, f->data[0], (size_t)n * 8);
  }
  av_frame_unref(f);
  return ret;
}
void gain_close(Gain *g) {
  if (g) {
    avfilter_graph_free(&g->graph);
    av_frame_free(&g->frame);
    free(g);
  }
}
