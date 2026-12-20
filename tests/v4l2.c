/* ============================================================
 *  v4l2.c -- the V4L2 pack (packs/hxc_v4l2.c) on a PC, without a Pi: the
 *  kernel's vicodec driver is a stateful encoder and decoder for its test
 *  codec, FWHT, behaving as the Pi's decoder does. Pictures are made here,
 *  encoded by vicodec's encoder, and decoded through the pack, both copied
 *  out and handed over as DMA-BUFs, and checked against what went in:
 *  every picture, its time, a drain to the end, a seek (flush), a change of
 *  size mid-stream with pictures held across it, closing while the caller
 *  still holds pictures, and no file descriptor left open.
 *
 *  Needs: sudo modprobe vicodec (without it every test passes with a note).
 *  The pack comes from HXU_TEST_PACKS or, without it, the directory the
 *  Makefile built it in (TEST_PACKS).
 *
 *  Built with -DWITH_HXUI (and hxui's core and X11 platform), it also draws
 *  the zero-copy pictures through hxui's EGL import and reads the window
 *  back, against the same pictures copied out: the path the Pi takes.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define _GNU_SOURCE
#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "v4l2"
#include "check.h"
#include "hxc_pack.h"
#ifdef WITH_HXUI
#include "hxui.h"
#endif

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef V4L2_PIX_FMT_FWHT
#define V4L2_PIX_FMT_FWHT v4l2_fourcc('F', 'W', 'H', 'T')
#endif

#ifndef TEST_PACKS
#define TEST_PACKS "build/packs/linux-x86_64"
#endif

HXUI_TESTS_NO_LEAK_CHECK

static int open_fds(void) {
    DIR *d = opendir("/proc/self/fd");
    int n = 0;
    if (!d) return -1;
    while (readdir(d)) n++;
    closedir(d);
    return n;
}

/* ---- pictures, and vicodec's encoder ------------------------------------- */

typedef struct { int w, h; uint8_t *yuv; } pic;    /* I420, tightly packed */

static void make_pic(pic *p, int w, int h, int k) {
    p->w = w;
    p->h = h;
    p->yuv = malloc((size_t)w * h * 3 / 2);
    uint8_t *y = p->yuv, *u = y + w * h, *v = u + (w / 2) * (h / 2);
    for (int r = 0; r < h; r++)
        for (int c = 0; c < w; c++) {
            int box = c >= 20 + k * 6 && c < 70 + k * 6 && r >= 30 && r < 80;   /* moves right */
            y[r * w + c] = box ? 220 : (uint8_t)(32 + (c * 160) / w + (r * 32) / h);
        }
    for (int r = 0; r < h / 2; r++)
        for (int c = 0; c < w / 2; c++) {
            u[r * (w / 2) + c] = (uint8_t)(96 + (c * 64) / (w / 2));
            v[r * (w / 2) + c] = (uint8_t)(160 - (r * 64) / (h / 2) + k);
        }
}

typedef struct { uint8_t *data; size_t size; int key; } packet;

static int xioctl(int fd, unsigned long req, void *arg) {
    int r;
    do r = ioctl(fd, req, arg); while (r < 0 && errno == EINTR);
    return r;
}

static uint32_t map1_be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

/* vicodec's encoder: single-planar (the module's default) or multi-planar */
static int find_encoder(int *mp) {
    for (int i = 0; i < 64; i++) {
        char path[32];
        snprintf(path, sizeof path, "/dev/video%d", i);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        struct v4l2_capability cap = { 0 };
        if (xioctl(fd, VIDIOC_QUERYCAP, &cap) == 0 && !strcmp((char *)cap.driver, "vicodec")) {
            uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
            *mp = (caps & V4L2_CAP_VIDEO_M2M_MPLANE) != 0;
            struct v4l2_fmtdesc f = { .type = *mp ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_CAPTURE };
            for (f.index = 0; xioctl(fd, VIDIOC_ENUM_FMT, &f) == 0; f.index++)
                if (f.pixelformat == V4L2_PIX_FMT_FWHT) return fd;
        }
        close(fd);
    }
    return -1;
}

