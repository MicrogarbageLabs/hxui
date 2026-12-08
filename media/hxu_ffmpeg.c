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
 *  stereo or mono. Pictures come out as YUV 4:2:0 for the shader to
 *  convert: straight from the decoder when it already makes that at the
 *  size wanted (H.264, HEVC, VP9 and AV1 usually do), else through
 *  swscale; or as RGBA with hxu_ffmpeg_opts.rgba. In packs mode the
 *  packs decode and hand over I420 and int16 already (hxc_pack.h); swscale
 *  is used only for RGBA or another size.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxu_ffmpeg.h"
#include "hxc_pack.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libavutil/intreadwrite.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#ifdef __linux__
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#endif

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
    uint8_t         *buf;               /* a converted picture: RGBA, or Y, U, V */
    int              w, h, yuv, hd, full;   /* hd: BT.709; full: 0..255 */
    enum AVPixelFormat yuv_fmt;         /* what to convert to: yuv420p, or yuvj420p for full range */

    /* packs mode: these decode instead of ac and vc */
    const hxc_pack_api *apk, *vpk;
    hxc_decoder     *ad, *vd;
    int              rate;              /* the rate the sound was opened at */
    int              rate_warned;
    uint8_t         *gbuf;              /* U and V of a GPU picture read back, when the window won't take it */
    size_t           gcap;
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
            if ((f->ac || f->ad) && !(f->flushed & 1)) { f->flushed |= 1; *out = p; return HXU_MEDIA_AUDIO; }
            if ((f->vc || f->vd) && !(f->flushed & 2)) { f->flushed |= 2; *out = p; return HXU_MEDIA_VIDEO; }
            av_packet_free(&p);
            return HXU_MEDIA_END;
        }
        if (p->stream_index == f->ai && (f->ac || f->ad)) { *out = p; return HXU_MEDIA_AUDIO; }
        if (p->stream_index == f->vi && (f->vc || f->vd)) { *out = p; return HXU_MEDIA_VIDEO; }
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

/* a picture through swscale: to RGBA, or to I420 at another size or from another format */
static void convert(ff *f, const uint8_t *const data[], const int ls[], int w, int h, enum AVPixelFormat fmt, int64_t t,
                    hxu_media_pic_fn emit, void *ctx) {
    f->sws = sws_getCachedContext(f->sws, w, h, fmt, f->w, f->h, f->yuv ? f->yuv_fmt : AV_PIX_FMT_RGBA,
                                  SWS_BILINEAR, NULL, NULL, NULL);
    if (!f->sws) return;
    if (!f->yuv) {                                   /* RGBA: say the matrix and range, or swscale assumes BT.601 */
        int *inv, *tab, sr, dr, br, con, sat;
        if (sws_getColorspaceDetails(f->sws, &inv, &sr, &tab, &dr, &br, &con, &sat) >= 0)
            sws_setColorspaceDetails(f->sws, sws_getCoefficients(f->hd ? SWS_CS_ITU709 : SWS_CS_ITU601),
                                     f->full, tab, 1, br, con, sat);
    }
    int cw = (f->w + 1) / 2, ch = (f->h + 1) / 2;
    uint8_t *dst[4] = { f->buf, NULL, NULL, NULL };
    int st[4] = { f->w * 4, 0, 0, 0 };
    if (f->yuv) {
        dst[1] = f->buf + (size_t)f->w * f->h;
        dst[2] = dst[1] + (size_t)cw * ch;
        st[0] = f->w; st[1] = st[2] = cw;
    }
    sws_scale(f->sws, data, ls, 0, h, dst, st);
    const uint8_t *pl[3] = { dst[0], dst[1], dst[2] };
    const int pst[3] = { st[0], st[1], st[2] };
    emit(ctx, pl, pst, t);
}

