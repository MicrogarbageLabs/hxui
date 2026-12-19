/* ============================================================
 *  hxc_v4l2.c -- a codec pack for a board's own video decoder, through
 *  Linux's V4L2 memory-to-memory interface: the Raspberry Pi's
 *  bcm2835-codec (/dev/video10), and the other stateful decoders (Amlogic,
 *  Qualcomm Venus, Samsung MFC, i.MX). No FFmpeg inside: packets go to the
 *  device as they are (MP4's length-prefixed NAL units rewritten as Annex
 *  B, with the parameter sets in front), pictures come back from it.
 *
 *  Pictures, two ways:
 *    zero-copy   (hxc_params.gpu has HXC_GPU_DMABUF) the device's own NV12
 *                buffer, exported as a DMA-BUF and handed over (hxc_gpu);
 *                it goes back to the device when the caller releases it
 *    copied      I420 straight from the device's buffer when it can write
 *                I420 (the Pi can), else NV12 split here
 *
 *  The stateful decoder protocol (kernel docs, dev-decoder.rst): bitstream
 *  into the OUTPUT queue; the device says what it found (a source-change
 *  event), and only then is the CAPTURE queue set up at that size. A change
 *  of size mid-stream does the same again; pictures the caller still holds
 *  from before stay good (their buffers are orphaned, kept by the DMA-BUF).
 *  Times ride through the device in the buffers' timestamps, as sequence
 *  numbers looked up here, so any pts (negative, unknown) comes back intact.
 *
 *  Environment:
 *    HXC_V4L2_DEVICE=/dev/videoN    use that device, not the first that fits
 *    HXC_VERBOSE=1                  say which device, and why one won't do
 *
 *  Besides FFmpeg's codec names it takes "fwht", the kernel's test codec,
 *  which the vicodec driver decodes: tests/v4l2.c runs on any Linux PC with
 *  `modprobe vicodec`.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define _GNU_SOURCE
#include "hxc_pack.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#ifndef HXC_PACK_NAME
#define HXC_PACK_NAME "v4l2"
#endif
#ifndef V4L2_PIX_FMT_FWHT
#define V4L2_PIX_FMT_FWHT v4l2_fourcc('F', 'W', 'H', 'T')
#endif

#define NOUT     6          /* bitstream buffers */
#define EXTRA    6          /* pictures past the device's minimum: the caller's queue, the one on screen */
#define MAXCAP   32
#define RING     64         /* pts by sequence number: more than the device can hold back */
#define WAIT_MS  2000       /* the longest the device may take to give anything back */

#define FOURCC_R8   0x20203852u   /* DRM_FORMAT_R8 */
#define FOURCC_GR88 0x38385247u   /* DRM_FORMAT_GR88 */

static const struct { const char *name; uint32_t fourcc; } codecs[] = {
    { "h264", V4L2_PIX_FMT_H264 }, { "hevc", V4L2_PIX_FMT_HEVC }, { "vp8", V4L2_PIX_FMT_VP8 },
    { "vp9", V4L2_PIX_FMT_VP9 }, { "mpeg2video", V4L2_PIX_FMT_MPEG2 }, { "mpeg4", V4L2_PIX_FMT_MPEG4 },
    { "mjpeg", V4L2_PIX_FMT_MJPEG }, { "fwht", V4L2_PIX_FMT_FWHT },
};
#define NCODECS (sizeof codecs / sizeof *codecs)

typedef struct {
    void  *p[3];
    size_t len[3];
    int    efd[3];          /* exported (zero-copy), -1 until asked */
    int    queued;          /* with the device */
    int    held;            /* with the caller (zero-copy) */
} vbuf;

struct hxc_decoder {
    int       fd, mp;
    uint32_t  otype, ctype, codec;
    int       gpu, verbose;
    char      backend[48];
    /* bitstream */
    vbuf      out[NOUT];
    int       nout;
    uint8_t  *head;         /* parameter sets (Annex B), sent before the first packet and after a flush */
    size_t    nhead;
    int       send_head, nal_len;   /* nal_len: MP4's length prefix, 0 when packets are Annex B already */
    uint8_t  *tmp;
    size_t    tcap;
    int64_t   pts[RING];
    uint32_t  seq;
    /* pictures */
    vbuf      cap[MAXCAP];
    int       ncap, cap_on, cplanes, last;   /* last: copied out, back to the device on the next call */
    uint32_t  cfmt, bpl[3], ch;              /* format, bytes per line, rows (coded) */
    int       vw, vh, color;                 /* shown size, colour */
    unsigned  gen;                           /* buffers' generation: a size change starts a new one */
    int       resize, draining, ended, last_seen, broken;
    uint8_t  *conv;                          /* NV12 split to I420 */
    size_t    ccap;
    /* shared with pictures held by the caller (any thread) */
    pthread_mutex_t mx;
    int       refs, closed;
};

static void say(hxc_decoder *d, const char *fmt, const char *a) {
    if (d->verbose) { fprintf(stderr, "hxc_v4l2: "); fprintf(stderr, fmt, a); fprintf(stderr, "\n"); }
}