/* n pictures through the encoder, one at a time: their packets, or -1 */
static int encode(const pic *pics, int n, packet *out) {
    int mp, fd = find_encoder(&mp);
    if (fd < 0) return -1;
    uint32_t ot = mp ? V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE : V4L2_BUF_TYPE_VIDEO_OUTPUT;
    uint32_t ct = mp ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_CAPTURE;
    int w = pics[0].w, h = pics[0].h, ok = 0;
    errno = 0;
    /* the coded side first: setting it resets the raw side's size */
    struct v4l2_format cf = { .type = ct };
    if (mp) { cf.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_FWHT; cf.fmt.pix_mp.width = w; cf.fmt.pix_mp.height = h; cf.fmt.pix_mp.num_planes = 1; }
    else { cf.fmt.pix.pixelformat = V4L2_PIX_FMT_FWHT; cf.fmt.pix.width = w; cf.fmt.pix.height = h; }
    if (xioctl(fd, VIDIOC_S_FMT, &cf) < 0) goto done;
    struct v4l2_control gop = { .id = V4L2_CID_MPEG_VIDEO_GOP_SIZE, .value = 10 };
    xioctl(fd, VIDIOC_S_CTRL, &gop);            /* a key frame every 10, to seek to */
    struct v4l2_format f = { .type = ot };
    if (mp) { f.fmt.pix_mp.width = w; f.fmt.pix_mp.height = h; f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_YUV420; f.fmt.pix_mp.num_planes = 1; }
    else { f.fmt.pix.width = w; f.fmt.pix.height = h; f.fmt.pix.pixelformat = V4L2_PIX_FMT_YUV420; }
    if (xioctl(fd, VIDIOC_S_FMT, &f) < 0) goto done;
    uint32_t bpl = mp ? f.fmt.pix_mp.plane_fmt[0].bytesperline : f.fmt.pix.bytesperline;
    uint32_t fh = mp ? f.fmt.pix_mp.height : f.fmt.pix.height;
    if (bpl < (uint32_t)w || fh < (uint32_t)h) goto done;
    void *map[2];
    size_t len[2];
    for (int q = 0; q < 2; q++) {
        struct v4l2_requestbuffers rb = { .count = 1, .type = q ? ct : ot, .memory = V4L2_MEMORY_MMAP };
        struct v4l2_plane pl[VIDEO_MAX_PLANES] = { 0 };
        struct v4l2_buffer b = { .type = q ? ct : ot, .memory = V4L2_MEMORY_MMAP, .index = 0 };
        if (mp) { b.m.planes = pl; b.length = VIDEO_MAX_PLANES; }
        if (xioctl(fd, VIDIOC_REQBUFS, &rb) < 0 || xioctl(fd, VIDIOC_QUERYBUF, &b) < 0) goto done;
        len[q] = mp ? pl[0].length : b.length;
        map[q] = mmap(NULL, len[q], PROT_READ | PROT_WRITE, MAP_SHARED, fd, mp ? pl[0].m.mem_offset : b.m.offset);
        if (map[q] == MAP_FAILED) goto done;
        int t = (int)(q ? ct : ot);
        if (xioctl(fd, VIDIOC_STREAMON, &t) < 0) goto done;
    }
    for (int i = 0; i < n; i++) {
        struct v4l2_plane pl[VIDEO_MAX_PLANES] = { 0 };
        struct v4l2_buffer b = { .type = ct, .memory = V4L2_MEMORY_MMAP, .index = 0 };
        if (mp) { b.m.planes = pl; b.length = 1; pl[0].length = (uint32_t)len[1]; }
        if (xioctl(fd, VIDIOC_QBUF, &b) < 0) goto done;
        size_t sz = (size_t)bpl * fh * 3 / 2;     /* rows at the encoder's pitch: Y, then U and V at half */
        uint8_t *dst = map[0];
        const uint8_t *src = pics[i].yuv;
        if (sz > len[0]) goto done;
        memset(dst, 128, sz);
        for (int r = 0; r < h; r++) memcpy(dst + (size_t)r * bpl, src + (size_t)r * w, (size_t)w);
        for (int k = 0; k < 2; k++) {
            uint8_t *dp = dst + (size_t)bpl * fh + (size_t)k * (bpl / 2) * (fh / 2);
            const uint8_t *sp = src + (size_t)w * h + (size_t)k * (w / 2) * (h / 2);
            for (int r = 0; r < h / 2; r++) memcpy(dp + (size_t)r * (bpl / 2), sp + (size_t)r * (w / 2), (size_t)w / 2);
        }
        struct v4l2_buffer o = { .type = ot, .memory = V4L2_MEMORY_MMAP, .index = 0 };
        struct v4l2_plane opl[VIDEO_MAX_PLANES] = { 0 };
        if (mp) { o.m.planes = opl; o.length = 1; opl[0].bytesused = (uint32_t)sz; opl[0].length = (uint32_t)len[0]; }
        else o.bytesused = (uint32_t)sz;
        if (xioctl(fd, VIDIOC_QBUF, &o) < 0) goto done;
        if (mp) o.length = VIDEO_MAX_PLANES;
        if (xioctl(fd, VIDIOC_DQBUF, &b) < 0 || xioctl(fd, VIDIOC_DQBUF, &o) < 0) goto done;   /* blocking: one in, one out */
        if (mp) b.length = VIDEO_MAX_PLANES;
        size_t used = mp ? pl[0].bytesused : b.bytesused;
        out[i].data = malloc(used);
        memcpy(out[i].data, map[1], used);
        out[i].size = used;
        /* an I frame: the flag in the FWHT header (big-endian flags at byte 20, bit 10) */
        out[i].key = used >= 24 && ((map1_be32((uint8_t *)map[1] + 20) >> 10) & 1);
    }
    ok = 1;
done:
    if (!ok) hxtests_note("vicodec's encoder: %s", errno ? strerror(errno) : "a format it won't take");
    close(fd);                                  /* unmapped with the process; a test */
    return ok ? 0 : -1;
}

