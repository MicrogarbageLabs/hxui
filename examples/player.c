/* ============================================================
 *  player.c -- play files or network streams with hxu_media + FFmpeg.
 *
 *    player movie.mp4                    one, letterboxed in the window
 *    player a.mp4 b.webm http://...      several at once, in a grid, each
 *                                        with its own sound (panned apart)
 *    player --selftest clip.mp4          play it, pause, seek, and check the
 *                                        pictures kept to the sound throughout
 *    player --rgba ...                   convert pictures to RGBA on the CPU
 *                                        instead of YUV in the shader
 *    player --packs DIR ...              decode with the codec packs in DIR
 *                                        (packs/: hxc_*.so or .dll + packs.txt)
 *                                        instead of FFmpeg's own decoders; what
 *                                        the GPU decodes stays there (zero-copy)
 *    player --copy ...                   copy the GPU's pictures back instead
 *
 *  Space pauses, Left/Right go back/forward 5 s, Home goes to the start, and
 *  clicking or dragging the bar under a video seeks it. Esc or closing the
 *  window quits. HXU_VERBOSE=1 prints what was opened.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxu_ffmpeg.h"
#include "hxu_audio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXP 9

static hxu *ui;
static hxu_media *pl[MAXP];
static int np;
static struct bar { hxu_media *m; int drawn_px; } bars[MAXP];   /* drawn_px: the fill's width when last drawn */

static int selftest;

static void draw_bg(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), 0, HXU_RGB(0, 0, 0)); }

/* the bar under a video: how far it has played; click or drag to seek */
static int fill_px(hxu_surface *s, hxu_media *m) {
    int64_t len = hxu_media_info_of(m)->duration_us, t = hxu_media_clock(m);
    int w;
    hxu_size_px(hxu_surface_ui(s), &w, NULL);
    if (len <= 0 || t <= 0) return 0;
    return t >= len ? w : (int)((int64_t)w * t / len);       /* a window-width scale: enough to tell a change */
}

static void draw_bar(hxu_surface *s, hxu_canvas *c) {
    struct bar *b = hxu_user(s);
    hxu_media *m = b->m;
    b->drawn_px = fill_px(s, m) * 2 + hxu_media_paused(m);
    hxu_rect r = hxu_bounds(s);
    int64_t len = hxu_media_info_of(m)->duration_us;
    hxu_fill(c, r, r.h / 2, HXU_RGBA(255, 255, 255, 40));
    if (len > 0) {
        int64_t t = hxu_media_clock(m);
        hxu_rect f = r;
        f.w = (hxu_unit)(t <= 0 ? 0 : t >= len ? r.w : (int64_t)r.w * t / len);
        if (f.w > 0) hxu_fill(c, f, r.h / 2, hxu_media_paused(m) ? HXU_RGB(200, 200, 120) : HXU_RGB(90, 160, 255));
    }
}

static int on_bar(hxu_surface *s, hxu_event *e) {
    struct bar *b = hxu_user(s);
    hxu_media *m = b->m;
    int64_t len = hxu_media_info_of(m)->duration_us;
    /* redraw only when the fill would move a pixel (or the pause colour changes): a long
       video then draws only when a picture comes, which is what keeps a Pi cool */
    if (e->type == HXU_EV_FRAME && fill_px(s, m) * 2 + hxu_media_paused(m) != b->drawn_px) hxu_invalidate(s);
    if (e->phase == HXU_PHASE_TARGET && (e->type == HXU_EV_POINTER_DOWN || (e->type == HXU_EV_POINTER_MOVE && ((hxu_pointer *)e->data)->buttons)) && len > 0) {
        hxu_unit x = ((hxu_pointer *)e->data)->x, w = hxu_bounds(s).w;
        if (x < 0) x = 0;
        if (x > w) x = w;
        hxu_media_seek(m, (int64_t)len * x / (w ? w : 1));
        return 1;
    }
    return 0;
}