static int ff_video(void *self, void *packet, hxu_media_pic_fn emit, void *ctx) {
    ff *f = self;
    AVPacket *p = packet;
    if (avcodec_send_packet(f->vc, p->data || p->side_data_elems ? p : NULL) < 0 && p->data) return -1;
    AVRational tb = f->fmt->streams[f->vi]->time_base;
    while (avcodec_receive_frame(f->vc, f->vf) == 0) {
        AVFrame *v = f->vf;
        int64_t t = us_of(f, v->best_effort_timestamp, tb);
        if (f->yuv && (v->format == AV_PIX_FMT_YUV420P || v->format == AV_PIX_FMT_YUVJ420P) &&
            v->width == f->w && v->height == f->h) {          /* as it is: nothing to convert */
            const uint8_t *pl[3] = { v->data[0], v->data[1], v->data[2] };
            const int st[3] = { v->linesize[0], v->linesize[1], v->linesize[2] };
            emit(ctx, pl, st, t);
        } else {
            convert(f, (const uint8_t *const *)v->data, v->linesize, v->width, v->height, (enum AVPixelFormat)v->format,
                    t, emit, ctx);
        }
        av_frame_unref(v);
    }
    return 0;
}

/* ---- packs mode: the same, through hxc_pack.h ------------------------------------ */
/* An AVPacket as the pack takes it. 1 to send it, 0 for the end (drain), -1 to skip it. */
static int to_pack(AVPacket *p, AVRational tb, hxc_packet *k) {
    if (!p->data) return p->side_data_elems ? -1 : 0;    /* side data alone (a parameter change): not for packs */
    memset(k, 0, sizeof *k);
    k->data = p->data;
    k->size = (size_t)p->size;
    k->pts = p->pts == AV_NOPTS_VALUE ? HXC_NOPTS : av_rescale_q(p->pts, tb, (AVRational){ 1, 1000000 });
    k->keyframe = !!(p->flags & AV_PKT_FLAG_KEY);
    size_t n;
    const uint8_t *sd = av_packet_get_side_data(p, AV_PKT_DATA_SKIP_SAMPLES, &n);
    if (sd && n >= 8) { k->skip_start = (int)AV_RL32(sd); k->skip_end = (int)AV_RL32(sd + 4); }
    return 1;
}

static int64_t us_pack(ff *f, int64_t t) {
    if (t == HXC_NOPTS) return -1;
    t -= f->start;
    return t < 0 ? 0 : t;
}

/* send one packet (or the end) and take what comes out; each frame to out */
static int pack_run(const hxc_pack_api *api, hxc_decoder *d, AVPacket *p, AVRational tb,
                    void (*out)(ff *, const hxc_frame *, void *, void *), ff *f, void *emit, void *ctx) {
    hxc_packet k;
    int how = to_pack(p, tb, &k);
    if (how < 0) return 0;
    if (api->send(d, how ? &k : NULL) < 0 && how) return -1;
    hxc_frame fr;
    int r, errors = 0;
    while ((r = api->receive(d, &fr)) != HXC_AGAIN && r != HXC_END && errors < 8) {
        if (r == HXC_FRAME) out(f, &fr, emit, ctx);
        else errors++;
    }
    return 0;
}

static void pack_sound(ff *f, const hxc_frame *fr, void *emit, void *ctx) {
    if (fr->rate != f->rate) {                       /* the rate can't change mid-stream: hxmix was set up for the first */
        if (!f->rate_warned++) fprintf(stderr, "hxu_ffmpeg: the sound changed rate (%d Hz, was %d): left out\n", fr->rate, f->rate);
        return;
    }
    const int16_t *pcm = fr->pcm;
    if (fr->channels != f->ch) {                     /* mono where stereo was, or the other way */
        if (fr->frames > f->pcm_cap) {
            int16_t *n = realloc(f->pcm, (size_t)fr->frames * 2 * sizeof(int16_t));
            if (!n) return;
            f->pcm = n;
            f->pcm_cap = fr->frames;
        }
        for (int i = 0; i < fr->frames; i++) {
            if (f->ch == 2) f->pcm[2 * i] = f->pcm[2 * i + 1] = fr->pcm[i];
            else f->pcm[i] = (int16_t)((fr->pcm[2 * i] + fr->pcm[2 * i + 1]) / 2);
        }
        pcm = f->pcm;
    }
    ((hxu_media_pcm_fn)emit)(ctx, pcm, fr->frames, us_pack(f, fr->pts));
}

/* a pack's GPU picture as hxui's */
typedef struct { hxu_gpu_picture p; hxc_gpu *g; } gpu_pic;

static void gpu_release(hxu_gpu_picture *p) {
    gpu_pic *w = (gpu_pic *)p;
    w->g->release(w->g);
    free(w);
}

static void pack_picture(ff *f, const hxc_frame *fr, void *emit, void *ctx);