/* ---- decoding through the pack -------------------------------------------- */

static const hxc_pack_api *api;

typedef struct {
    int     n, w[64], h[64];
    int64_t pts[64];
    double  err[64];                /* mean difference from what went in, per sample */
    hxc_gpu *held[64];              /* zero-copy pictures not yet let go */
    int     nheld, keep;            /* keep: hold this many before releasing the oldest */
    const pic *want;                /* what went in, by pts index */
} got;

static int64_t pts_of(int i) { return (int64_t)i * 40000 - 80000; }   /* a few negative, as after an edit list */
static int index_of(int64_t pts) { return (int)((pts + 80000) / 40000); }

static double diff(const pic *p, const uint8_t *const pl[3], const int st[3]) {
    long s = 0;
    for (int k = 0; k < 3; k++) {
        int w = k ? p->w / 2 : p->w, h = k ? p->h / 2 : p->h;
        const uint8_t *ref = p->yuv + (k ? p->w * p->h + (k - 1) * (p->w / 2) * (p->h / 2) : 0);
        for (int r = 0; r < h; r++)
            for (int c = 0; c < w; c++) s += abs((int)pl[k][(size_t)r * st[k] + c] - ref[r * w + c]);
    }
    return (double)s / (p->w * p->h * 3 / 2);
}

/* a zero-copy picture, read back through its DMA-BUF */
static double gpu_diff(const pic *p, hxc_gpu *g) {
    size_t n0 = g->plane[0].offset + (size_t)g->plane[0].pitch * g->height;
    size_t end1 = g->plane[1].offset + (size_t)g->plane[1].pitch * (g->height / 2);
    size_t l0 = n0;
    uint8_t *m0 = mmap(NULL, l0, PROT_READ, MAP_SHARED, g->plane[0].fd, 0);
    uint8_t *m1 = mmap(NULL, end1, PROT_READ, MAP_SHARED, g->plane[1].fd, 0);
    if (m0 == MAP_FAILED || m1 == MAP_FAILED) return 1e9;
    int cw = g->width / 2, ch = g->height / 2;
    uint8_t *u = malloc((size_t)cw * ch * 2), *v = u + cw * ch;
    for (int r = 0; r < ch; r++)
        for (int c = 0; c < cw; c++) {
            const uint8_t *s = m1 + g->plane[1].offset + (size_t)r * g->plane[1].pitch + 2 * c;
            u[r * cw + c] = s[0];
            v[r * cw + c] = s[1];
        }
    const uint8_t *pl[3] = { m0 + g->plane[0].offset, u, v };
    const int st[3] = { (int)g->plane[0].pitch, cw, cw };
    double e = diff(p, pl, st);
    free(u);
    munmap(m0, l0);
    munmap(m1, end1);
    return e;
}