static int xioctl(int fd, unsigned long req, void *arg) {
    int r;
    do r = ioctl(fd, req, arg); while (r < 0 && errno == EINTR);
    return r;
}

/* ---- finding the device ------------------------------------------------- */

static int has_fmt(int fd, uint32_t type, uint32_t fourcc) {
    struct v4l2_fmtdesc f = { .type = type };
    for (f.index = 0; xioctl(fd, VIDIOC_ENUM_FMT, &f) == 0; f.index++)
        if (f.pixelformat == fourcc) return 1;
    return 0;
}

/* a memory-to-memory device that takes fourcc as its bitstream: its fd, and mp (multi-planar) */
static int try_device(const char *path, uint32_t fourcc, int *mp, char *driver, size_t dn) {
    int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    struct v4l2_capability cap;
    memset(&cap, 0, sizeof cap);
    if (xioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
        uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
        int m = (caps & V4L2_CAP_VIDEO_M2M_MPLANE) ? 1 : (caps & V4L2_CAP_VIDEO_M2M) ? 0 : -1;
        if (m >= 0 && (caps & V4L2_CAP_STREAMING) &&
            has_fmt(fd, m ? V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE : V4L2_BUF_TYPE_VIDEO_OUTPUT, fourcc)) {
            *mp = m;
            snprintf(driver, dn, "%s", (const char *)cap.driver);
            return fd;
        }
    }
    close(fd);
    return -1;
}

static int find_device(uint32_t fourcc, int *mp, char *driver, size_t dn) {
    const char *env = getenv("HXC_V4L2_DEVICE");
    if (env && *env) return try_device(env, fourcc, mp, driver, dn);
    for (int i = 0; i < 64; i++) {
        char path[32];
        snprintf(path, sizeof path, "/dev/video%d", i);
        int fd = try_device(path, fourcc, mp, driver, dn);
        if (fd >= 0) return fd;
    }
    return -1;
}

/* ---- buffers ------------------------------------------------------------ */

typedef struct { struct v4l2_buffer b; struct v4l2_plane pl[VIDEO_MAX_PLANES]; } vb;

static void vb_init(hxc_decoder *d, vb *v, uint32_t type, int index) {
    memset(v, 0, sizeof *v);
    v->b.type = type;
    v->b.memory = V4L2_MEMORY_MMAP;
    v->b.index = (uint32_t)index;
    if (d->mp) { v->b.m.planes = v->pl; v->b.length = VIDEO_MAX_PLANES; }
}

static void unmap(vbuf *b) {
    for (int k = 0; k < 3; k++) {
        if (b->p[k] && b->p[k] != MAP_FAILED) munmap(b->p[k], b->len[k]);
        if (b->efd[k] >= 0) close(b->efd[k]);
        b->p[k] = NULL;
        b->efd[k] = -1;
    }
}

/* count MMAP buffers on a queue, each mapped: how many there are, or -1 */
static int alloc_bufs(hxc_decoder *d, uint32_t type, vbuf *bufs, int count, int *planes) {
    struct v4l2_requestbuffers rb = { .count = (uint32_t)count, .type = type, .memory = V4L2_MEMORY_MMAP };
    if (xioctl(d->fd, VIDIOC_REQBUFS, &rb) < 0 || rb.count == 0) return -1;
    int n = (int)rb.count < count ? (int)rb.count : count;
    for (int i = 0; i < n; i++) {
        vbuf *b = &bufs[i];
        memset(b, 0, sizeof *b);
        b->efd[0] = b->efd[1] = b->efd[2] = -1;
        vb v;
        vb_init(d, &v, type, i);
        if (xioctl(d->fd, VIDIOC_QUERYBUF, &v.b) < 0) return -1;
        int np = d->mp ? (int)v.b.length : 1;
        if (np > 3) return -1;
        if (planes) *planes = np;
        for (int k = 0; k < np; k++) {
            size_t len = d->mp ? v.pl[k].length : v.b.length;
            off_t off = d->mp ? v.pl[k].m.mem_offset : v.b.m.offset;
            b->len[k] = len;
            b->p[k] = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, d->fd, off);
            if (b->p[k] == MAP_FAILED) { b->p[k] = NULL; return -1; }
        }
    }
    return n;
}

static void free_bufs(hxc_decoder *d, uint32_t type, vbuf *bufs, int *n) {
    for (int i = 0; i < *n; i++) unmap(&bufs[i]);
    *n = 0;
    struct v4l2_requestbuffers rb = { .count = 0, .type = type, .memory = V4L2_MEMORY_MMAP };
    xioctl(d->fd, VIDIOC_REQBUFS, &rb);       /* buffers the caller still holds are orphaned, not freed */
}

