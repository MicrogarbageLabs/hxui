/* ============================================================
 *  hxc_ffpack.c -- a codec pack made of a trimmed libavcodec.
 *
 *  Built into a pack library (packs/Makefile) with a static libavcodec and
 *  libavutil holding only that pack's decoders, and nothing exported but
 *  hxc_pack. Turns what the decoders give into what hxc_pack.h promises:
 *  pictures as 8-bit I420 (8-bit 4:2:0 passes straight through; deeper or
 *  wider chroma is reduced here), sound as interleaved int16 in one or two
 *  channels (more are mixed down). No swscale or swresample: they would
 *  cost more than the decoders.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxc_pack.h"

#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/pixdesc.h>

#include <stdio.h>
#include <string.h>

#ifndef HXC_PACK_NAME
#define HXC_PACK_NAME "pack"
#endif

struct hxc_decoder {
    AVCodecContext *c;
    AVPacket       *pkt;
    AVFrame        *f;
    int             kind;
    uint8_t        *buf;        /* pictures converted here; int16 sound too */
    size_t          cap;
};

static int grow(hxc_decoder *d, size_t n) {
    if (n <= d->cap) return 0;
    av_free(d->buf);
    d->buf = av_malloc(n);
    d->cap = d->buf ? n : 0;
    return d->buf ? 0 : -1;
}

static hxc_decoder *p_open(const hxc_params *p, char *err, size_t es) {
    const AVCodecDescriptor *desc = avcodec_descriptor_get_by_name(p->codec);
    const AVCodec *codec = desc ? avcodec_find_decoder(desc->id) : NULL;
    if (!codec) { snprintf(err, es, "%s: not in pack %s", p->codec, HXC_PACK_NAME); return NULL; }
    hxc_decoder *d = av_mallocz(sizeof *d);
    if (!d || !(d->c = avcodec_alloc_context3(codec)) || !(d->pkt = av_packet_alloc()) || !(d->f = av_frame_alloc())) {
        snprintf(err, es, "out of memory");
        goto fail;
    }
    d->kind = p->kind;
    AVCodecContext *c = d->c;
    c->pkt_timebase = (AVRational){ 1, 1000000 };
    if (p->extra_size) {
        if (!(c->extradata = av_mallocz(p->extra_size + AV_INPUT_BUFFER_PADDING_SIZE))) { snprintf(err, es, "out of memory"); goto fail; }
        memcpy(c->extradata, p->extra, p->extra_size);
        c->extradata_size = (int)p->extra_size;
    }
    if (p->kind == HXC_VIDEO) {
        c->width = p->width;
        c->height = p->height;
        c->thread_count = p->threads;           /* 0: FFmpeg picks */
        c->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
    } else {
        c->sample_rate = p->rate;
        if (p->channels) av_channel_layout_default(&c->ch_layout, p->channels);
        c->block_align = p->block_align;
        c->bits_per_coded_sample = p->bits;
    }
    int e = avcodec_open2(c, codec, NULL);
    if (e < 0) {
        char m[128];
        av_strerror(e, m, sizeof m);
        snprintf(err, es, "%s: %s", p->codec, m);
        goto fail;
    }
    return d;
fail:
    if (d) {
        avcodec_free_context(&d->c);
        av_packet_free(&d->pkt);
        av_frame_free(&d->f);
        av_free(d);
    }
    return NULL;
}

static int p_send(hxc_decoder *d, const hxc_packet *p) {
    int e;
    if (!p) {
        e = avcodec_send_packet(d->c, NULL);
        return e < 0 && e != AVERROR_EOF ? HXC_ERROR : 0;
    }
    if (av_new_packet(d->pkt, (int)p->size) < 0) return HXC_ERROR;   /* padded, as the decoders want */
    memcpy(d->pkt->data, p->data, p->size);
    d->pkt->pts = p->pts < 0 ? AV_NOPTS_VALUE : p->pts;
    d->pkt->dts = AV_NOPTS_VALUE;
    if (p->keyframe) d->pkt->flags |= AV_PKT_FLAG_KEY;
    if (p->skip_start > 0 || p->skip_end > 0) {          /* the decoder trims these itself */
        uint8_t *sd = av_packet_new_side_data(d->pkt, AV_PKT_DATA_SKIP_SAMPLES, 10);
        if (sd) {
            AV_WL32(sd, (uint32_t)(p->skip_start > 0 ? p->skip_start : 0));
            AV_WL32(sd + 4, (uint32_t)(p->skip_end > 0 ? p->skip_end : 0));
        }
    }
    e = avcodec_send_packet(d->c, d->pkt);
    av_packet_unref(d->pkt);
    /* a broken packet isn't the end: the decoder carries on with the next */
    return e == AVERROR(ENOMEM) || e == AVERROR_EOF ? HXC_ERROR : 0;
}