static int take(hxc_decoder *d, got *g) {
    hxc_frame f;
    int r;
    while ((r = api->receive(d, &f)) == HXC_FRAME) {
        if (g->n >= 64) return HXC_ERROR;
        int i = g->n++, k = index_of(f.pts);
        g->pts[i] = f.pts;
        g->w[i] = f.width;
        g->h[i] = f.height;
        const pic *p = k >= 0 && k < 64 ? &g->want[k] : NULL;
        if (f.gpu) {
            g->err[i] = p && p->w == f.gpu->width ? gpu_diff(p, f.gpu) : 1e9;
            g->held[g->nheld++] = f.gpu;
            if (g->nheld > g->keep) {
                g->held[0]->release(g->held[0]);
                memmove(g->held, g->held + 1, sizeof *g->held * (size_t)--g->nheld);
            }
        } else g->err[i] = p && p->w == f.width ? diff(p, f.planes, f.strides) : 1e9;
    }
    return r;
}

static void let_go(got *g) {
    for (int i = 0; i < g->nheld; i++) g->held[i]->release(g->held[i]);
    g->nheld = 0;
}

static hxc_decoder *open_fwht(int w, int h, int gpu) {
    char err[256];
    hxc_params p = { .codec = "fwht", .kind = HXC_VIDEO, .width = w, .height = h, .gpu = gpu };
    hxc_decoder *d = api->open(&p, err, sizeof err);
    if (!d) hxtests_note("open: %s", err);
    return d;
}

/* packets [from, to) in, then the end; what came out into g */
static int run(hxc_decoder *d, const packet *pk, int from, int to, int end, got *g) {
    for (int i = from; i < to; i++) {
        hxc_packet p = { .data = pk[i].data, .size = pk[i].size, .pts = pts_of(i), .keyframe = pk[i].key };
        if (api->send(d, &p) != 0) return HXC_ERROR;
        if (take(d, g) == HXC_ERROR) return HXC_ERROR;
    }
    if (!end) return 0;
    if (api->send(d, NULL) != 0) return HXC_ERROR;
    return take(d, g);
}

static double worst(const got *g) {
    double e = 0;
    for (int i = 0; i < g->n; i++) e = g->err[i] > e ? g->err[i] : e;
    return e;
}

static int in_order(const got *g, int from) {
    for (int i = 0; i < g->n; i++)
        if (g->pts[i] != pts_of(from + i)) return 0;
    return 1;
}

#define N   30
#define TOL 4.0         /* FWHT is lossy: mean difference per sample, in levels */

#ifdef WITH_HXUI
/* ---- drawn through hxui: zero-copy against copied --------------------------- */

static int made, released;
typedef struct { hxu_gpu_picture p; hxc_gpu *g; } wrap;
static void wrap_release(hxu_gpu_picture *p) {
    wrap *w = (wrap *)p;
    w->g->release(w->g);
    free(w);
    released++;
}
static hxu_gpu_picture *wrap_of(hxc_gpu *g) {
    wrap *w = calloc(1, sizeof *w);
    w->g = g;
    w->p.type = HXU_GPU_DMABUF;
    w->p.width = g->width;
    w->p.height = g->height;
    w->p.colorspace = ((g->color & 0xFF) == HXC_BT601 ? HXU_YUV_BT601 : HXU_YUV_BT709) |
                      ((g->color & HXC_FULL_RANGE) ? HXU_YUV_FULL_RANGE : 0);
    w->p.nplanes = 2;
    for (int i = 0; i < 2; i++) {
        w->p.plane[i].fd = g->plane[i].fd;
        w->p.plane[i].fourcc = g->plane[i].fourcc;
        w->p.plane[i].offset = g->plane[i].offset;
        w->p.plane[i].pitch = g->plane[i].pitch;
        w->p.plane[i].modifier = g->plane[i].modifier;
    }
    w->p.release = wrap_release;
    made++;
    return &w->p;
}

static hxu_image *shown;
static void draw(hxu_surface *s, hxu_canvas *c) { if (shown) hxu_draw_image(c, shown, hxu_bounds(s), 0); }

static uint32_t *shot(hxu *ui, int *n) {
    int w, h;
    hxu_invalidate(hxu_root(ui));
    hxu_step(ui, 0);
    hxu_size_px(ui, &w, &h);
    uint32_t *px = malloc(sizeof *px * (size_t)w * (size_t)h);
    if (hxu_screenshot(ui, px)) { free(px); return NULL; }
    *n = w * h;
    return px;
}