/* a picture buffer back to the device; under mx */
static void cap_queue(hxc_decoder *d, int i) {
    vbuf *b = &d->cap[i];
    if (b->queued || b->held || !d->cap_on) return;
    vb v;
    vb_init(d, &v, d->ctype, i);
    if (d->mp) {
        v.b.length = (uint32_t)d->cplanes;
        for (int k = 0; k < d->cplanes; k++) v.pl[k].length = (uint32_t)b->len[k];
    }
    if (xioctl(d->fd, VIDIOC_QBUF, &v.b) == 0) b->queued = 1;
}

/* the picture copied out on the last call goes back */
static void give_back(hxc_decoder *d) {
    if (d->last < 0) return;
    pthread_mutex_lock(&d->mx);
    d->cap[d->last].held = 0;
    cap_queue(d, d->last);
    pthread_mutex_unlock(&d->mx);
    d->last = -1;
}

static int stream(hxc_decoder *d, uint32_t type, int on) {
    int t = (int)type;
    return xioctl(d->fd, on ? VIDIOC_STREAMON : VIDIOC_STREAMOFF, &t);
}

/* ---- the picture side, once the device has seen the stream's headers ------ */

static int fmt_ok(uint32_t f, int gpu) {
    if (gpu) return f == V4L2_PIX_FMT_NV12 || f == V4L2_PIX_FMT_NV12M;
    return f == V4L2_PIX_FMT_YUV420 || f == V4L2_PIX_FMT_YUV420M || f == V4L2_PIX_FMT_NV12 || f == V4L2_PIX_FMT_NV12M;
}

/* the format the device will write: I420 to copy out, NV12 to hand over (two planes, as hxc_gpu has) */
static int pick_format(hxc_decoder *d, struct v4l2_format *f) {
    static const uint32_t gpu_sp[] = { V4L2_PIX_FMT_NV12 }, gpu_mp[] = { V4L2_PIX_FMT_NV12M, V4L2_PIX_FMT_NV12 };
    static const uint32_t cpu_sp[] = { V4L2_PIX_FMT_YUV420, V4L2_PIX_FMT_NV12 },
                          cpu_mp[] = { V4L2_PIX_FMT_YUV420M, V4L2_PIX_FMT_YUV420, V4L2_PIX_FMT_NV12M, V4L2_PIX_FMT_NV12 };
    for (int pass = 0; pass < 2; pass++) {
        int gpu = pass == 0 && d->gpu;
        if (pass == 0 && !gpu) continue;
        const uint32_t *want = gpu ? (d->mp ? gpu_mp : gpu_sp) : (d->mp ? cpu_mp : cpu_sp);
        int nw = gpu ? (d->mp ? 2 : 1) : (d->mp ? 4 : 2);
        for (int i = 0; i < nw; i++) {
            struct v4l2_format t = *f;
            if (d->mp) t.fmt.pix_mp.pixelformat = want[i]; else t.fmt.pix.pixelformat = want[i];
            if (xioctl(d->fd, VIDIOC_S_FMT, &t) < 0) continue;
            uint32_t got = d->mp ? t.fmt.pix_mp.pixelformat : t.fmt.pix.pixelformat;
            if (!fmt_ok(got, gpu)) continue;
            *f = t;
            if (pass == 1 && d->gpu) { d->gpu = 0; say(d, "%s", "the device can't write NV12: pictures are copied"); }
            return 0;
        }
    }
    return -1;
}

