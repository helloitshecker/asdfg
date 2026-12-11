#include "visual.h"
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
#include <pango/pangocairo.h>
#include <pthread.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>

static struct ncvisual *picture(const AVPacket *pkt, enum AVCodecID id,
                                unsigned *accent) {
  if (!pkt || pkt->size <= 0 || pkt->size > 16 * 1024 * 1024)
    return NULL;
  const AVCodec *codec = avcodec_find_decoder(id);
  if (!codec)
    return NULL;
  AVCodecContext *c = avcodec_alloc_context3(codec);
  AVFrame *f = av_frame_alloc();
  struct ncvisual *image = NULL;
  if (!c || !f)
    goto done;
  c->max_pixels = 24000000;
  if (avcodec_open2(c, codec, NULL) < 0 || avcodec_send_packet(c, pkt) < 0 ||
      avcodec_receive_frame(c, f) < 0 || f->width < 1 || f->height < 1)
    goto done;
  double scale = FFMIN(1., 720. / FFMAX(f->width, f->height));
  int w = FFMAX(1, (int)(f->width * scale)),
      h = FFMAX(1, (int)(f->height * scale));
  uint32_t *pixels = calloc((size_t)w * h, sizeof(*pixels));
  if (!pixels)
    goto done;
  struct SwsContext *sc =
      sws_getContext(f->width, f->height, f->format, w, h, AV_PIX_FMT_RGBA,
                     SWS_AREA, NULL, NULL, NULL);
  uint8_t *planes[] = {(uint8_t *)pixels, NULL, NULL, NULL};
  int strides[] = {4 * w, 0, 0, 0};
  if (sc && sws_scale(sc, (const uint8_t *const *)f->data, f->linesize, 0,
                      f->height, planes, strides) == h) {
    unsigned bins[512] = {0}, best = 0, score = 0;
    for (int i = 0; i < w * h; i += 3) {
      unsigned r = ncpixel_r(pixels[i]) >> 5, g = ncpixel_g(pixels[i]) >> 5,
               b = ncpixel_b(pixels[i]) >> 5;
      unsigned k = r * 64 + g * 8 + b;
      unsigned value =
          ++bins[k] * (1 + FFMAX(r, FFMAX(g, b)) - FFMIN(r, FFMIN(g, b)));
      if (value > score) {
        score = value;
        best = k;
      }
    }
    *accent = ((best / 64 * 19 + 106) << 16) |
              ((best / 8 % 8 * 19 + 106) << 8) | (best % 8 * 19 + 106);
    image = ncvisual_from_rgba(pixels, h, w * 4, w);
  }
  sws_freeContext(sc);
  free(pixels);
done:
  av_frame_free(&f);
  avcodec_free_context(&c);
  return image;
}
static struct ncvisual *load_image(const char *track, unsigned *accent) {
  char path[PATH_MAX];
  const char *slash = strrchr(track, '/');
  if (!slash)
    return NULL;
  const char *names[] = {"cover.jpg", "cover.png", "folder.jpg", "front.jpg"};
  for (size_t i = 0; i < 4; i++) {
    if (snprintf(path, sizeof(path), "%.*s/%s", (int)(slash - track), track,
                 names[i]) >= (int)sizeof(path))
      continue;
    struct stat st;
    if (stat(path, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        st.st_size > 16 * 1024 * 1024)
      continue;
    FILE *f = fopen(path, "rb");
    if (!f)
      continue;
    AVPacket *pkt = av_packet_alloc();
    struct ncvisual *img = NULL;
    if (pkt && av_new_packet(pkt, (int)st.st_size) >= 0 &&
        fread(pkt->data, 1, pkt->size, f) == (size_t)pkt->size)
      img = picture(pkt, i == 1 ? AV_CODEC_ID_PNG : AV_CODEC_ID_MJPEG, accent);
    av_packet_free(&pkt);
    fclose(f);
    if (img)
      return img;
  }
  AVFormatContext *fmt = NULL;
  AVDictionary *opts = NULL;
  av_dict_set(&opts, "protocol_whitelist", "file", 0);
  av_dict_set(&opts, "format_whitelist",
              "flac,wav,mp3,aac,ogg,aiff,mov,matroska,asf,ape,wv,tta,au,ac3",
              0);
  struct ncvisual *img = NULL;
  if (avformat_open_input(&fmt, track, NULL, &opts) >= 0) {
    for (unsigned i = 0; i < fmt->nb_streams && !img; i++) {
      AVStream *st = fmt->streams[i];
      if (st->disposition & AV_DISPOSITION_ATTACHED_PIC)
        img = picture(&st->attached_pic, st->codecpar->codec_id, accent);
    }
  }
  av_dict_free(&opts);
  avformat_close_input(&fmt);
  return img;
}
int image_refresh(struct notcurses *nc, struct ncplane *plane,
                  struct ncvisual *image) {
  if (!plane || !image)
    return -1;
  struct ncvisual_options opts = {
      .n = plane,
      .blitter = notcurses_canpixel(nc) ? NCBLIT_PIXEL : NCBLIT_2x1,
      .scaling = NCSCALE_SCALE};
  return ncvisual_blit(nc, image, &opts) ? 0 : -1;
}

void image_fit(struct notcurses *nc, struct ncvisual *image, int rows, int cols,
               int *fit_rows, int *fit_cols) {
  *fit_rows = rows;
  *fit_cols = cols;
  ncvgeom geo;
  if (!image || ncvisual_geom(nc, image, NULL, &geo) < 0 || !geo.cdimx ||
      !geo.cdimy || !geo.pixx || !geo.pixy)
    return;
  double cell = (double)geo.cdimx / geo.cdimy;
  double aspect = (double)geo.pixx / geo.pixy;
  int fitted_rows = rows;
  int fitted_cols = (int)lround(rows * aspect / cell);
  if (fitted_cols > cols) {
    fitted_cols = cols;
    fitted_rows = (int)lround(cols * cell / aspect);
  }
  if (fitted_rows >= 1 && fitted_cols >= 1) {
    *fit_rows = fitted_rows;
    *fit_cols = fitted_cols;
  }
}

struct ncplane *image_place(struct notcurses *nc, struct ncvisual *image, int y,
                            int x, int rows, int cols) {
  int fit_rows, fit_cols;
  image_fit(nc, image, rows, cols, &fit_rows, &fit_cols);
  y += (rows - fit_rows) / 2;
  x += (cols - fit_cols) / 2;
  rows = fit_rows;
  cols = fit_cols;
  struct ncplane_options box = {.y = y, .x = x, .rows = rows, .cols = cols};
  struct ncplane *p = ncplane_create(notcurses_stdplane(nc), &box);
  if (!p)
    return NULL;
  struct ncvisual_options opts = {
      .n = p,
      .blitter = notcurses_canpixel(nc) ? NCBLIT_PIXEL : NCBLIT_2x1,
      .scaling = NCSCALE_SCALE};
  if (!ncvisual_blit(nc, image, &opts)) {
    ncplane_destroy(p);
    return NULL;
  }
  return p;
}
struct ncplane *headline_plane(struct notcurses *nc, const char *text, int y,
                               int x, int rows, int cols,
                               struct ncvisual **image_out) {
  ncvgeom geo;
  if (!notcurses_canpixel(nc) || ncvisual_geom(nc, NULL, NULL, &geo) < 0 ||
      !geo.cdimx || !geo.cdimy)
    return NULL;
  int w = FFMIN(3000u, cols * geo.cdimx), h = FFMIN(600u, rows * geo.cdimy);
  cairo_surface_t *surface =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
  cairo_t *cr = cairo_create(surface);
  PangoLayout *layout = pango_cairo_create_layout(cr);
  PangoFontDescription *font = pango_font_description_from_string("Sans Bold");
  pango_font_description_set_absolute_size(
      font, FFMIN(h * .63, geo.cdimy * 2.3) * PANGO_SCALE);
  pango_layout_set_font_description(layout, font);
  pango_layout_set_width(layout, w * PANGO_SCALE);
  pango_layout_set_height(layout, h * PANGO_SCALE);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
  char *valid = g_utf8_make_valid(text, -1);
  pango_layout_set_text(layout, valid, -1);
  g_free(valid);
  cairo_set_source_rgb(cr, .98, .96, 1);
  pango_cairo_show_layout(cr, layout);
  cairo_surface_flush(surface);
  // White ink uses the coverage channel; convert from Cairo's premultiplied
  // ARGB.
  uint32_t *pixels = (uint32_t *)cairo_image_surface_get_data(surface);
  struct ncplane *p = NULL;
  if (pixels) {
    for (int i = 0; i < w * h; i++)
      pixels[i] = (pixels[i] & 0xff000000) | 0x00ffffff;
    struct ncvisual *img = ncvisual_from_rgba(pixels, h, w * 4, w);
    if (img) {
      p = image_place(nc, img, y, x, rows, cols);
      if (p && image_out)
        *image_out = img;
      else
        ncvisual_destroy(img);
    }
  }
  pango_font_description_free(font);
  g_object_unref(layout);
  cairo_destroy(cr);
  cairo_surface_destroy(surface);
  return p;
}
void sleeve_mat(struct ncplane *p, const Sleeve *v) {
  if (!v->mat_h || !v->mat_w)
    return;
  ncplane_set_bg_rgb(p, 0x0b0810);
  ncplane_set_fg_rgb(p, 0x0b0810);
  char spaces[257];
  memset(spaces, ' ', sizeof(spaces) - 1);
  spaces[sizeof(spaces) - 1] = 0;
  for (int i = 0; i < v->mat_h; i++)
    for (int done = 0; done < v->mat_w;) {
      int take = v->mat_w - done > 256 ? 256 : v->mat_w - done;
      ncplane_putnstr_yx(p, v->mat_y + i, v->mat_x + done, (size_t)take,
                         spaces);
      done += take;
    }
}
void sleeve_destroy(Sleeve *v) {
  if (v->art)
    ncplane_destroy(v->art);
  if (v->type)
    ncplane_destroy(v->type);
  if (v->sub)
    ncplane_destroy(v->sub);
  ncvisual_destroy(v->type_image);
  ncvisual_destroy(v->sub_image);
  *v = (Sleeve){0};
}
void sleeve_layout(Sleeve *v, struct notcurses *nc, const State *s, bool hidden,
                   Images *images) {
  const char *path = hidden ? "" : s->track;
  unsigned rows, cols;
  notcurses_term_dim_yx(nc, &rows, &cols);
  unsigned color = 0;
  struct ncvisual *image = *path ? image_get(images, 0, path, &color) : NULL;
  if (image == v->image && !strcmp(path, v->path) && (int)rows == v->rows &&
      (int)cols == v->cols) {
    image_refresh(nc, v->art, v->image);
    image_refresh(nc, v->type, v->type_image);
    image_refresh(nc, v->sub, v->sub_image);
    return;
  }
  if (strcmp(path, v->path)) {
    sleeve_destroy(v);
    snprintf(v->path, sizeof(v->path), "%s", path);
  } else {
    if (v->art)
      ncplane_destroy(v->art);
    if (v->type)
      ncplane_destroy(v->type);
    if (v->sub)
      ncplane_destroy(v->sub);
    ncvisual_destroy(v->type_image);
    ncvisual_destroy(v->sub_image);
    v->art = v->type = v->sub = NULL;
  }
  v->rows = rows;
  v->image = image;
  v->accent = color;
  v->cols = cols;
  int cap = cols > 150 ? 150 : cols;
  int left = (cols - cap) / 2;
  v->text_x = left + (cap >= 60 ? 3 : 1);
  v->text_y = rows > 20 ? rows / 2 - 1 : 3;
  if (!*path || rows < 22 || cap < 70)
    return;
  if (v->image) {
    int art_w = cap / 2 - 4, art_h = rows > 20 ? rows - 15 : rows - 12;
    if (art_w > 60)
      art_w = 60;
    int fit_h, fit_w;
    image_fit(nc, v->image, art_h, art_w, &fit_h, &fit_w);
    int art_y = 4 + (art_h - fit_h) / 2, art_x = left + 1 + (art_w - fit_w) / 2;
    v->mat_y = art_y - 1;
    v->mat_x = art_x - 2;
    v->mat_h = fit_h + 2;
    v->mat_w = fit_w + 4;
    sleeve_mat(notcurses_stdplane(nc), v);
    v->art = image_place(nc, v->image, art_y, art_x, fit_h, fit_w);
    if (v->art) {
      v->text_x = left + art_w + 6;
      v->text_y = art_y + fit_h / 2 - 2;
      if (v->text_y < 5)
        v->text_y = 5;
    }
  }
  const char *file = strrchr(path, '/');
  int text_w = left + cap - v->text_x - 2;
  v->type = headline_plane(nc,
                           s->title[0] ? s->title
                           : file      ? file + 1
                                       : path,
                           v->text_y, v->text_x, 5, text_w, &v->type_image);
  if (s->artist[0] && text_w > 10)
    v->sub = headline_plane(nc, s->artist, v->text_y + 5, v->text_x, 2, text_w,
                            &v->sub_image);
}

// UI changes slot assignments. The single loader publishes immutable visuals;
// only the UI evicts them, so borrowed pointers survive until its next request.
typedef struct {
  char path[PATH_MAX];
  bool pending;
  struct ncvisual *image;
  unsigned accent;
} Slot;
struct Images {
  Slot slots[5];
  pthread_mutex_t lock;
  pthread_cond_t changed;
  pthread_t worker;
  bool stop;
  int notify;
};
static void *image_worker(void *ptr) {
  Images *c = ptr;
  pthread_mutex_lock(&c->lock);
  while (!c->stop) {
    int i = 0;
    while (i < 5 && !c->slots[i].pending)
      ++i;
    if (i == 5) {
      pthread_cond_wait(&c->changed, &c->lock);
      continue;
    }
    Slot *s = &c->slots[i];
    char path[PATH_MAX];
    strcpy(path, s->path);
    s->pending = false;
    pthread_mutex_unlock(&c->lock);
    unsigned accent = 0;
    struct ncvisual *img = load_image(path, &accent);
    pthread_mutex_lock(&c->lock);
    if (!strcmp(path, s->path) && !s->pending) {
      s->image = img;
      s->accent = accent;
      eventfd_write(c->notify, 1);
    } else if (img)
      ncvisual_destroy(img);
  }
  pthread_mutex_unlock(&c->lock);
  return NULL;
}
Images *images_open(void) {
  Images *c = calloc(1, sizeof(*c));
  if (!c)
    return NULL;
  c->notify = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (c->notify < 0 || pthread_mutex_init(&c->lock, NULL) ||
      pthread_cond_init(&c->changed, NULL) ||
      pthread_create(&c->worker, NULL, image_worker, c)) {
    if (c->notify >= 0)
      close(c->notify);
    free(c);
    return NULL;
  }
  return c;
}
int images_fd(Images *c) { return c ? c->notify : -1; }
struct ncvisual *image_get(Images *c, int i, const char *path,
                           unsigned *color) {
  if (!c)
    return NULL;
  pthread_mutex_lock(&c->lock);
  Slot *s = &c->slots[i];
  if (strcmp(path, s->path)) {
    if (s->image)
      ncvisual_destroy(s->image);
    strcpy(s->path, path);
    s->image = NULL;
    s->accent = 0;
    s->pending = !!*path;
    pthread_cond_signal(&c->changed);
  }
  struct ncvisual *image = s->image;
  *color = s->accent;
  pthread_mutex_unlock(&c->lock);
  return image;
}
void images_close(Images *c) {
  if (!c)
    return;
  pthread_mutex_lock(&c->lock);
  c->stop = true;
  pthread_cond_signal(&c->changed);
  pthread_mutex_unlock(&c->lock);
  pthread_join(c->worker, NULL);
  for (int i = 0; i < 5; i++)
    if (c->slots[i].image)
      ncvisual_destroy(c->slots[i].image);
  close(c->notify);
  pthread_cond_destroy(&c->changed);
  pthread_mutex_destroy(&c->lock);
  free(c);
}