/* ---- pictures ----------------------------------------------------------- */

static int color_of(const AVFrame *f) {
    int m;
    if (f->colorspace == AVCOL_SPC_BT709) m = HXC_BT709;
    else if (f->colorspace == AVCOL_SPC_BT2020_NCL || f->colorspace == AVCOL_SPC_BT2020_CL) m = HXC_BT2020;
    else if (f->colorspace == AVCOL_SPC_BT470BG || f->colorspace == AVCOL_SPC_SMPTE170M) m = HXC_BT601;
    else m = f->height >= 720 ? HXC_BT709 : HXC_BT601;
    int full = f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P ||
               f->format == AV_PIX_FMT_YUVJ422P || f->format == AV_PIX_FMT_YUVJ444P;
    return m | (full ? HXC_FULL_RANGE : 0);
}

/* one plane at w x h out of a source plane of sw x sh, (1 << sx) samples
 * across and (1 << sy) down averaged into each, bits deep, into 8 bits.
 * Averaging puts 4:2:2 and 4:4:4 chroma where 4:2:0's sits: between rows. */
static void plane(uint8_t *dst, int ds, const uint8_t *src, int ss, int sw, int sh,
                  int w, int h, int sx, int sy, int bits) {
    int shift = bits - 8 + sx + sy, half = shift ? 1 << (shift - 1) : 0;
    for (int y = 0; y < h; y++) {
        int y0 = y << sy, y1 = sy && y0 + 1 < sh ? y0 + 1 : y0;
        uint8_t *o = dst + (size_t)y * ds;
        if (bits == 8) {
            const uint8_t *a = src + (size_t)y0 * ss, *b = src + (size_t)y1 * ss;
            if (!sx && !sy) { memcpy(o, a, w); continue; }
            for (int x = 0; x < w; x++) {
                int x0 = x << sx, x1 = sx && x0 + 1 < sw ? x0 + 1 : x0;
                int v = sx && sy ? a[x0] + a[x1] + b[x0] + b[x1] : sy ? a[x0] + b[x0] : a[x0] + a[x1];
                o[x] = (uint8_t)((v + half) >> shift);
            }
        } else {
            const uint16_t *a = (const uint16_t *)(src + (size_t)y0 * ss), *b = (const uint16_t *)(src + (size_t)y1 * ss);
            for (int x = 0; x < w; x++) {
                int x0 = x << sx, x1 = sx && x0 + 1 < sw ? x0 + 1 : x0;
                int v = sx && sy ? a[x0] + a[x1] + b[x0] + b[x1] : sy ? a[x0] + b[x0] : sx ? a[x0] + a[x1] : a[x0];
                v = (v + half) >> shift;
                o[x] = (uint8_t)(v > 255 ? 255 : v);
            }
        }
    }
}

