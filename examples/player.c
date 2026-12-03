/* ============================================================
 *  player.c -- play files or network streams with hxu_media + FFmpeg.
 *
 *    player movie.mp4                    one, letterboxed in the window
 *    player a.mp4 b.webm http://...      several at once, in a grid, each
 *                                        with its own sound (panned apart)
 *    player --selftest clip.mp4          play it and check the pictures kept
 *                                        to the sound
 *    player --rgba ...                   convert pictures to RGBA on the CPU
 *                                        instead of YUV in the shader
 *
 *  Esc or closing the window quits; it quits by itself when all have ended.
 *  HXU_VERBOSE=1 prints what was opened.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxu_ffmpeg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXP 9

static hxu *ui;
static hxu_media *pl[MAXP];
static int np;

static void draw_bg(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), 0, HXU_RGB(0, 0, 0)); }

static int on_root(hxu_surface *s, hxu_event *e) {
    (void)s;
    if (e->type == HXU_EV_KEY_DOWN && ((hxu_key *)e->data)->key == HXU_KEY_ESCAPE) hxu_quit(ui, 0);
    if (e->type == HXU_EV_FRAME) {
        int all = 1, err = 0;
        for (int i = 0; i < np; i++) { int r = hxu_media_ended(pl[i]); all &= r != 0; err |= r < 0; }
        if (all) hxu_quit(ui, err);
    }
    return 0;
}

int main(int argc, char **argv) {
    int first = 1, selftest = 0, rgba = 0;
    for (; first < argc && argv[first][0] == '-' && argv[first][1] == '-'; first++) {
        if (!strcmp(argv[first], "--selftest")) selftest = 1;
        else if (!strcmp(argv[first], "--rgba")) rgba = 1;
    }
    if (argc <= first) { fprintf(stderr, "usage: player [--selftest] [--rgba] file-or-url ...\n"); return 2; }

    ui = hxu_open(&(hxu_desc){ .title = "hxui player", .width = HXU_DP(960), .height = HXU_DP(540) });
    if (!ui) { fprintf(stderr, "no display\n"); return 1; }

    hxm_config cfg;
    hxm_config_default(&cfg, hxm_out_native_rate());
    cfg.streams = MAXP;
    cfg.voices = MAXP + 4;
    cfg.stream_ring_frames = cfg.rate / 2;           /* half a second: room for a network hiccup */
    hxmix *mix = hxm_create(&cfg);
    hxm_out *out = mix ? hxm_out_start(mix, 0) : NULL;
    if (!out) fprintf(stderr, "player: no sound device: pictures only\n");

    hxu_surface *root = hxu_root(ui);
    hxu_set_draw(root, draw_bg);
    hxu_set_handler(root, on_root);
    hxu_set_flags(root, HXU_FRAME, 0);

    int n = argc - first > MAXP ? MAXP : argc - first;
    int cols = n <= 1 ? 1 : n <= 4 ? 2 : 3, rows = (n + cols - 1) / cols;
    for (int i = 0; i < n; i++) {
        hxu_media_decoder dec;
        if (hxu_ffmpeg_open(&dec, argv[first + i], &(hxu_ffmpeg_opts){ .rgba = rgba })) continue;
        int8_t pan = cols > 1 ? (int8_t)(((i % cols) * 2 - (cols - 1)) * 48 / (cols - 1)) : 0;
        hxu_media *m = hxu_media_open(ui, &dec, &(hxu_media_desc){ .mix = out ? mix : NULL, .out = out, .pan = pan });
        if (!m) continue;
        const hxu_media_info *in = hxu_media_info_of(m);
        if (getenv("HXU_VERBOSE"))
            printf("%s: %dx%d %s, %u Hz x %d, %.1f s\n", argv[first + i], in->width, in->height,
                   in->format == HXU_MEDIA_I420 ? (in->colorspace & HXU_YUV_BT709 ? "YUV 709" : "YUV 601") : "RGBA",
                   in->rate, in->channels, in->duration_us / 1e6);
        int c = np % cols, r = np / cols;
        float x0 = (float)c / cols, y0 = (float)r / rows, x1 = (float)(c + 1) / cols, y1 = (float)(r + 1) / rows;
        hxu_media_surface(root, &(hxu_surface_desc){ .name = "video", .anchor = (hxu_anchor){ HXU_Q16(x0), HXU_Q16(y0), HXU_Q16(x1), HXU_Q16(y1) },
                                                     .l = HXU_DP(2), .t = HXU_DP(2), .r = HXU_DP(-2), .b = HXU_DP(-2) },
                          m, HXU_FIT_CONTAIN);
        pl[np++] = m;
    }
    int code = 1;
    if (np && !selftest) {
        code = hxu_run(ui);
    } else if (np) {
        /* draw frames as they come (the window paces at vsync), track how far
           each picture lands from the sound, and say */
        int64_t worst = 0, shown = 0, last = -1;
        while (hxu_step(ui, 1)) {
            int64_t p = hxu_media_picture_time(pl[0]), c = hxu_media_clock(pl[0]);
            if (p >= 0 && p != last) {
                last = p;
                if (++shown > 1 && (c - p > worst || p - c > worst)) worst = c - p > 0 ? c - p : p - c;
            }
        }
        code = hxu_media_ended(pl[0]) != 1 || worst > 60000 || shown < 2;
        printf("selftest: %s (%lld pictures, %u dropped, worst offset from the sound %.1f ms)\n", code ? "FAILED" : "ok",
               (long long)shown, hxu_media_dropped(pl[0]), worst / 1000.0);
    }
    for (int i = 0; i < np; i++) hxu_media_close(pl[i]);
    hxu_close(ui);
    hxm_out_stop(out);
    hxm_destroy(mix);
    return code;
}