/* the device found the stream's size (or a new one): set the picture buffers up for it */
static int setup_capture(hxc_decoder *d) {
    struct v4l2_format f = { .type = d->ctype };
    if (xioctl(d->fd, VIDIOC_G_FMT, &f) < 0 || pick_format(d, &f) < 0) return -1;
    if (d->mp) {
        d->cfmt = f.fmt.pix_mp.pixelformat;
        d->ch = f.fmt.pix_mp.height;
        d->vw = (int)f.fmt.pix_mp.width;
        d->vh = (int)f.fmt.pix_mp.height;
        for (int k = 0; k < 3; k++) d->bpl[k] = k < f.fmt.pix_mp.num_planes ? f.fmt.pix_mp.plane_fmt[k].bytesperline : 0;
    } else {
        d->cfmt = f.fmt.pix.pixelformat;
        d->ch = f.fmt.pix.height;
        d->vw = (int)f.fmt.pix.width;
        d->vh = (int)f.fmt.pix.height;
        d->bpl[0] = f.fmt.pix.bytesperline;
        d->bpl[1] = d->bpl[2] = 0;
    }
    /* a format in one buffer (NV12, I420) has one bytes-per-line, even through the multi-planar API:
       the chroma rows follow from it */
    if (!d->bpl[1]) d->bpl[1] = d->bpl[2] = d->cfmt == V4L2_PIX_FMT_NV12 || d->cfmt == V4L2_PIX_FMT_NV12M ? d->bpl[0] : d->bpl[0] / 2;
    if ((d->cfmt == V4L2_PIX_FMT_YUV420M || d->cfmt == V4L2_PIX_FMT_NV12M) && !d->mp) return -1;
    /* what is shown: the compose rectangle (1080 of 1088 rows, say) */
    struct v4l2_selection s = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .target = V4L2_SEL_TGT_COMPOSE };
    if (xioctl(d->fd, VIDIOC_G_SELECTION, &s) == 0 && s.r.width && s.r.height) {
        d->vw = (int)s.r.width;
        d->vh = (int)s.r.height;
    } else {
        struct v4l2_crop c = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
        if (xioctl(d->fd, VIDIOC_G_CROP, &c) == 0 && c.c.width && c.c.height) { d->vw = (int)c.c.width; d->vh = (int)c.c.height; }
    }
    /* colour */
    uint32_t enc = d->mp ? f.fmt.pix_mp.ycbcr_enc : f.fmt.pix.ycbcr_enc;
    uint32_t cs = d->mp ? f.fmt.pix_mp.colorspace : f.fmt.pix.colorspace;
    uint32_t q = d->mp ? f.fmt.pix_mp.quantization : f.fmt.pix.quantization;
    int m = d->vh >= 720 ? HXC_BT709 : HXC_BT601;
    if (enc == V4L2_YCBCR_ENC_709 || (enc == V4L2_YCBCR_ENC_DEFAULT && cs == V4L2_COLORSPACE_REC709)) m = HXC_BT709;
    else if (enc == V4L2_YCBCR_ENC_601 || (enc == V4L2_YCBCR_ENC_DEFAULT && (cs == V4L2_COLORSPACE_SMPTE170M || cs == V4L2_COLORSPACE_470_SYSTEM_BG))) m = HXC_BT601;
    else if (enc == V4L2_YCBCR_ENC_BT2020 || (enc == V4L2_YCBCR_ENC_DEFAULT && cs == V4L2_COLORSPACE_BT2020)) m = HXC_BT2020;
    d->color = m | (q == V4L2_QUANTIZATION_FULL_RANGE || cs == V4L2_COLORSPACE_JPEG ? HXC_FULL_RANGE : 0);

    struct v4l2_control mc = { .id = V4L2_CID_MIN_BUFFERS_FOR_CAPTURE };
    int min = xioctl(d->fd, VIDIOC_G_CTRL, &mc) == 0 && mc.value > 0 ? mc.value : 4;
    int want = min + EXTRA < MAXCAP ? min + EXTRA : MAXCAP;
    pthread_mutex_lock(&d->mx);
    d->ncap = alloc_bufs(d, d->ctype, d->cap, want, &d->cplanes);
    if (d->ncap < 0) { d->ncap = 0; pthread_mutex_unlock(&d->mx); return -1; }
    int ok = stream(d, d->ctype, 1) == 0;
    d->cap_on = ok;
    for (int i = 0; ok && i < d->ncap; i++) cap_queue(d, i);
    pthread_mutex_unlock(&d->mx);
    if (d->verbose) {
        char m2[96];
        snprintf(m2, sizeof m2, "%dx%d, %c%c%c%c, %d pictures%s", d->vw, d->vh, d->cfmt & 255, (d->cfmt >> 8) & 255,
                 (d->cfmt >> 16) & 255, d->cfmt >> 24, d->ncap, d->gpu ? ", zero-copy" : "");
        say(d, "%s", m2);
    }
    return ok ? 0 : -1;
}

/* a new size mid-stream, once the device has given back every picture of the old one */
static int reconfigure(hxc_decoder *d) {
    pthread_mutex_lock(&d->mx);
    stream(d, d->ctype, 0);
    d->cap_on = 0;
    for (int i = 0; i < d->ncap; i++) d->cap[i].queued = 0;
    free_bufs(d, d->ctype, d->cap, &d->ncap);
    d->gen++;                                   /* pictures still held come back to nothing */
    pthread_mutex_unlock(&d->mx);
    d->resize = 0;
    d->last_seen = 0;
    return setup_capture(d);
}

static void events(hxc_decoder *d) {
    struct v4l2_event e;
    while (xioctl(d->fd, VIDIOC_DQEVENT, &e) == 0) {
        if (e.type != V4L2_EVENT_SOURCE_CHANGE || !(e.u.src_change.changes & V4L2_EVENT_SRC_CH_RESOLUTION)) continue;
        if (d->cap_on || d->ncap) d->resize = 1;        /* later: once the old pictures are out */
        else if (setup_capture(d) < 0) {               /* the first: at once */
            d->broken = 1;
            say(d, "%s", "can't set up the picture buffers: no NV12 or I420, or out of memory");
        }
    }
}

/* ---- bitstream ---------------------------------------------------------- */

static int put(uint8_t **buf, size_t *n, size_t *cap, const void *src, size_t len) {
    if (*n + len > *cap) {
        size_t c = (*n + len) * 2;
        uint8_t *b = realloc(*buf, c);
        if (!b) return -1;
        *buf = b;
        *cap = c;
    }
    memcpy(*buf + *n, src, len);
    *n += len;
    return 0;
}

