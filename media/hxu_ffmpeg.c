/* ============================================================
 *  hxu_ffmpeg.c -- an hxu_media decoder made of FFmpeg (5.1 or later).
 *  See hxu_ffmpeg.h.
 *
 *  read, audio and video run on three threads at once; each touches only
 *  its own part: read the demuxer, audio the audio decoder and resampler,
 *  video the video decoder and scaler. Packets go across as AVPackets. At
 *  the end, read hands each decoder an empty packet, which makes it give
 *  up the frames it was holding back.
 *
 *  Sound comes out as int16 at the source's own rate (hxmix resamples),
 *  stereo or mono; pictures as RGBA.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxu_ffmpeg.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    AVFormatContext *fmt;
    atomic_int       abort;
    int              ai, vi;            /* stream indexes, -1 none */
    int              flushed;           /* end packets sent: 1 audio, 2 video */
    int64_t          start;             /* the container's start, us: times count from here */

    AVCodecContext  *ac;
    SwrContext      *swr;
    AVFrame         *af;
    int16_t         *pcm;
    int              pcm_cap;           /* frames */
    int              ch;

    AVCodecContext  *vc;
    struct SwsContext *sws;
    AVFrame         *vf;
    uint8_t         *rgba;
    int              w, h;
} ff;

static int interrupted(void *p) { return atomic_load(&((ff *)p)->abort); }

static int64_t us_of(ff *f, int64_t ts, AVRational tb) {
    if (ts == AV_NOPTS_VALUE) return -1;
    int64_t t = av_rescale_q(ts, tb, (AVRational){ 1, 1000000 }) - f->start;
    return t < 0 ? 0 : t;
}

/* ---- the three calls ------------------------------------------------------------ */
static int ff_read(void *self, void **out) {
    ff *f = self;
    AVPacket *p = av_packet_alloc();
    if (!p) return HXU_MEDIA_ERROR;
    for (;;) {
        int e = av_read_frame(f->fmt, p);
        if (e < 0) {
            if (e != AVERROR_EOF && !avio_feof(f->fmt->pb)) {
                av_packet_free(&p);
                if (atomic_load(&f->abort)) return HXU_MEDIA_END;
                char msg[128];
                av_strerror(e, msg, sizeof msg);
                fprintf(stderr, "hxu_ffmpeg: read: %s\n", msg);
                return HXU_MEDIA_ERROR;
            }
            /* the end: an empty packet to each decoder, so it lets go of what it holds */
            if (f->ac && !(f->flushed & 1)) { f->flushed |= 1; *out = p; return HXU_MEDIA_AUDIO; }
            if (f->vc && !(f->flushed & 2)) { f->flushed |= 2; *out = p; return HXU_MEDIA_VIDEO; }
            av_packet_free(&p);
            return HXU_MEDIA_END;
        }
        if (p->stream_index == f->ai && f->ac) { *out = p; return HXU_MEDIA_AUDIO; }
        if (p->stream_index == f->vi && f->vc) { *out = p; return HXU_MEDIA_VIDEO; }
        av_packet_unref(p);                              /* subtitles, data, a second audio track */
    }
}

static int ff_audio(void *self, void *packet, hxu_media_pcm_fn emit, void *ctx) {
    ff *f = self;
    AVPacket *p = packet;
    if (avcodec_send_packet(f->ac, p->data || p->side_data_elems ? p : NULL) < 0 && p->data) return -1;
    AVRational tb = f->fmt->streams[f->ai]->time_base;
    while (avcodec_receive_frame(f->ac, f->af) == 0) {
        int want = swr_get_out_samples(f->swr, f->af->nb_samples);
        if (want > f->pcm_cap) {
            int16_t *n = realloc(f->pcm, (size_t)want * (size_t)f->ch * sizeof(int16_t));
            if (!n) { av_frame_unref(f->af); return -1; }
            f->pcm = n;
            f->pcm_cap = want;
        }
        uint8_t *dst = (uint8_t *)f->pcm;
        int n = swr_convert(f->swr, &dst, f->pcm_cap, (const uint8_t **)f->af->extended_data, f->af->nb_samples);
        if (n > 0) emit(ctx, f->pcm, n, us_of(f, f->af->best_effort_timestamp, tb));
        av_frame_unref(f->af);
    }
    return 0;
}

static int ff_video(void *self, void *packet, hxu_media_pic_fn emit, void *ctx) {
    ff *f = self;
    AVPacket *p = packet;
    if (avcodec_send_packet(f->vc, p->data || p->side_data_elems ? p : NULL) < 0 && p->data) return -1;
    AVRational tb = f->fmt->streams[f->vi]->time_base;
    while (avcodec_receive_frame(f->vc, f->vf) == 0) {
        f->sws = sws_getCachedContext(f->sws, f->vf->width, f->vf->height, (enum AVPixelFormat)f->vf->format,
                                      f->w, f->h, AV_PIX_FMT_RGBA, SWS_BILINEAR, NULL, NULL, NULL);
        if (f->sws) {
            uint8_t *dst[4] = { f->rgba, NULL, NULL, NULL };
            int stride[4] = { f->w * 4, 0, 0, 0 };
            sws_scale(f->sws, (const uint8_t *const *)f->vf->data, f->vf->linesize, 0, f->vf->height, dst, stride);
            emit(ctx, f->rgba, f->w * 4, us_of(f, f->vf->best_effort_timestamp, tb));
        }
        av_frame_unref(f->vf);
    }
    return 0;
}