#define DW 768          /* rows a multiple of 256 bytes: AMD's GPUs read linear pictures no other way */
#define DH 384
static void drawn(const packet *pk) {
    hxu *ui = hxu_open(&(hxu_desc){ .title = "v4l2", .width = HXU_DP(DW / 2), .height = HXU_DP(DH / 2) });
    if (!ui) { hxtests_note("drawn: no display, skipped"); return; }
    hxu_set_draw(hxu_root(ui), draw);
    if (!(hxu_gpu_pictures(ui) & HXU_GPU_DMABUF)) {
        hxtests_note("drawn: this window can't take GPU pictures, skipped");
        hxu_close(ui);
        return;
    }
    for (int i = 0; i < 3; i++) hxu_step(ui, 0);
    hxc_decoder *z = open_fwht(DW, DH, HXC_GPU_DMABUF), *c = open_fwht(DW, DH, 0);
    hxu_image *gi = hxu_image_new_yuv(ui, DW, DH, HXU_YUV_BT601), *ci = NULL;   /* ci: in the copies' colour, once known */
    /* The two decoders run on their own, so either may be ahead: pair their pictures by time, not by
     * arrival, waiting a little for the zero-copy one that goes with each copy. */
    hxu_gpu_picture *q[16];
    int64_t qt[16];
    int qn = 0, frames = 0, compared = 0, worst = 0, imported = 0, tried = 0;
    for (int i = 0; z && c && i <= N; i++) {
        hxc_packet p = { 0 };
        if (i < N) { p.data = pk[i].data; p.size = pk[i].size; p.pts = pts_of(i); p.keyframe = pk[i].key; }
        api->send(z, i < N ? &p : NULL);
        api->send(c, i < N ? &p : NULL);
        hxc_frame f;
        while (api->receive(c, &f) == HXC_FRAME) {
            hxu_gpu_picture *gp = NULL;
            for (int wait = 0; !gp && wait < 1000; wait++) {
                hxc_frame g;
                while (qn < 16 && api->receive(z, &g) == HXC_FRAME)
                    if (g.gpu) { qt[qn] = g.pts; q[qn++] = wrap_of(g.gpu); }
                while (qn && qt[0] < f.pts) {            /* one the copies never had: let it go */
                    q[0]->release(q[0]);
                    memmove(q, q + 1, sizeof *q * (size_t)(qn - 1));
                    memmove(qt, qt + 1, sizeof *qt * (size_t)--qn);
                }
                if (qn && qt[0] == f.pts) {
                    gp = q[0];
                    memmove(q, q + 1, sizeof *q * (size_t)(qn - 1));
                    memmove(qt, qt + 1, sizeof *qt * (size_t)--qn);
                } else if (qn) break;                    /* it's ahead: this copy has no partner */
                else usleep(1000);
            }
            frames++;
            if (!gp) continue;
            tried++;
            if (hxu_image_update_gpu(gi, gp) != 0) continue;   /* the image lets go of it either way */
            imported++;
            if (frames % 5 != 1) continue;
            if (!ci) ci = hxu_image_new_yuv(ui, DW, DH, ((f.color & 0xFF) == HXC_BT601 ? HXU_YUV_BT601 : HXU_YUV_BT709) |
                                                         ((f.color & HXC_FULL_RANGE) ? HXU_YUV_FULL_RANGE : 0));
            hxu_image_update_yuv(ci, f.planes[0], f.strides[0], f.planes[1], f.strides[1], f.planes[2], f.strides[2]);
            int n1 = 0, n2 = 0;
            shown = gi;
            uint32_t *a = shot(ui, &n1);
            shown = ci;
            uint32_t *b = shot(ui, &n2);
            if (a && b && n1 == n2) {
                for (int k = 0; k < n1; k++)
                    for (int s = 0; s < 24; s += 8) {
                        int dv = abs((int)((a[k] >> s) & 255) - (int)((b[k] >> s) & 255));
                        if (dv > worst) worst = dv;
                    }
                compared++;
            }
            free(a);
            free(b);
        }
    }
    while (qn > 0) { qn--; q[qn]->release(q[qn]); }
    hxtests_note("drawn: %d pictures, %d of %d imported by EGL, %d compared with the copies: worst %d",
           frames, imported, tried, compared, worst);
    CHECK(imported == tried && tried > 0, "drawn: EGL imports the device's DMA-BUFs (%d of %d)", imported, tried);
    CHECK(compared >= 3 && worst <= 2, "drawn: zero-copy looks as the copies do (worst %d over %d)", worst, compared);
    hxu_image_free(gi);
    if (ci) hxu_image_free(ci);
    shown = NULL;
    if (z) api->close(z);
    if (c) api->close(c);
    CHECK(released == made, "drawn: every picture released (%d of %d)", released, made);
    hxu_close(ui);
}
#endif