/* MP4's codec setup (avcC, hvcC) as Annex B parameter sets, and the size of its NAL length prefix */
static int parse_extra(hxc_decoder *d, const uint8_t *x, size_t n) {
    static const uint8_t sc[4] = { 0, 0, 0, 1 };
    size_t cap = 0;
    int h264 = d->codec == V4L2_PIX_FMT_H264, hevc = d->codec == V4L2_PIX_FMT_HEVC;
    if ((h264 || hevc) && n >= 7 && x[0] == 1) {
        size_t i;
        if (h264) {
            d->nal_len = (x[4] & 3) + 1;
            i = 5;
            for (int set = 0; set < 2; set++) {           /* SPS, then PPS */
                if (i >= n) return -1;
                int count = set == 0 ? x[i] & 31 : x[i];
                i++;
                for (int k = 0; k < count; k++) {
                    if (i + 2 > n) return -1;
                    size_t len = (size_t)x[i] << 8 | x[i + 1];
                    i += 2;
                    if (i + len > n || put(&d->head, &d->nhead, &cap, sc, 4) || put(&d->head, &d->nhead, &cap, x + i, len)) return -1;
                    i += len;
                }
            }
        } else {
            if (n < 23) return -1;
            d->nal_len = (x[21] & 3) + 1;
            int arrays = x[22];
            i = 23;
            for (int a = 0; a < arrays; a++) {
                if (i + 3 > n) return -1;
                int count = x[i + 1] << 8 | x[i + 2];
                i += 3;
                for (int k = 0; k < count; k++) {
                    if (i + 2 > n) return -1;
                    size_t len = (size_t)x[i] << 8 | x[i + 1];
                    i += 2;
                    if (i + len > n || put(&d->head, &d->nhead, &cap, sc, 4) || put(&d->head, &d->nhead, &cap, x + i, len)) return -1;
                    i += len;
                }
            }
        }
        return 0;
    }
    /* anything else (Annex B setup, MPEG-2 and MPEG-4 sequence headers) goes in front as it is */
    d->nal_len = 0;
    return n ? put(&d->head, &d->nhead, &cap, x, n) : 0;
}

/* the packet as the device takes it, into d->tmp: its size, or -1 */
static long payload(hxc_decoder *d, const uint8_t *p, size_t n) {
    static const uint8_t sc[4] = { 0, 0, 0, 1 };
    size_t len = 0;
    if (d->send_head && d->nhead && put(&d->tmp, &len, &d->tcap, d->head, d->nhead)) return -1;
    if (!d->nal_len) return put(&d->tmp, &len, &d->tcap, p, n) ? -1 : (long)len;
    for (size_t i = 0; i < n;) {
        if (i + (size_t)d->nal_len > n) return -1;
        size_t nal = 0;
        for (int k = 0; k < d->nal_len; k++) nal = nal << 8 | p[i + k];
        i += (size_t)d->nal_len;
        if (nal > n - i) return -1;
        if (put(&d->tmp, &len, &d->tcap, sc, 4) || put(&d->tmp, &len, &d->tcap, p + i, nal)) return -1;
        i += nal;
    }
    return (long)len;
}

/* bitstream buffers the device is done with */
static void reclaim(hxc_decoder *d) {
    vb v;
    for (;;) {
        vb_init(d, &v, d->otype, 0);
        if (xioctl(d->fd, VIDIOC_DQBUF, &v.b) < 0) break;
        if (v.b.index < (uint32_t)d->nout) d->out[v.b.index].queued = 0;
    }
}

static int free_out(hxc_decoder *d) {
    for (int i = 0; i < d->nout; i++)
        if (!d->out[i].queued) return i;
    return -1;
}

static int wait_dev(hxc_decoder *d, short what, int ms) {
    struct pollfd p = { .fd = d->fd, .events = what | POLLPRI };
    int n = poll(&p, 1, ms);
    if (n > 0 && (p.revents & POLLERR)) {       /* a queue isn't streaming yet: nothing to wait on but time */
        struct timespec t = { 0, 1000000 };
        nanosleep(&t, NULL);
    }
    return n;
}

static int64_t ms_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ---- the pack ----------------------------------------------------------- */

static void destroy(hxc_decoder *d) {
    pthread_mutex_destroy(&d->mx);
    free(d->head);
    free(d->tmp);
    free(d->conv);
    free(d);
}

static void p_close(hxc_decoder *d) {
    if (!d) return;
    pthread_mutex_lock(&d->mx);
    if (d->fd >= 0) {
        stream(d, d->otype, 0);
        stream(d, d->ctype, 0);
        d->cap_on = 0;
        free_bufs(d, d->otype, d->out, &d->nout);
        free_bufs(d, d->ctype, d->cap, &d->ncap);
        close(d->fd);                   /* pictures the caller holds keep their memory through their DMA-BUFs */
        d->fd = -1;
    }
    d->closed = 1;
    int last = --d->refs == 0;
    pthread_mutex_unlock(&d->mx);
    if (last) destroy(d);
}