#ifdef __linux__
/* the window won't import the decoder's pictures: read a linear NV12 one through its DMA-BUF and
   pass it on as a copy (slow where the buffer is uncached, as a Pi's decoder's are, but it shows).
   A tiled one can't be read this way, and is dropped. Releases it either way. */
static void gpu_copy(ff *f, const hxc_frame *fr, void *emit, void *ctx) {
    hxc_gpu *g = fr->gpu;
    int w = g->width, h = g->height, cw = (w + 1) / 2, ch = (h + 1) / 2;
    if (g->nplanes != 2 || g->plane[0].modifier || g->plane[1].modifier ||
        g->plane[0].fourcc != 0x20203852u || g->plane[1].fourcc != 0x38385247u) { g->release(g); return; }   /* linear R8 + GR88 only */
    size_t len[2] = { g->plane[0].offset + (size_t)g->plane[0].pitch * h, g->plane[1].offset + (size_t)g->plane[1].pitch * ch };
    uint8_t *m[2] = { NULL, NULL };
    int ok = 1;
    for (int i = 0; i < 2; i++) {
        m[i] = mmap(NULL, len[i], PROT_READ, MAP_SHARED, g->plane[i].fd, 0);
        if (m[i] == MAP_FAILED) { m[i] = NULL; ok = 0; }
        struct dma_buf_sync s = { DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ };
        if (m[i]) ioctl(g->plane[i].fd, DMA_BUF_IOCTL_SYNC, &s);
    }
    size_t need = 2 * (size_t)cw * ch;
    if (ok && need > f->gcap) {
        free(f->gbuf);
        f->gcap = (f->gbuf = malloc(need)) ? need : 0;
    }
    if (ok && f->gbuf) {
        uint8_t *u = f->gbuf, *v = u + (size_t)cw * ch;
        for (int y = 0; y < ch; y++) {
            const uint8_t *s = m[1] + g->plane[1].offset + (size_t)y * g->plane[1].pitch;
            for (int x = 0; x < cw; x++) { u[y * cw + x] = s[2 * x]; v[y * cw + x] = s[2 * x + 1]; }
        }
        hxc_frame c = *fr;
        c.gpu = NULL;
        c.width = w;
        c.height = h;
        c.color = g->color;
        c.planes[0] = m[0] + g->plane[0].offset; c.strides[0] = (int)g->plane[0].pitch;
        c.planes[1] = u; c.strides[1] = cw;
        c.planes[2] = v; c.strides[2] = cw;
        pack_picture(f, &c, emit, ctx);
    }
    for (int i = 0; i < 2; i++) {
        if (!m[i]) continue;
        struct dma_buf_sync s = { DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ };
        ioctl(g->plane[i].fd, DMA_BUF_IOCTL_SYNC, &s);
        munmap(m[i], len[i]);
    }
    g->release(g);
}
#endif

static void pack_picture(ff *f, const hxc_frame *fr, void *emit, void *ctx) {
    int64_t t = us_pack(f, fr->pts);
    if (fr->gpu && hxu_media_gpu_refused(ctx)) {
#ifdef __linux__
        gpu_copy(f, fr, emit, ctx);
#else
        fr->gpu->release(fr->gpu);
#endif
        return;
    }
    if (fr->gpu) {
        gpu_pic *w = calloc(1, sizeof *w);
        if (!w) { fr->gpu->release(fr->gpu); return; }
        w->g = fr->gpu;
        w->p.type = HXU_GPU_DMABUF;
        w->p.width = fr->gpu->width;
        w->p.height = fr->gpu->height;
        w->p.colorspace = ((fr->gpu->color & 0xFF) == HXC_BT601 ? HXU_YUV_BT601 : HXU_YUV_BT709) |   /* BT.2020: near 709 */
                          ((fr->gpu->color & HXC_FULL_RANGE) ? HXU_YUV_FULL_RANGE : 0);
        w->p.nplanes = 2;
        for (int i = 0; i < 2; i++) {
            w->p.plane[i].fd = fr->gpu->plane[i].fd;
            w->p.plane[i].fourcc = fr->gpu->plane[i].fourcc;
            w->p.plane[i].offset = fr->gpu->plane[i].offset;
            w->p.plane[i].pitch = fr->gpu->plane[i].pitch;
            w->p.plane[i].modifier = fr->gpu->plane[i].modifier;
        }
        w->p.release = gpu_release;
        hxu_media_emit_gpu(ctx, &w->p, t);
        return;
    }
    if (f->yuv && fr->width == f->w && fr->height == f->h) {
        ((hxu_media_pic_fn)emit)(ctx, fr->planes, fr->strides, t);
    } else {
        int full = (fr->color & HXC_FULL_RANGE) != 0;
        convert(f, fr->planes, fr->strides, fr->width, fr->height, full ? AV_PIX_FMT_YUVJ420P : AV_PIX_FMT_YUV420P, t,
                (hxu_media_pic_fn)emit, ctx);
    }
}