/* ---- the tests --------------------------------------------------------------- */

static pic a[N], b[N];
static packet pa[N], pb[N];
static int encoded;             /* 1: a and b through vicodec's encoder; -1: there's none */
static char load_err[256];

/* the pictures, encoded once, and the pack loaded; 0 (and a note) without vicodec */
static int setup(void) {
    if (!encoded) {
        for (int i = 0; i < N; i++) { make_pic(&a[i], 640, 368, i); make_pic(&b[i], 720, 384, i % 10);   /* vicodec's least is 640x360 */ }
        encoded = encode(a, N, pa) < 0 || encode(b, N, pb) < 0 ? -1 : 1;
    }
    if (encoded < 0) { hxtests_note("no vicodec encoder (sudo modprobe vicodec): skipped"); return 0; }
    if (!api) api = hxc_load(getenv("HXU_TEST_PACKS") ? getenv("HXU_TEST_PACKS") : TEST_PACKS, "hxc_v4l2", load_err, sizeof load_err);
    SETUP(api != NULL, "%s", load_err);
    return 1;
}

#define V4L2_INPUTS .inputs = { "build/packs/*/hxc_v4l2.so" }

/* copied out: every picture, its time, then the end; then a seek */
HXTEST(copied_out_and_a_seek, V4L2_INPUTS) {
    if (!setup()) return;
    int fds0 = open_fds();
    int keys = 0;
    for (int i = 0; i < N; i++) keys += pa[i].key;
    hxtests_note("%d pictures encoded by vicodec, %d of them key frames", N, keys);
    {
        got g = { .want = a };
        hxc_decoder *d = open_fwht(640, 368, 0);
        CHECK(d, "opens");
        if (d) {
            hxtests_note("backend: %s", api->backend(d));
            CHECK(run(d, pa, 0, N, 1, &g) == HXC_END, "drained to the end");
            CHECK(g.n == N, "copied: %d pictures of %d", g.n, N);
            CHECK(in_order(&g, 0), "copied: every time comes back, in order");
            CHECK(g.w[0] == 640 && g.h[0] == 368, "copied: 640x368 (got %dx%d)", g.w[0], g.h[0]);
            CHECK(worst(&g) < TOL, "copied: within %.1f levels of what went in (worst %.2f)", TOL, worst(&g));
            hxtests_note("copied: %d pictures, worst mean difference %.2f levels", g.n, worst(&g));
            hxc_frame f;
            CHECK(api->receive(d, &f) == HXC_END, "stays ended");

            /* a seek: flush, then from the first key frame again; nothing from before comes out */
            api->flush(d);
            got g2 = { .want = a };
            CHECK(run(d, pa, 0, 12, 0, &g2) == 0, "decodes after the end and a flush");
            api->flush(d);
            got g3 = { .want = a };
            int from = 0;
            for (int i = 20; i >= 0; i--) if (pa[i].key) { from = i; break; }
            CHECK(run(d, pa, from, N, 1, &g3) == HXC_END, "after a seek: drained");
            CHECK(g3.n == N - from && in_order(&g3, from), "after a seek to %d: %d pictures from there (got %d, first pts %lld)",
                  from, N - from, g3.n, g3.n ? (long long)g3.pts[0] : 0);
            CHECK(worst(&g3) < TOL, "after a seek: right pictures (worst %.2f)", worst(&g3));
            api->close(d);
        }
    }
    CHECK(open_fds() == fds0, "no file descriptor left open (%d, was %d)", open_fds(), fds0);
}