static hxc_decoder *p_open(const hxc_params *p, char *err, size_t es) {
    uint32_t fourcc = 0;
    for (size_t i = 0; i < NCODECS; i++)
        if (!strcmp(codecs[i].name, p->codec)) fourcc = codecs[i].fourcc;
    if (!fourcc || p->kind != HXC_VIDEO) { snprintf(err, es, "%s: not in pack %s", p->codec, HXC_PACK_NAME); return NULL; }
    hxc_decoder *d = calloc(1, sizeof *d);
    if (!d) { snprintf(err, es, "out of memory"); return NULL; }
    pthread_mutex_init(&d->mx, NULL);
    d->refs = 1;
    d->last = -1;
    d->codec = fourcc;
    d->gpu = p->gpu & HXC_GPU_DMABUF;
    const char *v = getenv("HXC_VERBOSE");
    d->verbose = v && *v && strcmp(v, "0");
    char driver[32];
    d->fd = find_device(fourcc, &d->mp, driver, sizeof driver);
    if (d->fd < 0) { snprintf(err, es, "%s: no V4L2 decoder takes it", p->codec); goto fail; }
    snprintf(d->backend, sizeof d->backend, "v4l2 %s", driver);
    say(d, "decoding with %s", driver);
    d->otype = d->mp ? V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE : V4L2_BUF_TYPE_VIDEO_OUTPUT;
    d->ctype = d->mp ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (parse_extra(d, p->extra, p->extra_size) < 0) { snprintf(err, es, "%s: codec setup it can't read", p->codec); goto fail; }
    d->send_head = 1;

    /* the bitstream side: big enough for a large key frame */
    uint32_t size = (uint32_t)(p->width > 0 && p->height > 0 ? (size_t)p->width * p->height : 0);
    if (size < (2u << 20)) size = 2u << 20;
    struct v4l2_format f = { .type = d->otype };
    if (d->mp) {
        f.fmt.pix_mp.pixelformat = fourcc;
        f.fmt.pix_mp.width = (uint32_t)p->width;
        f.fmt.pix_mp.height = (uint32_t)p->height;
        f.fmt.pix_mp.num_planes = 1;
        f.fmt.pix_mp.plane_fmt[0].sizeimage = size;
    } else {
        f.fmt.pix.pixelformat = fourcc;
        f.fmt.pix.width = (uint32_t)p->width;
        f.fmt.pix.height = (uint32_t)p->height;
        f.fmt.pix.sizeimage = size;
    }
    if (xioctl(d->fd, VIDIOC_S_FMT, &f) < 0) { snprintf(err, es, "%s: the device won't take it (%s)", p->codec, strerror(errno)); goto fail; }
    struct v4l2_event_subscription sub = { .type = V4L2_EVENT_SOURCE_CHANGE };
    if (xioctl(d->fd, VIDIOC_SUBSCRIBE_EVENT, &sub) < 0) { snprintf(err, es, "%s: the device doesn't say when it has the stream's size", p->codec); goto fail; }
    d->nout = alloc_bufs(d, d->otype, d->out, NOUT, NULL);
    if (d->nout <= 0) { d->nout = 0; snprintf(err, es, "%s: no bitstream buffers (%s)", p->codec, strerror(errno)); goto fail; }
    if (stream(d, d->otype, 1) < 0) { snprintf(err, es, "%s: won't start (%s)", p->codec, strerror(errno)); goto fail; }
    return d;
fail:
    p_close(d);
    return NULL;
}

static int p_send(hxc_decoder *d, const hxc_packet *p) {
    give_back(d);
    if (d->broken) return HXC_ERROR;
    reclaim(d);
    if (!p) {                                   /* the end: the device gives back what it holds, then a last picture */
        if (d->draining) return 0;
        d->draining = 1;
        struct v4l2_decoder_cmd c = { .cmd = V4L2_DEC_CMD_STOP };
        if (xioctl(d->fd, VIDIOC_DECODER_CMD, &c) == 0) return 0;
        int i = free_out(d);                    /* older drivers: an empty buffer says it */
        if (i >= 0) {
            vb v;
            vb_init(d, &v, d->otype, i);
            if (d->mp) { v.b.length = 1; v.pl[0].bytesused = 0; } else v.b.bytesused = 0;
            if (xioctl(d->fd, VIDIOC_QBUF, &v.b) == 0) d->out[i].queued = 1;
        }
        return 0;
    }
    long n = payload(d, p->data, p->size);
    if (n < 0) return 0;                        /* a broken packet: skipped, the decoder carries on */
    int i;
    for (int64_t until = ms_now() + WAIT_MS; (i = free_out(d)) < 0;) {
        if (ms_now() >= until) return HXC_ERROR;
        wait_dev(d, POLLOUT, 50);
        reclaim(d);
    }
    if ((size_t)n > d->out[i].len[0]) return 0;   /* larger than the device's buffers: dropped */
    memcpy(d->out[i].p[0], d->tmp, (size_t)n);
    uint32_t s = d->seq++;
    d->pts[s % RING] = p->pts;
    vb v;
    vb_init(d, &v, d->otype, i);
    v.b.timestamp.tv_sec = s / 1000000;
    v.b.timestamp.tv_usec = s % 1000000;
    if (p->keyframe) v.b.flags |= V4L2_BUF_FLAG_KEYFRAME;
    if (d->mp) { v.b.length = 1; v.pl[0].bytesused = (uint32_t)n; v.pl[0].length = (uint32_t)d->out[i].len[0]; }
    else v.b.bytesused = (uint32_t)n;
    if (xioctl(d->fd, VIDIOC_QBUF, &v.b) < 0) return HXC_ERROR;
    d->out[i].queued = 1;
    d->send_head = 0;
    return 0;
}