static int picture(hxc_decoder *d, hxc_frame *o) {
    AVFrame *f = d->f;
    const AVPixFmtDescriptor *pd = av_pix_fmt_desc_get(f->format);
    if (!pd || !(pd->flags & AV_PIX_FMT_FLAG_PLANAR) || (pd->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_HWACCEL)) ||
        pd->comp[0].depth > 16 || (pd->comp[0].depth > 8 && (pd->flags & AV_PIX_FMT_FLAG_BE)))   /* little-endian hosts */
        return HXC_ERROR;
    int w = f->width, h = f->height, cw = (w + 1) / 2, ch = (h + 1) / 2;
    int bits = pd->comp[0].depth, gray = pd->nb_components < 3;
    o->width = w;
    o->height = h;
    o->color = color_of(f);
    if (bits == 8 && !gray && pd->log2_chroma_w == 1 && pd->log2_chroma_h == 1) {   /* I420 already */
        for (int i = 0; i < 3; i++) { o->planes[i] = f->data[i]; o->strides[i] = f->linesize[i]; }
        return HXC_FRAME;
    }
    /* reduce: Y to 8 bits if deeper, chroma to half size each way */
    int ys = bits == 8 ? 0 : w, yn = bits == 8 ? 0 : ys * h;
    if (grow(d, (size_t)yn + 2 * (size_t)cw * ch) < 0) return HXC_ERROR;
    uint8_t *u = d->buf + yn, *v = u + (size_t)cw * ch;
    if (bits == 8) { o->planes[0] = f->data[0]; o->strides[0] = f->linesize[0]; }
    else { plane(d->buf, ys, f->data[0], f->linesize[0], w, h, w, h, 0, 0, bits); o->planes[0] = d->buf; o->strides[0] = ys; }
    if (gray) {
        memset(u, 128, 2 * (size_t)cw * ch);
    } else {
        int sx = 1 - pd->log2_chroma_w, sy = 1 - pd->log2_chroma_h;   /* 4:4:4 -> 1,1; 4:2:2 -> 0,1 */
        if (sx < 0 || sy < 0) return HXC_ERROR;                       /* 4:1:1 and the like: not here */
        int sw = AV_CEIL_RSHIFT(w, pd->log2_chroma_w), sh = AV_CEIL_RSHIFT(h, pd->log2_chroma_h);
        plane(u, cw, f->data[1], f->linesize[1], sw, sh, cw, ch, sx, sy, bits);
        plane(v, cw, f->data[2], f->linesize[2], sw, sh, cw, ch, sx, sy, bits);
    }
    o->planes[1] = u; o->strides[1] = cw;
    o->planes[2] = v; o->strides[2] = cw;
    return HXC_FRAME;
}

/* ---- sound -------------------------------------------------------------- */

static float sample(const AVFrame *f, int fmt, int planar, int nch, int c, int i) {
    const uint8_t *p = planar ? f->extended_data[c] : f->extended_data[0];
    int k = planar ? i : i * nch + c;
    switch (fmt) {
    case AV_SAMPLE_FMT_U8:  return (p[k] - 128) * (1.0f / 128);
    case AV_SAMPLE_FMT_S16: return ((const int16_t *)p)[k] * (1.0f / 32768);
    case AV_SAMPLE_FMT_S32: return ((const int32_t *)p)[k] * (1.0f / 2147483648.0f);
    case AV_SAMPLE_FMT_FLT: return ((const float *)p)[k];
    case AV_SAMPLE_FMT_DBL: return (float)((const double *)p)[k];
    default: return 0;
    }
}

static int16_t s16(float x) {
    x *= 32768;
    if (x >= 32767) return 32767;
    if (x <= -32768) return -32768;
    return (int16_t)(x < 0 ? x - 0.5f : x + 0.5f);
}