static int pk_audio(void *self, void *packet, hxu_media_pcm_fn emit, void *ctx) {
    ff *f = self;
    return pack_run(f->apk, f->ad, packet, f->fmt->streams[f->ai]->time_base, pack_sound, f, (void *)emit, ctx);
}

static int pk_video(void *self, void *packet, hxu_media_pic_fn emit, void *ctx) {
    ff *f = self;
    return pack_run(f->vpk, f->vd, packet, f->fmt->streams[f->vi]->time_base, pack_picture, f, (void *)emit, ctx);
}

static void ff_packet_free(void *self, void *packet) { (void)self; AVPacket *p = packet; av_packet_free(&p); }

/* the read thread: the keyframe at or before us; hxu_media drops what comes before us */
static int ff_seek(void *self, int64_t us) {
    ff *f = self;
    int64_t ts = us + f->start;
    int e = avformat_seek_file(f->fmt, -1, INT64_MIN, ts, ts, 0);
    if (e < 0) e = avformat_seek_file(f->fmt, -1, INT64_MIN, ts, INT64_MAX, 0);   /* nothing before: the first after */
    if (e < 0) {
        char msg[128];
        av_strerror(e, msg, sizeof msg);
        fprintf(stderr, "hxu_ffmpeg: seek: %s\n", msg);
        return -1;
    }
    f->flushed = 0;                     /* the end can come again */
    return 0;
}

/* the audio or the video thread, after a seek: forget what the decoder holds */
static void ff_flush(void *self, int kind) {
    ff *f = self;
    if (kind == HXU_MEDIA_AUDIO && f->ad) {
        f->apk->flush(f->ad);
    } else if (kind == HXU_MEDIA_VIDEO && f->vd) {
        f->vpk->flush(f->vd);
    } else if (kind == HXU_MEDIA_AUDIO && f->ac) {
        avcodec_flush_buffers(f->ac);
        swr_close(f->swr);              /* drop the resampler's leftovers */
        swr_init(f->swr);
    } else if (kind == HXU_MEDIA_VIDEO && f->vc) {
        avcodec_flush_buffers(f->vc);
    }
}
static void ff_abort(void *self) { atomic_store(&((ff *)self)->abort, 1); }

