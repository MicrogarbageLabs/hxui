/* ============================================================
 *  gpu.c -- zero-copy video: a hardware pack's pictures drawn straight from the
 *  GPU (hxu_image_update_gpu) against the same pictures copied back and
 *  drawn from memory (hxu_image_update_yuv). Both are read back from the
 *  window and must match; every GPU picture must be released, and no file
 *  descriptor left open. Needs a display, a hardware decoder and its pack:
 *  the hw pack (VAAPI) on a PC, the V4L2 pack on a Pi.
 *
 *  One test a clip: build/gpu-h264.mp4 and build/gpu-hevc10.mp4 (make
 *  test-gpu makes them), decoded by the packs in HXU_TEST_PACKS or, without
 *  it, the directory the Makefile built in (TEST_PACKS). Paths are from the
 *  repository's top, where hxci runs the tests.
 *
 *  Passes with a note when there's no display, the window can't take GPU
 *  pictures, or the clip isn't there (a Pi decodes H.264 only).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define _DEFAULT_SOURCE
#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "gpu"
#include "check.h"
#include "hxui.h"
#include "hxc_pack.h"

#include <dirent.h>
#include <libavformat/avformat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

/* a pack picture as hxui's, counting releases */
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

/* the largest difference in any channel, how many pixels differ by more than 2, and the mean */
static double mean_sum;
static long mean_n;
static int diff(const uint32_t *a, const uint32_t *b, int n, int *over) {
    int mx = 0;
    *over = 0;
    for (int i = 0; i < n; i++) {
        int m = 0;
        for (int k = 0; k < 24; k += 8) {
            int d = abs((int)((a[i] >> k) & 255) - (int)((b[i] >> k) & 255));
            if (d > m) m = d;
            mean_sum += d;
            mean_n++;
        }
        if (m > mx) mx = m;
        if (m > 2) (*over)++;
    }
    return mx;
}