static void ff_packet_free(void *self, void *packet) { (void)self; AVPacket *p = packet; av_packet_free(&p); }
static void ff_abort(void *self) { atomic_store(&((ff *)self)->abort, 1); }

static void ff_close(void *self) {
    ff *f = self;
    if (!f) return;
    avcodec_free_context(&f->ac);
    avcodec_free_context(&f->vc);
    swr_free(&f->swr);
    sws_freeContext(f->sws);
    av_frame_free(&f->af);
    av_frame_free(&f->vf);
    free(f->pcm);
    av_free(f->rgba);
    avformat_close_input(&f->fmt);
    free(f);
}

/* ---- opening ---------------------------------------------------------------------- */
static AVCodecContext *open_codec(AVStream *st, int threads) {
    const AVCodec *c = avcodec_find_decoder(st->codecpar->codec_id);
    if (!c) return NULL;
    AVCodecContext *cx = avcodec_alloc_context3(c);
    if (!cx) return NULL;
    if (avcodec_parameters_to_context(cx, st->codecpar) < 0) { avcodec_free_context(&cx); return NULL; }
    cx->pkt_timebase = st->time_base;
    cx->thread_count = threads;
    if (avcodec_open2(cx, c, NULL) < 0) { avcodec_free_context(&cx); return NULL; }
    return cx;
}

int hxu_ffmpeg_open(hxu_media_decoder *dec, const char *url, const hxu_ffmpeg_opts *o) {
    static int net;
    hxu_ffmpeg_opts none = { 0 };
    if (!o) o = &none;
    if (!dec || !url) return -1;
    if (!net) { avformat_network_init(); net = 1; }
    av_log_set_level(AV_LOG_ERROR);

    ff *f = calloc(1, sizeof *f);
    if (!f) return -1;
    f->ai = f->vi = -1;
    if (!(f->fmt = avformat_alloc_context())) { free(f); return -1; }
    f->fmt->interrupt_callback.callback = interrupted;   /* so a close can cut a stalled network read short */
    f->fmt->interrupt_callback.opaque = f;
    int e = avformat_open_input(&f->fmt, url, NULL, NULL);
    if (e < 0) {
        char msg[128];
        av_strerror(e, msg, sizeof msg);
        fprintf(stderr, "hxu_ffmpeg: %s: %s\n", url, msg);
        free(f);                                         /* avformat_open_input freed fmt */
        return -1;
    }
    if (avformat_find_stream_info(f->fmt, NULL) < 0) { fprintf(stderr, "hxu_ffmpeg: %s: no stream info\n", url); ff_close(f); return -1; }
    f->start = f->fmt->start_time == AV_NOPTS_VALUE ? 0 : f->fmt->start_time;

    memset(dec, 0, sizeof *dec);
    if (!o->no_audio && (f->ai = av_find_best_stream(f->fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0)) >= 0 &&
        (f->ac = open_codec(f->fmt->streams[f->ai], 1))) {
        f->ch = f->ac->ch_layout.nb_channels >= 2 ? 2 : 1;
        AVChannelLayout outl;
        av_channel_layout_default(&outl, f->ch);
        if (swr_alloc_set_opts2(&f->swr, &outl, AV_SAMPLE_FMT_S16, f->ac->sample_rate,
                                &f->ac->ch_layout, f->ac->sample_fmt, f->ac->sample_rate, 0, NULL) < 0 ||
            swr_init(f->swr) < 0 || !(f->af = av_frame_alloc())) {
            avcodec_free_context(&f->ac);
            swr_free(&f->swr);
        } else {
            dec->info.rate = (uint32_t)f->ac->sample_rate;
            dec->info.channels = (uint8_t)f->ch;
        }
    }
    if (!o->no_video && (f->vi = av_find_best_stream(f->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0)) >= 0 &&
        !(f->fmt->streams[f->vi]->disposition & AV_DISPOSITION_ATTACHED_PIC) &&
        (f->vc = open_codec(f->fmt->streams[f->vi], o->threads))) {
        int w = f->vc->width, h = f->vc->height;
        AVRational sar = f->vc->sample_aspect_ratio;      /* non-square pixels: widen to square */
        if (sar.num > 0 && sar.den > 0 && sar.num != sar.den) w = (int)((int64_t)w * sar.num / sar.den);
        if (o->max_width > 0 && w > o->max_width) { h = (int)((int64_t)h * o->max_width / w); w = o->max_width; }
        if (o->max_height > 0 && h > o->max_height) { w = (int)((int64_t)w * o->max_height / h); h = o->max_height; }
        f->w = w & ~1; f->h = h & ~1;
        if (f->w <= 0 || f->h <= 0 || !(f->vf = av_frame_alloc()) ||
            !(f->rgba = av_malloc((size_t)f->w * (size_t)f->h * 4))) {
            avcodec_free_context(&f->vc);
        } else {
            dec->info.width = f->w;
            dec->info.height = f->h;
        }
    }
    if (!f->ac && !f->vc) { fprintf(stderr, "hxu_ffmpeg: %s: nothing it can decode\n", url); ff_close(f); return -1; }
    dec->info.duration_us = f->fmt->duration > 0 ? f->fmt->duration : -1;
    dec->self = f;
    dec->read = ff_read;
    dec->audio = ff_audio;
    dec->video = ff_video;
    dec->packet_free = ff_packet_free;
    dec->abort = ff_abort;
    dec->close = ff_close;
    return 0;
}
