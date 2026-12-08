/* tests/ffmpeg.c -- the FFmpeg adapter's timestamps: decode a clip whose
 * white flashes and 1 kHz beeps start together, and check the adapter
 * gives each flash and its beep the same time.
 *
 *   ffmpeg sync.mp4 [rgba] [packs-dir]   YUV pictures, or RGBA; decoded by FFmpeg, or by the codec
 *                                        packs in packs-dir (make test-ffmpeg makes the clip)
 */
#include "hxu_ffmpeg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* the adapter hands GPU pictures to hxu_media, which this test leaves out: it never asks for them */
void hxu_media_emit_gpu(void *ctx, hxu_gpu_picture *p, int64_t pts) {
    (void)ctx; (void)pts;
    fails++;
    printf("FAIL: a GPU picture, unasked\n");
    if (p->release) p->release(p);
}
int hxu_media_gpu_refused(void *ctx) { (void)ctx; return 0; }

static int64_t beeps[16], flashes[16];
static int nb, nf;
static int64_t apos = -1;          /* the time of the next sample, us */
static int bright;
static uint32_t rate;
static int ch, frames_seen;
static int64_t last_v = -1;
static int v_backwards;

static int64_t last_loud = -1000000;

/* a beep starts at a loud sample after at least 200 ms of quiet */
static void on_pcm(void *ctx, const int16_t *pcm, int n, int64_t pts) {
    (void)ctx;
    if (pts >= 0) apos = pts;
    for (int i = 0; i < n; i++) {
        int64_t t = apos + (int64_t)i * 1000000 / rate;
        if (abs(pcm[i * ch]) > 4000) {
            if (t - last_loud > 200000 && nb < 16) beeps[nb++] = t;
            last_loud = t;
        }
    }
    apos += (int64_t)n * 1000000 / rate;
}

static void on_pic(void *ctx, const uint8_t *const pl[3], const int st[3], int64_t pts) {
    hxu_media_info *in = ctx;
    int px = in->format == HXU_MEDIA_I420 ? 1 : 4;          /* Y, or R: both bright in a flash */
    const uint8_t *mid = pl[0] + (size_t)(in->height / 2) * (size_t)st[0] + (size_t)(in->width / 2) * (size_t)px;
    int b = mid[0] > 128;
    if (b && !bright && nf < 16) flashes[nf++] = pts;
    bright = b;
    if (pts < last_v) v_backwards++;
    last_v = pts;
    frames_seen++;
}

int main(int argc, char **argv) {
    if (argc < 2) { printf("usage: ffmpeg clip\n"); return 2; }
    hxu_media_decoder d;
    int rgba = argc > 2 && !strcmp(argv[2], "rgba");
    const char *packs = argc > 2 + rgba ? argv[2 + rgba] : NULL;
    CHECK(hxu_ffmpeg_open(&d, argv[1], &(hxu_ffmpeg_opts){ .rgba = rgba, .packs = packs }) == 0, "opens %s", argv[1]);
    if (fails) return 1;
    rate = d.info.rate;
    ch = d.info.channels;
    CHECK(rate == 48000 && ch == 2 && d.info.width == 640 && d.info.height == 360, "info: %u Hz x %d, %dx%d",
          rate, ch, d.info.width, d.info.height);
    CHECK(d.info.format == (rgba ? HXU_MEDIA_RGBA : HXU_MEDIA_I420), "pictures as %s", rgba ? "RGBA" : "I420");
    CHECK(rgba || d.info.colorspace == HXU_YUV_BT601, "SD with no colour tags: BT.601, limited range (%d)", d.info.colorspace);
    CHECK(d.info.duration_us > 3900000 && d.info.duration_us < 4100000, "duration %lld", (long long)d.info.duration_us);
    void *p;
    int k, na = 0, nv = 0;
    while ((k = d.read(d.self, &p)) > 0) {
        if (k == HXU_MEDIA_AUDIO) { d.audio(d.self, p, on_pcm, NULL); na++; }
        else { d.video(d.self, p, on_pic, &d.info); nv++; }
        d.packet_free(d.self, p);
    }
    CHECK(k == HXU_MEDIA_END, "ends cleanly (%d)", k);
    CHECK(frames_seen == 120, "every frame, the held-back ones too: %d of 120", frames_seen);
    CHECK(v_backwards == 0, "frames come out in time order (%d out)", v_backwards);
    CHECK(apos > 3950000 && apos < 4100000, "sound runs to %.3f s", apos / 1e6);
    CHECK(nb == 4 && nf == 4, "4 beeps (%d) and 4 flashes (%d)", nb, nf);
    for (int i = 0; i < nb && i < nf; i++) {
        int64_t want = 500000 + (int64_t)i * 1000000;
        printf("  beep %.4f s, flash %.4f s\n", beeps[i] / 1e6, flashes[i] / 1e6);
        CHECK(llabs(beeps[i] - want) < 2000, "beep %d at %.4f s, wants %.4f", i, beeps[i] / 1e6, want / 1e6);
        CHECK(llabs(flashes[i] - want) < 17000, "flash %d at %.4f s, wants %.4f (within half a frame)", i, flashes[i] / 1e6, want / 1e6);
    }

    /* seek back to 2.4 s: the decoding starts at or before it (a keyframe), and the
       flashes and beeps at 2.5 and 3.5 s come again, still together */
    CHECK(d.seek && d.flush, "the decoder can seek");
    CHECK(d.seek(d.self, 2400000) == 0, "seek to 2.4 s");
    d.flush(d.self, HXU_MEDIA_AUDIO);
    d.flush(d.self, HXU_MEDIA_VIDEO);
    nb = nf = 0; bright = 0; last_loud = -1000000; last_v = -1; frames_seen = 0; apos = -1;
    int64_t first_v = -1, first_a = -1;
    while ((k = d.read(d.self, &p)) > 0) {
        if (k == HXU_MEDIA_AUDIO) { d.audio(d.self, p, on_pcm, NULL); if (first_a < 0) first_a = apos; }
        else { d.video(d.self, p, on_pic, &d.info); if (first_v < 0 && frames_seen) first_v = last_v; }
        d.packet_free(d.self, p);
    }
    CHECK(first_v >= 0 && first_v <= 2400000, "pictures start at or before the target: %lld", (long long)first_v);
    int got = 0;
    for (int i = 0; i < nb; i++) for (int j = 0; j < nf; j++)
        if (beeps[i] > 2400000 && llabs(beeps[i] - flashes[j]) < 17000) got++;
    CHECK(got == 2, "after the seek, the beeps at 2.5 and 3.5 s meet their flashes (%d of 2; %d beeps, %d flashes)", got, nb, nf);
    d.close(d.self);
    printf(fails ? "ffmpeg (%s%s): %d of %d FAILED\n" : "ffmpeg (%s%s): %d checks ok\n", rgba ? "rgba" : "yuv",
           packs ? ", packs" : "", fails ? fails : checks, checks);
    return fails != 0;
}