static void ff_close(void *self) {
    ff *f = self;
    if (!f) return;
    avcodec_free_context(&f->ac);
    avcodec_free_context(&f->vc);
    if (f->ad) f->apk->close(f->ad);
    if (f->vd) f->vpk->close(f->vd);
    swr_free(&f->swr);
    sws_freeContext(f->sws);
    av_frame_free(&f->af);
    av_frame_free(&f->vf);
    free(f->pcm);
    free(f->gbuf);
    av_free(f->buf);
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

/* packs mode: the stream's decoder from the first pack packs.txt lists for its codec that opens it */
static hxc_decoder *open_pack(AVStream *st, const char *dir, int threads, int gpu, const hxc_pack_api **api) {
    AVCodecParameters *par = st->codecpar;
    const char *name = avcodec_get_name(par->codec_id);
    char err[512];
    hxc_params p = { name, par->codec_type == AVMEDIA_TYPE_VIDEO ? HXC_VIDEO : HXC_AUDIO, par->extradata,
                     (size_t)(par->extradata_size > 0 ? par->extradata_size : 0), par->width, par->height,
                     par->sample_rate, par->ch_layout.nb_channels, par->block_align, par->bits_per_coded_sample, threads,
                     gpu };
    hxc_decoder *d = hxc_open(dir, &p, api, err, sizeof err);
    if (!d) fprintf(stderr, "hxu_ffmpeg: %s: %s\n", name, err);
    else if (getenv("HXU_VERBOSE")) fprintf(stderr, "hxu_ffmpeg: %s through pack %s (%s)\n", name, (*api)->name, (*api)->backend(d));
    return d;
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
    if (!o->no_audio && (f->ai = av_find_best_stream(f->fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0)) >= 0) {
        AVCodecParameters *par = f->fmt->streams[f->ai]->codecpar;
        if (o->packs) {
            if ((f->ad = open_pack(f->fmt->streams[f->ai], o->packs, 1, 0, &f->apk)) && par->sample_rate > 0) {
                f->ch = par->ch_layout.nb_channels >= 2 ? 2 : 1;
                f->rate = par->sample_rate;
                dec->info.rate = (uint32_t)f->rate;
                dec->info.channels = (uint8_t)f->ch;
            } else if (f->ad) {
                f->apk->close(f->ad);
                f->ad = NULL;
            }
        } else if ((f->ac = open_codec(f->fmt->streams[f->ai], 1))) {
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
    }
    if (!o->no_video && (f->vi = av_find_best_stream(f->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0)) >= 0 &&
        !(f->fmt->streams[f->vi]->disposition & AV_DISPOSITION_ATTACHED_PIC) &&
        (o->packs ? !!(f->vd = open_pack(f->fmt->streams[f->vi], o->packs, o->threads,
                                              (o->gpu & HXU_GPU_DMABUF) && !o->rgba ? HXC_GPU_DMABUF : 0, &f->vpk))
                  : !!(f->vc = open_codec(f->fmt->streams[f->vi], o->threads)))) {
        AVCodecParameters *par = f->fmt->streams[f->vi]->codecpar;
        int w = par->width, h = par->height;
        AVRational sar = par->sample_aspect_ratio;       /* non-square pixels: widen to square */
        if (sar.num > 0 && sar.den > 0 && sar.num != sar.den) w = (int)((int64_t)w * sar.num / sar.den);
        if (o->max_width > 0 && w > o->max_width) { h = (int)((int64_t)h * o->max_width / w); w = o->max_width; }
        if (o->max_height > 0 && h > o->max_height) { w = (int)((int64_t)w * o->max_height / h); h = o->max_height; }
        f->w = w & ~1; f->h = h & ~1;
        f->yuv = !o->rgba;
        /* the matrix and range: as the stream says, else BT.709 for HD and BT.601 for SD */
        int full = par->color_range == AVCOL_RANGE_JPEG || par->format == AV_PIX_FMT_YUVJ420P ||
                   par->format == AV_PIX_FMT_YUVJ422P || par->format == AV_PIX_FMT_YUVJ444P;
        enum AVColorSpace sp = par->color_space;
        int hd = sp == AVCOL_SPC_BT709 || (sp != AVCOL_SPC_BT470BG && sp != AVCOL_SPC_SMPTE170M && par->height >= 720);
        f->yuv_fmt = full ? AV_PIX_FMT_YUVJ420P : AV_PIX_FMT_YUV420P;
        f->hd = hd; f->full = full;
        size_t bytes = f->yuv ? (size_t)f->w * f->h * 3 / 2 : (size_t)f->w * f->h * 4;
        if (f->w <= 0 || f->h <= 0 || !(f->vf = av_frame_alloc()) || !(f->buf = av_malloc(bytes))) {
            avcodec_free_context(&f->vc);
            if (f->vd) { f->vpk->close(f->vd); f->vd = NULL; }
        } else {
            dec->info.width = f->w;
            dec->info.height = f->h;
            dec->info.format = f->yuv ? HXU_MEDIA_I420 : HXU_MEDIA_RGBA;
            dec->info.colorspace = (hd ? HXU_YUV_BT709 : HXU_YUV_BT601) | (full ? HXU_YUV_FULL_RANGE : 0);
        }
    }
    if (!f->ac && !f->vc && !f->ad && !f->vd) { fprintf(stderr, "hxu_ffmpeg: %s: nothing it can decode\n", url); ff_close(f); return -1; }
    dec->info.duration_us = f->fmt->duration > 0 ? f->fmt->duration : -1;
    dec->self = f;
    dec->read = ff_read;
    dec->audio = f->ad ? pk_audio : ff_audio;
    dec->video = f->vd ? pk_video : ff_video;
    dec->packet_free = ff_packet_free;
    dec->abort = ff_abort;
    dec->close = ff_close;
    if (dec->info.duration_us > 0) {    /* a live stream has no duration and no seeking */
        dec->seek = ff_seek;
        dec->flush = ff_flush;
    }
    return 0;
}