static int sound(hxc_decoder *d, hxc_frame *o) {
    AVFrame *f = d->f;
    int nch = f->ch_layout.nb_channels, n = f->nb_samples;
    if (nch < 1) return HXC_ERROR;
    int fmt = av_get_packed_sample_fmt(f->format), planar = av_sample_fmt_is_planar(f->format);
    int out = nch == 1 ? 1 : 2;
    o->rate = f->sample_rate;
    o->channels = out;
    o->frames = n;
    if (fmt == AV_SAMPLE_FMT_S16 && !planar && nch <= 2) {   /* already int16, interleaved */
        o->pcm = (const int16_t *)f->extended_data[0];
        return HXC_FRAME;
    }
    if (grow(d, (size_t)n * out * 2) < 0) return HXC_ERROR;
    int16_t *pcm = (int16_t *)d->buf;
    o->pcm = pcm;
    if (nch <= 2) {
        if (fmt == AV_SAMPLE_FMT_FLT && planar && nch == 2) {      /* the usual case (AAC, MP3): keep it tight */
            const float *l = (const float *)f->extended_data[0], *r = (const float *)f->extended_data[1];
            for (int i = 0; i < n; i++) { pcm[2 * i] = s16(l[i]); pcm[2 * i + 1] = s16(r[i]); }
        } else {
            for (int i = 0; i < n; i++)
                for (int c = 0; c < nch; c++) pcm[i * nch + c] = s16(sample(f, fmt, planar, nch, c, i));
        }
        return HXC_FRAME;
    }
    /* more than two: fronts, centre and surrounds into left and right (LFE left out) */
    const AVChannelLayout *cl = &f->ch_layout;
    int fl = av_channel_layout_index_from_channel(cl, AV_CHAN_FRONT_LEFT);
    int fr = av_channel_layout_index_from_channel(cl, AV_CHAN_FRONT_RIGHT);
    int fc = av_channel_layout_index_from_channel(cl, AV_CHAN_FRONT_CENTER);
    int sl = av_channel_layout_index_from_channel(cl, AV_CHAN_SIDE_LEFT);
    int sr = av_channel_layout_index_from_channel(cl, AV_CHAN_SIDE_RIGHT);
    if (sl < 0) sl = av_channel_layout_index_from_channel(cl, AV_CHAN_BACK_LEFT);
    if (sr < 0) sr = av_channel_layout_index_from_channel(cl, AV_CHAN_BACK_RIGHT);
    if (fl < 0 || fr < 0) { fl = 0; fr = 1; fc = sl = sr = -1; }   /* unknown order: the first two */
    const float g = 0.7071f, k = 1 / (1 + 2 * 0.7071f);
    for (int i = 0; i < n; i++) {
        float c = fc >= 0 ? g * sample(f, fmt, planar, nch, fc, i) : 0;
        float L = sample(f, fmt, planar, nch, fl, i) + c + (sl >= 0 ? g * sample(f, fmt, planar, nch, sl, i) : 0);
        float R = sample(f, fmt, planar, nch, fr, i) + c + (sr >= 0 ? g * sample(f, fmt, planar, nch, sr, i) : 0);
        pcm[2 * i] = s16(L * k);
        pcm[2 * i + 1] = s16(R * k);
    }
    return HXC_FRAME;
}

/* a frame we can't convert is an HXC_ERROR; the next receive goes on past it */
static int p_receive(hxc_decoder *d, hxc_frame *o) {
    int e = avcodec_receive_frame(d->c, d->f);
    if (e == AVERROR(EAGAIN)) return HXC_AGAIN;
    if (e == AVERROR_EOF) return HXC_END;
    if (e < 0) return HXC_ERROR;
    memset(o, 0, sizeof *o);
    int64_t t = d->f->best_effort_timestamp;
    o->pts = t == AV_NOPTS_VALUE ? -1 : t;
    return d->kind == HXC_VIDEO ? picture(d, o) : sound(d, o);
}

static void p_flush(hxc_decoder *d) { avcodec_flush_buffers(d->c); }

static void p_close(hxc_decoder *d) {
    if (!d) return;
    avcodec_free_context(&d->c);
    av_packet_free(&d->pkt);
    av_frame_free(&d->f);
    av_free(d->buf);
    av_free(d);
}

/* ---- the one export ----------------------------------------------------- */

#if defined(_WIN32)
#define HXC_EXPORT __declspec(dllexport)
#else
#define HXC_EXPORT __attribute__((visibility("default")))
#endif

static const char *names[128];

HXC_EXPORT const hxc_pack_api *hxc_pack(void) {
    static hxc_pack_api api;
    if (!api.abi) {
        /* every decoder built in, by its codec's name ("mp3", not "mp3float"), once each */
        void *it = NULL;
        const AVCodec *c;
        int n = 0;
        while ((c = av_codec_iterate(&it)) && n < (int)(sizeof names / sizeof *names) - 1) {
            if (!av_codec_is_decoder(c)) continue;
            const char *nm = avcodec_get_name(c->id);
            int dup = 0;
            for (int i = 0; i < n && !dup; i++) dup = !strcmp(names[i], nm);
            if (!dup) names[n++] = nm;
        }
        api = (hxc_pack_api){ HXC_ABI, HXC_PACK_NAME, names, p_open, p_send, p_receive, p_flush, p_close };
    }
    return &api;
}