#define QN 16
static void run(hxu *ui, const char *dir, const char *clip) {
    AVFormatContext *fc = NULL;
    if (avformat_open_input(&fc, clip, NULL, NULL) < 0 || avformat_find_stream_info(fc, NULL) < 0) {
        CHECK(0, "%s: can't open", clip);
        return;
    }
    int vi = av_find_best_stream(fc, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    AVStream *st = fc->streams[vi];
    AVCodecParameters *par = st->codecpar;
    hxc_params p = { avcodec_get_name(par->codec_id), HXC_VIDEO, par->extradata, (size_t)par->extradata_size,
                     par->width, par->height, 0, 0, 0, 0, 1, HXC_GPU_DMABUF };
    char err[512];
    const hxc_pack_api *zapi, *capi;
    hxc_decoder *z = hxc_open(dir, &p, &zapi, err, sizeof err);
    p.gpu = 0;
    hxc_decoder *cp = hxc_open(dir, &p, &capi, err, sizeof err);
    if (!z || !cp) { CHECK(0, "%s: no decoder: %s", clip, err); avformat_close_input(&fc); return; }

    int w = par->width, h = par->height;
    hxu_image *gi = hxu_image_new_yuv(ui, w, h, HXU_YUV_BT601), *ci = hxu_image_new_yuv(ui, w, h, HXU_YUV_BT601);
    hxu_gpu_picture *q[QN];          /* zero-copy pictures waiting for their copied twin */
    mean_sum = 0;
    mean_n = 0;
    int qn = 0, frames = 0, compared = 0, worst = 0, over_total = 0, gpu_frames = 0, copied_on_gpu = 0;
    AVPacket *pk = av_packet_alloc();
    int eof = 0;
    while (!eof) {
        hxc_packet k = { 0 };
        int have = av_read_frame(fc, pk) >= 0;
        if (have && pk->stream_index != vi) { av_packet_unref(pk); continue; }
        if (have) {
            k.data = pk->data; k.size = (size_t)pk->size; k.keyframe = !!(pk->flags & AV_PKT_FLAG_KEY);
            k.pts = pk->pts == AV_NOPTS_VALUE ? HXC_NOPTS : av_rescale_q(pk->pts, st->time_base, (AVRational){ 1, 1000000 });
        } else eof = 1;
        zapi->send(z, eof ? NULL : &k);
        capi->send(cp, eof ? NULL : &k);
        if (have) av_packet_unref(pk);
        hxc_frame f;
        int r;
        while ((r = zapi->receive(z, &f)) != HXC_AGAIN && r != HXC_END) {
            if (r != HXC_FRAME) continue;
            if (!f.gpu) { CHECK(gpu_frames == 0 && frames == 0, "a picture copied back after GPU ones"); continue; }
            gpu_frames++;
            if (qn < QN) q[qn++] = wrap_of(f.gpu);
            else f.gpu->release(f.gpu);
        }
        while ((r = capi->receive(cp, &f)) != HXC_AGAIN && r != HXC_END) {
            if (r != HXC_FRAME) continue;
            copied_on_gpu += !strcmp(capi->backend(cp), "software") ? 0 : 1;
            hxu_gpu_picture *gp = qn ? q[0] : NULL;
            if (qn) memmove(q, q + 1, sizeof *q * (size_t)--qn);
            frames++;
            if (!gp) continue;
            if (frames % 10 != 1) { hxu_image_update_gpu(gi, gp); continue; }   /* every 10th is compared */
            hxu_image_update_yuv(ci, f.planes[0], f.strides[0], f.planes[1], f.strides[1], f.planes[2], f.strides[2]);
            CHECK(hxu_image_update_gpu(gi, gp) == 0, "%s: frame %d into the image from the GPU", clip, frames);
            int n1 = 0, n2 = 0, over;
            shown = gi;
            uint32_t *a = shot(ui, &n1);
            shown = ci;
            uint32_t *b = shot(ui, &n2);
            if (a && b && n1 == n2) {
                int m = diff(a, b, n1, &over);
                if (m > worst) worst = m;
                over_total += over;
                compared++;
            }
            free(a);
            free(b);
        }
    }
    while (qn > 0) { qn--; q[qn]->release(q[qn]); }
    double mean = mean_n ? mean_sum / (double)mean_n : 0;
    int deep = par->format == AV_PIX_FMT_YUV420P10LE;
    hxtests_note("%s: %s %dx%d%s, %d frames, %d from the GPU as they are, %d compared: worst %d, mean %.3f, %d px off by more than 2",
           clip, p.codec, w, h, deep ? " 10-bit" : "", frames, gpu_frames, compared, worst, mean, over_total);
    CHECK(gpu_frames == frames && frames > 0, "%s: every picture stayed on the GPU (%d of %d)", clip, gpu_frames, frames);
    CHECK(copied_on_gpu == frames, "%s: the copies were decoded on the GPU too (%d)", clip, copied_on_gpu);
    /* 8-bit: the same samples both ways. 10-bit: the copies are rounded to 8 bits first, which the
       matrix magnifies (chroma about 2x) -- up to ~2.5 levels -- and zero-copy keeps all 10 */
    CHECK(compared >= 3 && (deep ? worst <= 3 && mean < 0.5 : worst <= 2 && mean < 0.1),
          "%s: zero-copy matches the copies (worst %d, mean %.3f, over %d frames)", clip, worst, mean, compared);
    hxu_image_free(gi);
    hxu_image_free(ci);
    shown = NULL;
    CHECK(released == made, "%s: every GPU picture released (%d of %d)", clip, released, made);
    zapi->close(z);
    capi->close(cp);
    av_packet_free(&pk);
    avformat_close_input(&fc);
}

static void clip_test(const char *clip) {
    const char *dir = getenv("HXU_TEST_PACKS") ? getenv("HXU_TEST_PACKS") : TEST_PACKS;
    if (access(clip, R_OK)) { hxtests_note("no %s: skipped", clip); return; }
    hxu *ui = hxu_open(&(hxu_desc){ .title = "gpu", .width = HXU_DP(320), .height = HXU_DP(180) });
    if (!ui) { hxtests_note("no display: skipped"); return; }
    hxu_set_draw(hxu_root(ui), draw);
    if (!(hxu_gpu_pictures(ui) & HXU_GPU_DMABUF)) {
        hxtests_note("this window can't take GPU pictures (EGL DMA-BUF import): skipped");
        hxu_close(ui);
        return;
    }
    for (int i = 0; i < 3; i++) hxu_step(ui, 0);
    int fd0 = open_fds();
    run(ui, dir, clip);
    int fd1 = open_fds();
    CHECK(fd1 <= fd0 + 2, "no file descriptors left open (%d before, %d after)", fd0, fd1);   /* +2: the VA drivers' own */
    hxu_close(ui);
}

#define GPU_INPUTS "build/packs/*/hxc_hw.so", "build/packs/*/hxc_v4l2.so", "build/packs/*/packs.txt"

HXTEST(h264_zero_copy_matches_copies, .lock = "gpu", .inputs = { "build/gpu-h264.mp4", GPU_INPUTS }) {
    clip_test("build/gpu-h264.mp4");
}

HXTEST(hevc10_zero_copy_matches_copies, .lock = "gpu", .inputs = { "build/gpu-hevc10.mp4", GPU_INPUTS }) {
    clip_test("build/gpu-hevc10.mp4");
}

HXTESTS_MAIN()
