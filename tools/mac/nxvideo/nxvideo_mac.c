#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/mem.h>

#include "nxvideo.h"

struct NxvDecoder {
  AVCodecContext *avctx;
  AVPacket *packet;
  AVFrame *frame;
  uint64_t frames;
  double send_ms, receive_ms;
};

static double now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}

static enum AVCodecID codec_id(int codec) {
  switch (codec) {
    case NXV_HEVC:
      return AV_CODEC_ID_HEVC;
    case NXV_H264:
      return AV_CODEC_ID_H264;
    case NXV_WMV3:
      return AV_CODEC_ID_WMV3;
    default:
      return AV_CODEC_ID_NONE;
  }
}

NxvDecoder *nxv_open(int codec, const uint8_t *extradata, int extradata_size, int width, int height, int hw, char *why,
                     int why_size) {
  (void)hw;
  const AVCodec *c = avcodec_find_decoder(codec_id(codec));
  if (!c) {
    if (why && why_size > 0) snprintf(why, (size_t)why_size, "no decoder for codec %d (%s)", codec, nxv_version());
    return NULL;
  }
  NxvDecoder *d = calloc(1, sizeof(*d));
  if (!d) return NULL;
  d->avctx = avcodec_alloc_context3(c);
  d->packet = av_packet_alloc();
  d->frame = av_frame_alloc();
  if (!d->avctx || !d->packet || !d->frame) {
    nxv_close(d);
    return NULL;
  }
  d->avctx->width = d->avctx->coded_width = width;
  d->avctx->height = d->avctx->coded_height = height;
  d->avctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
  d->avctx->thread_count = 1;
  if (extradata && extradata_size > 0) {
    d->avctx->extradata = av_mallocz((size_t)extradata_size + AV_INPUT_BUFFER_PADDING_SIZE);
    memcpy(d->avctx->extradata, extradata, (size_t)extradata_size);
    d->avctx->extradata_size = extradata_size;
  }
  if (avcodec_open2(d->avctx, c, NULL) < 0) {
    nxv_close(d);
    return NULL;
  }
  if (why && why_size > 0)
    snprintf(why, (size_t)why_size, "%s %dx%d on the CPU (%s)", c->name, width, height, nxv_version());
  return d;
}

int nxv_decode(NxvDecoder *d, const uint8_t *data, int size, NxvPicture *out) {
  const double t0 = now_ms();
  av_packet_unref(d->packet);
  if (av_new_packet(d->packet, size) < 0) return -2;
  memcpy(d->packet->data, data, (size_t)size);
  if (avcodec_send_packet(d->avctx, d->packet) < 0) return -3;
  const double t1 = now_ms();
  av_frame_unref(d->frame);
  const int err = avcodec_receive_frame(d->avctx, d->frame);
  const double t2 = now_ms();
  d->send_ms += t1 - t0;
  d->receive_ms += t2 - t1;
  if (err == AVERROR(EAGAIN) || err == AVERROR_EOF) return 0;
  if (err < 0) return -4;
  if (d->frame->format != AV_PIX_FMT_YUV420P && d->frame->format != AV_PIX_FMT_YUVJ420P &&
      d->frame->format != AV_PIX_FMT_NV12)
    return -5;
  ++d->frames;
  out->nv12 = d->frame->format == AV_PIX_FMT_NV12;
  for (int k = 0; k < 3; ++k) {
    out->data[k] = d->frame->data[k];
    out->linesize[k] = d->frame->linesize[k];
  }
  out->width = d->frame->width;
  out->height = d->frame->height;
  return 1;
}

void nxv_flush(NxvDecoder *d) {
  if (d && d->avctx) avcodec_flush_buffers(d->avctx);
}

void nxv_close(NxvDecoder *d) {
  if (!d) return;
  if (d->avctx) avcodec_free_context(&d->avctx);
  if (d->packet) av_packet_free(&d->packet);
  if (d->frame) av_frame_free(&d->frame);
  free(d);
}

void nxv_stats(NxvDecoder *d, NxvStats *out) {
  memset(out, 0, sizeof(*out));
  out->frames = d->frames;
  out->cpu_frames = d->frames;
  out->send_ms = d->send_ms;
  out->receive_ms = d->receive_ms;
  d->frames = 0;
  d->send_ms = d->receive_ms = 0;
}

void nxv_options(int keep_max_clock, int vic_copy, int verify, const char *dump_dir) {
  (void)keep_max_clock;
  (void)vic_copy;
  (void)verify;
  (void)dump_dir;
}

int nxv_is_hw(const NxvDecoder *d) {
  (void)d;
  return 0;
}

const char *nxv_version(void) {
  static char text[64];
  if (!text[0]) {
    const unsigned v = avcodec_version();
    snprintf(text, sizeof(text), "Homebrew FFmpeg, libavcodec %u.%u.%u", v >> 16, (v >> 8) & 0xFF, v & 0xFF);
  }
  return text;
}