/* zero-copy: DMA-BUFs, read back through them; a few held at a time, as hxui does */
HXTEST(zero_copy, V4L2_INPUTS) {
    if (!setup()) return;
    int fds0 = open_fds();
    {
        got g = { .want = a, .keep = 5 };
        hxc_decoder *d = open_fwht(640, 368, HXC_GPU_DMABUF);
        CHECK(d, "opens for zero-copy");
        if (d) {
            CHECK(run(d, pa, 0, N, 1, &g) == HXC_END, "zero-copy: drained");
            int gpu = g.nheld > 0 && g.held[0]->type == HXC_GPU_DMABUF;
            CHECK(gpu, "zero-copy: pictures come as DMA-BUFs");
            if (gpu) {
                hxc_gpu *p = g.held[0];
                hxtests_note("zero-copy: Y pitch %u, UV at %u pitch %u, %s", p->plane[0].pitch, p->plane[1].offset,
                       p->plane[1].pitch, p->plane[0].fd == p->plane[1].fd ? "one fd" : "two fds");
            }
            CHECK(g.n == N && in_order(&g, 0), "zero-copy: %d pictures in order (got %d)", N, g.n);
            CHECK(worst(&g) < TOL, "zero-copy: right pictures through the DMA-BUF (worst %.2f)", worst(&g));
            hxtests_note("zero-copy: %d pictures, worst mean difference %.2f levels", g.n, worst(&g));
            /* closing with pictures still out: they stay good, and let go after */
            api->close(d);
            double e = g.nheld ? gpu_diff(&a[index_of(g.pts[g.n - 1])], g.held[g.nheld - 1]) : 1e9;
            CHECK(e < TOL, "a picture held past close is still readable (%.2f)", e);
            let_go(&g);
        }
    }
    CHECK(open_fds() == fds0, "no file descriptor left open (%d, was %d)", open_fds(), fds0);
}

/* the size changes mid-stream (640x368, then 720x384), a picture held across the change */
HXTEST(a_size_change, V4L2_INPUTS) {
    if (!setup()) return;
    static pic ab[N];
    static packet pab[N];
    int fds0 = open_fds();
    {
        for (int i = 0; i < N / 2; i++) { ab[i] = a[i]; pab[i] = pa[i]; }
        for (int i = N / 2; i < N; i++) { ab[i] = b[i - N / 2]; pab[i] = pb[i - N / 2]; }   /* the second from its start */
        int first_b_key = pb[0].key;
        got g = { .want = ab, .keep = 3 };
        hxc_decoder *d = open_fwht(640, 368, HXC_GPU_DMABUF);
        if (d && first_b_key) {
            CHECK(run(d, pab, 0, N, 1, &g) == HXC_END, "size change: drained");
            int at = -1;
            for (int i = 1; i < g.n; i++) if (g.w[i] != g.w[i - 1]) at = i;
            CHECK(g.n == N && in_order(&g, 0), "size change: %d pictures in order (got %d)", N, g.n);
            CHECK(at == N / 2 && g.w[0] == 640 && g.w[N - 1] == 720 && g.h[N - 1] == 384,
                  "size change: 640x368 then 720x384 from picture %d (changed at %d, ends %dx%d)", N / 2, at, g.w[g.n - 1], g.h[g.n - 1]);
            CHECK(worst(&g) < TOL, "size change: right pictures on both sides (worst %.2f)", worst(&g));
            hxtests_note("size change: at picture %d, worst mean difference %.2f levels", at, worst(&g));
            let_go(&g);
            api->close(d);
        } else {
            hxtests_note("size change: skipped (%s)", d ? "the second stream doesn't start on a key frame" : "won't open");
            if (d) api->close(d);
        }
    }
    CHECK(open_fds() == fds0, "no file descriptor left open (%d, was %d)", open_fds(), fds0);
}

/* something it doesn't decode */
HXTEST(turns_down_what_it_cant_decode, V4L2_INPUTS) {
    if (!setup()) return;
    {
        char err[256];
        hxc_params p = { .codec = "aac", .kind = HXC_AUDIO };
        CHECK(!api->open(&p, err, sizeof err), "turns down sound");
        hxc_params q = { .codec = "theora", .kind = HXC_VIDEO };
        CHECK(!api->open(&q, err, sizeof err), "turns down a codec it doesn't know");
    }
}

#ifdef WITH_HXUI
/* the zero-copy pictures drawn through hxui's EGL import, against the copies */
HXTEST(drawn_through_hxui, .lock = "gpu", V4L2_INPUTS) {
    if (!setup()) return;
    {
        static pic dpic[N];
        static packet dpk[N];
        for (int i = 0; i < N; i++) make_pic(&dpic[i], DW, DH, i);
        if (encode(dpic, N, dpk) == 0) drawn(dpk);
        for (int i = 0; i < N; i++) { free(dpic[i].yuv); free(dpk[i].data); }
    }
}
#endif

HXTESTS_MAIN()
