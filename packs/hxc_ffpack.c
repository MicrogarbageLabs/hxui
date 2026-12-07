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
 *  Hardware: when the pack is built with hwaccels (the hw pack), a video
 *  decoder opens the first GPU decoder that works -- D3D11VA, VAAPI, then
 *  CUDA (NVDEC) -- and copies each picture back (NV12, or P010 for 10-bit)
 *  to convert as above. A stream the GPU can't take (a profile it lacks)
 *  falls back to FFmpeg's software decoder in this same pack, which
 *  FFmpeg's hwaccels are built on anyway. HXC_HW=0 in the environment
 *  keeps to software; HXC_VERBOSE=1 lets FFmpeg say what it's doing.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxc_pack.h"

#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/hwcontext.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/pixdesc.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if HXC_VAAPI           /* the Linux hw pack: VAAPI pictures handed over as DMA-BUFs */
#include <libavutil/hwcontext_vaapi.h>
#include <unistd.h>
#include <va/va.h>
#include <va/va_drmcommon.h>
#endif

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
    /* hardware */
    AVBufferRef    *dev;
    enum AVPixelFormat hwfmt;   /* the GPU's pictures; AV_PIX_FMT_NONE in software */
    const char     *hwname;
    int             on_hw;      /* what get_format last chose */
    int             hw_only;    /* a decoder with no software path (FFmpeg's AV1) */
    int             no_way;     /* ... and the GPU turned this stream down */
    AVFrame        *sw;         /* a picture copied back */
    int             gpu;        /* HXC_GPU_* the caller takes; cleared if handing over fails */
};

static int grow(hxc_decoder *d, size_t n) {
    if (n <= d->cap) return 0;
    av_free(d->buf);
    d->buf = av_malloc(n);
    d->cap = d->buf ? n : 0;
    return d->buf ? 0 : -1;
}

/* FFmpeg offers the formats it can decode this stream to: the GPU's if the
 * hwaccel can take it, and the software ones. */
static enum AVPixelFormat get_format(AVCodecContext *c, const enum AVPixelFormat *fmts) {
    hxc_decoder *d = c->opaque;
    for (const enum AVPixelFormat *f = fmts; *f != AV_PIX_FMT_NONE; f++)
        if (*f == d->hwfmt) { d->on_hw = 1; return *f; }
    for (const enum AVPixelFormat *f = fmts; *f != AV_PIX_FMT_NONE; f++) {
        const AVPixFmtDescriptor *pd = av_pix_fmt_desc_get(*f);
        if (pd && !(pd->flags & AV_PIX_FMT_FLAG_HWACCEL)) {
            d->on_hw = 0;
            if (d->hw_only) break;               /* software would only fail, noisily */
            return *f;
        }
    }
    d->no_way = 1;
    return AV_PIX_FMT_NONE;
}