/* ---- pictures out --------------------------------------------------------- */

typedef struct { hxc_gpu g; hxc_decoder *d; unsigned gen; int index; } v_gpu;

static void v_release(hxc_gpu *g) {
    v_gpu *v = (v_gpu *)g;
    hxc_decoder *d = v->d;
    for (int k = 0; k < g->nplanes; k++) close(g->plane[k].fd);
    pthread_mutex_lock(&d->mx);
    if (!d->closed && v->gen == d->gen && v->index < d->ncap) {
        d->cap[v->index].held = 0;
        cap_queue(d, v->index);
    }
    int last = --d->refs == 0;
    pthread_mutex_unlock(&d->mx);
    if (last) destroy(d);
    free(v);
}

static int export_plane(hxc_decoder *d, int i, int k) {
    vbuf *b = &d->cap[i];
    if (b->efd[k] < 0) {
        struct v4l2_exportbuffer e = { .type = d->ctype, .index = (uint32_t)i, .plane = (uint32_t)k, .flags = O_RDONLY | O_CLOEXEC };
        if (xioctl(d->fd, VIDIOC_EXPBUF, &e) < 0) return -1;
        b->efd[k] = e.fd;
    }
    return fcntl(b->efd[k], F_DUPFD_CLOEXEC, 0);   /* one of its own for each picture, closed by release */
}

/* buffer i as a picture left where it is: NV12, Y then UV, in one buffer or two */
static hxc_gpu *hand_over(hxc_decoder *d, int i) {
    v_gpu *v = calloc(1, sizeof *v);
    if (!v) return NULL;
    int two = d->cfmt == V4L2_PIX_FMT_NV12M;
    int f0 = export_plane(d, i, 0), f1 = f0 >= 0 ? export_plane(d, i, two ? 1 : 0) : -1;
    if (f1 < 0) { if (f0 >= 0) close(f0); free(v); return NULL; }
    v->g.type = HXC_GPU_DMABUF;
    v->g.width = d->vw;
    v->g.height = d->vh;
    v->g.color = d->color;
    v->g.nplanes = 2;
    v->g.plane[0].fd = f0;
    v->g.plane[0].fourcc = FOURCC_R8;
    v->g.plane[0].pitch = d->bpl[0];
    v->g.plane[1].fd = f1;
    v->g.plane[1].fourcc = FOURCC_GR88;
    v->g.plane[1].offset = two ? 0 : d->bpl[0] * d->ch;
    v->g.plane[1].pitch = two ? d->bpl[1] : d->bpl[0];
    v->g.release = v_release;
    v->d = d;
    v->index = i;
    pthread_mutex_lock(&d->mx);
    v->gen = d->gen;
    d->cap[i].held = 1;
    d->refs++;
    pthread_mutex_unlock(&d->mx);
    return &v->g;
}

/* buffer i as I420 planes, valid until the next call */
static int copy_out(hxc_decoder *d, int i, hxc_frame *o) {
    vbuf *b = &d->cap[i];
    uint8_t *y = b->p[0];
    o->planes[0] = y;
    o->strides[0] = (int)d->bpl[0];
    if (d->cfmt == V4L2_PIX_FMT_YUV420 || d->cfmt == V4L2_PIX_FMT_YUV420M) {
        int three = d->cfmt == V4L2_PIX_FMT_YUV420M;
        uint8_t *u = three ? b->p[1] : y + (size_t)d->bpl[0] * d->ch;
        uint8_t *v = three ? b->p[2] : u + (size_t)d->bpl[1] * ((d->ch + 1) / 2);
        o->planes[1] = u; o->strides[1] = (int)d->bpl[1];
        o->planes[2] = v; o->strides[2] = (int)d->bpl[2];
    } else {                                    /* NV12: U and V apart */
        const uint8_t *uv = d->cfmt == V4L2_PIX_FMT_NV12M ? b->p[1] : y + (size_t)d->bpl[0] * d->ch;
        uint32_t uvs = d->cfmt == V4L2_PIX_FMT_NV12M ? d->bpl[1] : d->bpl[0];
        int cw = (d->vw + 1) / 2, ch = (d->vh + 1) / 2;
        if ((size_t)cw * ch * 2 > d->ccap) {
            free(d->conv);
            d->ccap = (size_t)cw * ch * 2;
            if (!(d->conv = malloc(d->ccap))) { d->ccap = 0; return HXC_ERROR; }
        }
        uint8_t *u = d->conv, *v = u + (size_t)cw * ch;
        for (int r = 0; r < ch; r++) {
            const uint8_t *s = uv + (size_t)r * uvs;
            for (int x = 0; x < cw; x++) { u[r * cw + x] = s[2 * x]; v[r * cw + x] = s[2 * x + 1]; }
        }
        o->planes[1] = u; o->strides[1] = cw;
        o->planes[2] = v; o->strides[2] = cw;
    }
    pthread_mutex_lock(&d->mx);
    b->held = 1;
    pthread_mutex_unlock(&d->mx);
    d->last = i;
    return HXC_FRAME;
}