static int on_root(hxu_surface *s, hxu_event *e) {
    (void)s;
    if (e->type == HXU_EV_KEY_DOWN && e->phase != HXU_PHASE_CAPTURE) {
        uint32_t k = ((hxu_key *)e->data)->key;
        if (k == HXU_KEY_ESCAPE) hxu_quit(ui, 0);
        for (int i = 0; i < np; i++) {
            int64_t t = hxu_media_clock(pl[i]);
            if (k == ' ') hxu_media_pause(pl[i], !hxu_media_paused(pl[i]));
            else if (k == HXU_KEY_LEFT) hxu_media_seek(pl[i], t - 5000000);
            else if (k == HXU_KEY_RIGHT) hxu_media_seek(pl[i], t + 5000000);
            else if (k == HXU_KEY_HOME) hxu_media_seek(pl[i], 0);
        }
    }
    if (e->type == HXU_EV_FRAME && !selftest) {           /* at the end, pause there: Home or the bar plays again */
        for (int i = 0; i < np; i++)
            if (hxu_media_ended(pl[i]) == 1 && !hxu_media_paused(pl[i])) hxu_media_pause(pl[i], 1);
    }
    return 0;
}

int main(int argc, char **argv) {
    int first = 1, rgba = 0, copy = 0;
    const char *packs = NULL;
    for (; first < argc && argv[first][0] == '-' && argv[first][1] == '-'; first++) {
        if (!strcmp(argv[first], "--selftest")) selftest = 1;
        else if (!strcmp(argv[first], "--rgba")) rgba = 1;
        else if (!strcmp(argv[first], "--copy")) copy = 1;
        else if (!strcmp(argv[first], "--packs") && first + 1 < argc) packs = argv[++first];
        else { first = argc; break; }
    }
    if (argc <= first) { fprintf(stderr, "usage: player [--selftest] [--rgba] [--copy] [--packs DIR] file-or-url ...\n"); return 2; }

    ui = hxu_open(&(hxu_desc){ .title = "hxui player", .width = HXU_DP(960), .height = HXU_DP(540) });
    if (!ui) { fprintf(stderr, "no display\n"); return 1; }

    /* the UI's sound: a lane for each player; the players find it themselves */
    if (hxu_audio_init(ui, &(hxu_audio_desc){ .streams = MAXP, .no_echo = 1 }))
        fprintf(stderr, "player: no sound device: pictures only\n");

    hxu_surface *root = hxu_root(ui);
    hxu_set_draw(root, draw_bg);
    hxu_set_handler(root, on_root);
    hxu_set_flags(root, HXU_FRAME, 0);

    int n = argc - first > MAXP ? MAXP : argc - first;
    int cols = n <= 1 ? 1 : n <= 4 ? 2 : 3, rows = (n + cols - 1) / cols;
    for (int i = 0; i < n; i++) {
        hxu_media_decoder dec;
        if (hxu_ffmpeg_open(&dec, argv[first + i], &(hxu_ffmpeg_opts){ .rgba = rgba, .packs = packs,
                                                                     .gpu = copy ? 0 : hxu_gpu_pictures(ui) })) continue;
        int8_t pan = cols > 1 ? (int8_t)(((i % cols) * 2 - (cols - 1)) * 48 / (cols - 1)) : 0;
        hxu_media *m = hxu_media_open(ui, &dec, &(hxu_media_desc){ .pan = pan });
        if (!m) continue;
        const hxu_media_info *in = hxu_media_info_of(m);
        if (getenv("HXU_VERBOSE"))
            printf("%s: %dx%d %s, %u Hz x %d, %.1f s\n", argv[first + i], in->width, in->height,
                   in->format == HXU_MEDIA_I420 ? (in->colorspace & HXU_YUV_BT709 ? "YUV 709" : "YUV 601") : "RGBA",
                   in->rate, in->channels, in->duration_us / 1e6);
        int c = np % cols, r = np / cols;
        float x0 = (float)c / cols, y0 = (float)r / rows, x1 = (float)(c + 1) / cols, y1 = (float)(r + 1) / rows;
        hxu_surface *cell = hxu_surface_new(root, &(hxu_surface_desc){ .name = "cell",
            .anchor = (hxu_anchor){ HXU_Q16(x0), HXU_Q16(y0), HXU_Q16(x1), HXU_Q16(y1) },
            .l = HXU_DP(2), .t = HXU_DP(2), .r = HXU_DP(-2), .b = HXU_DP(-2) });
        hxu_media_surface(cell, &(hxu_surface_desc){ .name = "video", .anchor = HXU_STRETCH, .b = HXU_DP(-14) },
                          m, HXU_FIT_CONTAIN);
        hxu_surface_new(cell, &(hxu_surface_desc){ .name = "bar", .anchor = HXU_STRETCH_H(1),
            .l = HXU_DP(4), .t = HXU_DP(-10), .r = HXU_DP(-4), .b = HXU_DP(-4), .draw = draw_bar, .on = on_bar,
            .user = &bars[np], .flags = HXU_FRAME });
        bars[np].m = m;
        bars[np].drawn_px = -1;
        pl[np++] = m;
    }
    int code = 1;
    if (np && !selftest) {
        code = hxu_run(ui);
    } else if (np) {
        /* play 1 s, pause half a second, play on, seek to 60% of the way, play to the
           end; track how far each picture lands from the sound throughout */
        hxu_media *m = pl[0];
        int64_t len = hxu_media_info_of(m)->duration_us, worst = 0, shown = 0, last = -1;
        int64_t paused_at = -1, pause_drift = 0, seek_to = len * 6 / 10, after_seek = -1;
        int phase = 0;
        uint32_t frames = 0, pause_frame = 0;
        /* The clock is read as each frame starts, when the picture is picked: that's
           what hxu_media decides. The display shows it a refresh or so later, the
           same for every picture. */
        int64_t c = hxu_media_clock(m);
        while (hxu_step(ui, 1)) {
            int64_t p = hxu_media_picture_time(m), c_next = hxu_media_clock(m);
            frames++;
            if (p >= 0 && p != last) {
                last = p;
                if (phase == 3 && after_seek < 0) after_seek = p;          /* the poster after the seek: not timed */
                else if (++shown > 1 && (c - p > worst || p - c > worst)) worst = c - p > 0 ? c - p : p - c;
            }
            if (phase == 0 && c >= 1000000) { hxu_media_pause(m, 1); phase = 1; pause_frame = frames; }
            else if (phase == 1) {
                if (frames - pause_frame == 3) paused_at = c;              /* after the device's queue drains */
                if (paused_at >= 0 && c - paused_at > pause_drift) pause_drift = c - paused_at;
                if (frames - pause_frame >= 30) { hxu_media_pause(m, 0); phase = 2; }
            } else if (phase == 2 && c >= 1300000) { hxu_media_seek(m, seek_to); phase = 3; shown = 1; }
            if (hxu_media_ended(m)) break;
            c = c_next;
        }
        code = hxu_media_ended(m) != 1 || worst > 60000 || shown < 10 || pause_drift > 1000 ||
               after_seek < seek_to - 50000 || after_seek > seek_to;
        printf("selftest: %s (%lld pictures, %u dropped, worst offset from the sound %.1f ms; paused, the clock moved %.1f ms; "
               "seek to %.2f s showed %.3f s)\n", code ? "FAILED" : "ok", (long long)shown, hxu_media_dropped(m),
               worst / 1000.0, pause_drift / 1000.0, seek_to / 1e6, after_seek / 1e6);
    }
    for (int i = 0; i < np; i++) hxu_media_close(pl[i]);
    hxu_close(ui);                                   /* and the sound with it */
    return code;
}