/* the first GPU decoder this build has and this machine opens, for codec */
static void open_hw(hxc_decoder *d, const AVCodec *codec) {
    static const enum AVHWDeviceType order[] = { AV_HWDEVICE_TYPE_D3D11VA, AV_HWDEVICE_TYPE_VAAPI, AV_HWDEVICE_TYPE_CUDA };
    const char *env = getenv("HXC_HW");
    d->hwfmt = AV_PIX_FMT_NONE;
    if (env && !strcmp(env, "0")) return;
    for (size_t k = 0; k < sizeof order / sizeof *order; k++) {
        const AVCodecHWConfig *cfg = NULL;
        for (int i = 0; (cfg = avcodec_get_hw_config(codec, i)); i++)
            if (cfg->device_type == order[k] && (cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) break;
        if (!cfg || av_hwdevice_ctx_create(&d->dev, order[k], NULL, NULL, 0) < 0) continue;
        d->hwfmt = cfg->pix_fmt;
        d->hwname = av_hwdevice_get_type_name(order[k]);
        d->c->hw_device_ctx = av_buffer_ref(d->dev);
        d->c->get_format = get_format;
        d->c->opaque = d;
        d->c->thread_count = 1;                 /* the GPU does the work; threads only add delay */
        d->on_hw = 1;
        return;
    }
}

static void p_close(hxc_decoder *d);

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
        if (!(d->sw = av_frame_alloc())) { snprintf(err, es, "out of memory"); goto fail; }
        d->gpu = p->gpu;
        if (d->gpu) c->extra_hw_frames = 8;     /* the caller holds a few pictures (queued, on screen) */
        d->hw_only = codec->id == AV_CODEC_ID_AV1 && !strcmp(codec->name, "av1");
        open_hw(d, codec);
        if (d->hwfmt == AV_PIX_FMT_NONE && d->hw_only) {
            snprintf(err, es, "%s: FFmpeg's own AV1 decoder needs a GPU decoder, and none opened", p->codec);
            goto fail;                          /* so the next pack listed (dav1d, one day) gets a go */
        }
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
    p_close(d);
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
    d->pkt->pts = p->pts == HXC_NOPTS ? AV_NOPTS_VALUE : p->pts;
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
    if (d->no_way) return HXC_ERROR;                     /* a GPU-only decoder the GPU won't run */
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

/* one 8-bit plane at w x h from a component of a source picture sw x sh:
 * (1 << sx) samples across and (1 << sy) down averaged into each (which puts
 * 4:2:2 and 4:4:4 chroma where 4:2:0's sits, between rows), depth bits deep
 * (held high in 16 bits when shift > 0, as P010 does), every `step` bytes
 * (2 or 4 for the U and V interleaved in NV12 and P010) */
static void plane(uint8_t *dst, int ds, const uint8_t *src, int ss, const AVComponentDescriptor *cd,
                  int sw, int sh, int w, int h, int sx, int sy) {
    int deep = cd->depth > 8, step = cd->step, sh8 = cd->shift;
    int shift = cd->depth - 8 + sx + sy, half = shift ? 1 << (shift - 1) : 0;
    src += cd->offset;
    for (int y = 0; y < h; y++) {
        int y0 = y << sy, y1 = sy && y0 + 1 < sh ? y0 + 1 : y0;
        const uint8_t *a = src + (size_t)y0 * ss, *b = src + (size_t)y1 * ss;
        uint8_t *o = dst + (size_t)y * ds;
        if (!deep && step == 1 && !sx && !sy) { memcpy(o, a, w); continue; }
        for (int x = 0; x < w; x++) {
            int x0 = (x << sx) * step, x1 = (sx && (x << sx) + 1 < sw ? (x << sx) + 1 : x << sx) * step;
#define S(p) (deep ? AV_RL16(p) >> sh8 : *(p))
            int v = S(a + x0);
            if (sx) v += S(a + x1);
            if (sy) { v += S(b + x0); if (sx) v += S(b + x1); }
#undef S
            v = (v + half) >> shift;
            o[x] = (uint8_t)(v > 255 ? 255 : v);
        }
    }
}

static int picture(hxc_decoder *d, AVFrame *f, hxc_frame *o) {
    const AVPixFmtDescriptor *pd = av_pix_fmt_desc_get(f->format);
    if (!pd || (pd->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_PAL)) || pd->nb_components < 1 ||
        pd->comp[0].depth > 16 || (pd->comp[0].depth > 8 && (pd->flags & AV_PIX_FMT_FLAG_BE)))   /* little-endian hosts */
        return HXC_ERROR;
    int w = f->width, h = f->height, cw = (w + 1) / 2, ch = (h + 1) / 2;
    int gray = pd->nb_components < 3;
    o->width = w;
    o->height = h;
    o->color = color_of(f);
    if (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P) {   /* I420 already */
        for (int i = 0; i < 3; i++) { o->planes[i] = f->data[i]; o->strides[i] = f->linesize[i]; }
        return HXC_FRAME;
    }
    if (f->format == AV_PIX_FMT_NV12 || f->format == AV_PIX_FMT_P010) {   /* what GPUs hand back: U and V interleaved */
        int deep = f->format == AV_PIX_FMT_P010;
        size_t yn = deep ? (size_t)w * h : 0;
        if (grow(d, yn + 2 * (size_t)cw * ch) < 0) return HXC_ERROR;
        uint8_t *u = d->buf + yn, *v = u + (size_t)cw * ch;
        if (!deep) {
            o->planes[0] = f->data[0]; o->strides[0] = f->linesize[0];
            for (int y = 0; y < ch; y++) {
                const uint8_t *s = f->data[1] + (size_t)y * f->linesize[1];
                uint8_t *uo = u + (size_t)y * cw, *vo = v + (size_t)y * cw;
                for (int x = 0; x < cw; x++) { uo[x] = s[2 * x]; vo[x] = s[2 * x + 1]; }
            }
        } else {                                   /* 10 bits held high in 16: rounded to 8, as the software path does */
#define R8(x) (uint8_t)((x) >= 0xFF80 ? 255 : ((x) + 128) >> 8)
            for (int y = 0; y < h; y++) {
                const uint16_t *s = (const uint16_t *)(f->data[0] + (size_t)y * f->linesize[0]);
                uint8_t *yo = d->buf + (size_t)y * w;
                for (int x = 0; x < w; x++) yo[x] = R8(s[x]);
            }
            for (int y = 0; y < ch; y++) {
                const uint16_t *s = (const uint16_t *)(f->data[1] + (size_t)y * f->linesize[1]);
                uint8_t *uo = u + (size_t)y * cw, *vo = v + (size_t)y * cw;
                for (int x = 0; x < cw; x++) { uo[x] = R8(s[2 * x]); vo[x] = R8(s[2 * x + 1]); }
            }
#undef R8
            o->planes[0] = d->buf; o->strides[0] = w;
        }
        o->planes[1] = u; o->strides[1] = cw;
        o->planes[2] = v; o->strides[2] = cw;
        return HXC_FRAME;
    }
    /* Y as it is if it's plain 8-bit, else to 8 bits; chroma to half size each way */
    const AVComponentDescriptor *cy = &pd->comp[0];
    int y_as_is = cy->depth == 8 && cy->step == 1 && !cy->offset && !cy->shift;
    size_t yn = y_as_is ? 0 : (size_t)w * h;
    if (grow(d, yn + 2 * (size_t)cw * ch) < 0) return HXC_ERROR;
    uint8_t *u = d->buf + yn, *v = u + (size_t)cw * ch;
    if (y_as_is) { o->planes[0] = f->data[cy->plane]; o->strides[0] = f->linesize[cy->plane]; }
    else { plane(d->buf, w, f->data[cy->plane], f->linesize[cy->plane], cy, w, h, w, h, 0, 0); o->planes[0] = d->buf; o->strides[0] = w; }
    if (gray) {
        memset(u, 128, 2 * (size_t)cw * ch);
    } else {
        int sx = 1 - pd->log2_chroma_w, sy = 1 - pd->log2_chroma_h;   /* 4:4:4 -> 1,1; 4:2:2 -> 0,1 */
        if (sx < 0 || sy < 0) return HXC_ERROR;                       /* 4:1:1 and the like: not here */
        int sw = AV_CEIL_RSHIFT(w, pd->log2_chroma_w), sh = AV_CEIL_RSHIFT(h, pd->log2_chroma_h);
        const AVComponentDescriptor *cu = &pd->comp[1], *cv = &pd->comp[2];
        plane(u, cw, f->data[cu->plane], f->linesize[cu->plane], cu, sw, sh, cw, ch, sx, sy);
        plane(v, cw, f->data[cv->plane], f->linesize[cv->plane], cv, sw, sh, cw, ch, sx, sy);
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

#if HXC_VAAPI
/* a VAAPI picture as DMA-BUFs: the fds, and a reference to the frame so the
   decoder leaves its surface alone until release */
typedef struct { hxc_gpu g; AVFrame *f; int fds[4], nfds; } va_gpu;

static void va_release(hxc_gpu *g) {
    va_gpu *v = (va_gpu *)g;
    for (int i = 0; i < v->nfds; i++) close(v->fds[i]);
    av_frame_free(&v->f);
    av_free(v);
}

static hxc_gpu *va_export(hxc_decoder *d, AVFrame *f) {
    AVVAAPIDeviceContext *hw = ((AVHWDeviceContext *)d->dev->data)->hwctx;
    VASurfaceID id = (VASurfaceID)(uintptr_t)f->data[3];
    VADRMPRIMESurfaceDescriptor desc;
    if (vaExportSurfaceHandle(hw->display, id, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
                              VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS, &desc) != VA_STATUS_SUCCESS)
        return NULL;
    va_gpu *v = av_mallocz(sizeof *v);
    if (!v) { for (uint32_t i = 0; i < desc.num_objects; i++) close(desc.objects[i].fd); return NULL; }
    for (uint32_t i = 0; i < desc.num_objects && i < 4; i++) v->fds[v->nfds++] = desc.objects[i].fd;
    int ok = desc.num_layers == 2 && desc.num_objects <= 4 && vaSyncSurface(hw->display, id) == VA_STATUS_SUCCESS &&
             (v->f = av_frame_clone(f)) != NULL;
    for (int l = 0; ok && l < 2; l++) {
        uint32_t o = desc.layers[l].object_index[0];
        ok = desc.layers[l].num_planes == 1 && o < desc.num_objects;
        if (ok) {
            v->g.plane[l].fd = desc.objects[o].fd;
            v->g.plane[l].fourcc = desc.layers[l].drm_format;
            v->g.plane[l].offset = desc.layers[l].offset[0];
            v->g.plane[l].pitch = desc.layers[l].pitch[0];
            v->g.plane[l].modifier = desc.objects[o].drm_format_modifier;
        }
    }
    if (!ok) { va_release(&v->g); return NULL; }
    v->g.type = HXC_GPU_DMABUF;
    v->g.width = f->width;
    v->g.height = f->height;
    v->g.color = color_of(f);
    v->g.nplanes = 2;
    v->g.release = va_release;
    return &v->g;
}
#endif

/* a frame we can't convert is an HXC_ERROR; the next receive goes on past it */
static int p_receive(hxc_decoder *d, hxc_frame *o) {
    int e = avcodec_receive_frame(d->c, d->f);
    if (e == AVERROR(EAGAIN)) return HXC_AGAIN;
    if (e == AVERROR_EOF) return HXC_END;
    if (e < 0) return HXC_ERROR;
    memset(o, 0, sizeof *o);
    int64_t t = d->f->best_effort_timestamp;
    o->pts = t == AV_NOPTS_VALUE ? HXC_NOPTS : t;
    if (d->kind != HXC_VIDEO) return sound(d, o);
    AVFrame *pic = d->f;
#if HXC_VAAPI
    if ((d->gpu & HXC_GPU_DMABUF) && pic->format == AV_PIX_FMT_VAAPI) {   /* on the GPU: hand it over as it is */
        if ((o->gpu = va_export(d, pic))) {
            o->width = pic->width;
            o->height = pic->height;
            o->color = o->gpu->color;
            return HXC_FRAME;
        }
        d->gpu = 0;                             /* it won't export: copies from now on */
    }
#endif
    if (d->hwfmt != AV_PIX_FMT_NONE && pic->format == d->hwfmt) {     /* on the GPU: copy it back */
        av_frame_unref(d->sw);
        /* map it and convert from there: a transfer would copy it once more first */
        if (av_hwframe_map(d->sw, pic, AV_HWFRAME_MAP_READ) < 0 && av_hwframe_transfer_data(d->sw, pic, 0) < 0)
            return HXC_ERROR;
        av_frame_copy_props(d->sw, pic);
        pic = d->sw;
    }
    return picture(d, pic, o);
}

static void p_flush(hxc_decoder *d) { avcodec_flush_buffers(d->c); }

static void p_close(hxc_decoder *d) {
    if (!d) return;
    avcodec_free_context(&d->c);
    av_packet_free(&d->pkt);
    av_frame_free(&d->f);
    av_frame_free(&d->sw);
    av_buffer_unref(&d->dev);
    av_free(d->buf);
    av_free(d);
}

static const char *p_backend(hxc_decoder *d) { return d->hwname && d->on_hw ? d->hwname : "software"; }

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
        const char *v = getenv("HXC_VERBOSE");
        av_log_set_level(v && *v && strcmp(v, "0") ? AV_LOG_VERBOSE : AV_LOG_FATAL);   /* the GPU probing is noisy */
        api = (hxc_pack_api){ HXC_ABI, HXC_PACK_NAME, names, p_open, p_send, p_receive, p_flush, p_close, p_backend };
    }
    return &api;
}