#define LAST 2          /* from dequeue: the device has given back all it held (not an HXC_* value) */

/* one finished picture from the device, if there is one: HXC_FRAME, HXC_AGAIN, or LAST */
static int dequeue(hxc_decoder *d, hxc_frame *o) {
    if (!d->cap_on) return HXC_AGAIN;
    vb v;
    vb_init(d, &v, d->ctype, 0);
    if (xioctl(d->fd, VIDIOC_DQBUF, &v.b) < 0) return errno == EPIPE ? LAST : HXC_AGAIN;
    int i = (int)v.b.index;
    if (i >= d->ncap) return HXC_AGAIN;
    pthread_mutex_lock(&d->mx);
    d->cap[i].queued = 0;
    pthread_mutex_unlock(&d->mx);
    uint32_t used = d->mp ? v.pl[0].bytesused : v.b.bytesused;
    int last = (v.b.flags & V4L2_BUF_FLAG_LAST) != 0;
    if (!used || (v.b.flags & V4L2_BUF_FLAG_ERROR)) {
        pthread_mutex_lock(&d->mx);
        cap_queue(d, i);
        pthread_mutex_unlock(&d->mx);
        return last ? LAST : HXC_AGAIN;
    }
    if (last) d->last_seen = 1;                 /* a picture, and the last: the end is said on the next call */
    memset(o, 0, sizeof *o);
    uint32_t s = (uint32_t)(v.b.timestamp.tv_sec * 1000000 + v.b.timestamp.tv_usec);
    o->pts = d->seq - s <= RING ? d->pts[s % RING] : HXC_NOPTS;
    o->width = d->vw;
    o->height = d->vh;
    o->color = d->color;
    if (d->gpu) {
        if ((o->gpu = hand_over(d, i))) return HXC_FRAME;
        d->gpu = 0;                             /* it won't export: copies from now on */
        say(d, "%s", "the device won't export its pictures: they are copied");
    }
    return copy_out(d, i, o);
}

static int p_receive(hxc_decoder *d, hxc_frame *o) {
    give_back(d);
    if (d->broken) return HXC_ERROR;
    if (d->ended) return HXC_END;
    int64_t until = ms_now() + WAIT_MS;
    for (;;) {
        events(d);
        if (d->broken) return HXC_ERROR;
        int r = d->last_seen ? LAST : dequeue(d, o);
        if (r == HXC_FRAME || r == HXC_ERROR) return r;
        if (r == LAST) {
            d->last_seen = 0;
            if (d->resize) { if (reconfigure(d) < 0) { d->broken = 1; return HXC_ERROR; } continue; }
            if (d->draining) { d->ended = 1; return HXC_END; }
            continue;
        }
        reclaim(d);
        if (!d->draining && !d->resize && free_out(d) >= 0) return HXC_AGAIN;   /* room for more packets */
        if (ms_now() >= until) {
            if (d->draining) { d->ended = 1; return HXC_END; }   /* a device that never says it's done */
            return HXC_AGAIN;
        }
        wait_dev(d, POLLIN | POLLOUT, 50);
    }
}

static void p_flush(hxc_decoder *d) {
    give_back(d);
    pthread_mutex_lock(&d->mx);
    stream(d, d->otype, 0);
    for (int i = 0; i < d->nout; i++) d->out[i].queued = 0;
    stream(d, d->otype, 1);
    if (d->cap_on) {                            /* pictures from before the seek are dropped */
        stream(d, d->ctype, 0);
        for (int i = 0; i < d->ncap; i++) d->cap[i].queued = 0;
        d->cap_on = stream(d, d->ctype, 1) == 0;
        for (int i = 0; i < d->ncap; i++) cap_queue(d, i);
    }
    pthread_mutex_unlock(&d->mx);
    struct v4l2_decoder_cmd c = { .cmd = V4L2_DEC_CMD_START };
    xioctl(d->fd, VIDIOC_DECODER_CMD, &c);      /* out of the stopped state, if drained */
    d->draining = d->ended = d->last_seen = 0;
    d->send_head = 1;
}

static const char *p_backend(hxc_decoder *d) { return d->backend; }

__attribute__((visibility("default"))) const hxc_pack_api *hxc_pack(void) {
    static const char *names[NCODECS + 1];
    static hxc_pack_api api;
    if (!api.abi) {
        for (size_t i = 0; i < NCODECS; i++) names[i] = codecs[i].name;
        api = (hxc_pack_api){ HXC_ABI, HXC_PACK_NAME, names, p_open, p_send, p_receive, p_flush, p_close, p_backend };
    }
    return &api;
}
