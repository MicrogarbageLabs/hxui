/* tests/media.c -- hxu_media with a made-up decoder: a tone in 20 ms packets
 * and 25 fps frames, played through hxmix on its timer output (no device).
 * Checks the picture keeps to the sound, several players at once, a player
 * the mixer has no lane left for (wall time), video alone, sound alone,
 * closing mid-play, and a decoder error. */
#define _POSIX_C_SOURCE 200809L
#include "hxu_media.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int fails, checks;
static hxmix *g_mix;              /* for watching lane 0's underruns */
static int64_t g_dry_at = -1;     /* the earliest clock at which lane 0 ran dry */
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint64_t now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}
static void nap(int ms) { struct timespec t = { 0, ms * 1000000L }; nanosleep(&t, NULL); }

/* ---- the made-up decoder ------------------------------------------------------- */
#define RATE   48000
#define APKT   960                 /* 20 ms */
#define FPS    25
#define VW     16
#define VH     8

typedef struct { int kind, index; } pkt;
typedef struct {
    int audio, video;              /* streams it has */
    int ms;                        /* length */
    int na, nv;                    /* packets read so far */
    int fail_at;                   /* read returns an error after this many packets; 0 never */
    int yuv;                       /* pictures as I420 */
} fake;

static int f_read(void *self, void **out) {
    fake *f = self;
    if (f->fail_at && f->na + f->nv >= f->fail_at) return HXU_MEDIA_ERROR;
    int64_t at = f->audio ? (int64_t)f->na * APKT * 1000000 / RATE : INT64_MAX;
    int64_t vt = f->video ? (int64_t)f->nv * 1000000 / FPS : INT64_MAX;
    int end_us = f->ms * 1000;
    if (at >= end_us && vt >= end_us) return HXU_MEDIA_END;
    pkt *p = malloc(sizeof *p);
    if (at <= vt) { p->kind = HXU_MEDIA_AUDIO; p->index = f->na++; }
    else { p->kind = HXU_MEDIA_VIDEO; p->index = f->nv++; }
    *out = p;
    return p->kind;
}

static int f_audio(void *self, void *packet, hxu_media_pcm_fn emit, void *ctx) {
    (void)self;
    pkt *p = packet;
    int16_t pcm[APKT * 2];
    for (int i = 0; i < APKT; i++) {
        double t = (double)(p->index * APKT + i) / RATE;
        pcm[2 * i] = pcm[2 * i + 1] = (int16_t)(3000 * sin(t * 440 * 6.2831853));
    }
    emit(ctx, pcm, APKT, (int64_t)p->index * APKT * 1000000 / RATE);
    return 0;
}

static int f_video(void *self, void *packet, hxu_media_pic_fn emit, void *ctx) {
    pkt *p = packet;
    fake *f = self;
    uint8_t px[VW * VH * 4 + 8];
    memset(px, p->index & 255, sizeof px);
    const uint8_t *pl[3] = { px, px + VW * VH, px + VW * VH + VW * VH / 4 };
    const int st[3] = { f->yuv ? VW : VW * 4, VW / 2, VW / 2 };
    emit(ctx, pl, st, (int64_t)p->index * 1000000 / FPS);
    return 0;
}

static void f_free(void *self, void *packet) { (void)self; free(packet); }
static void f_close(void *self) { free(self); }

static hxu_media_decoder fake_dec(int audio, int video, int ms) {
    fake *f = calloc(1, sizeof *f);
    f->audio = audio; f->video = video; f->ms = ms;
    hxu_media_decoder d = { f, { .rate = audio ? RATE : 0, .channels = (uint8_t)(audio ? 2 : 0), .width = video ? VW : 0, .height = video ? VH : 0, .duration_us = ms * 1000 },
                            f_read, f_audio, f_video, f_free, NULL, f_close };
    return d;
}

/* ---- playing ------------------------------------------------------------------------ */
typedef struct { int pictures; int64_t worst_lag, worst_lead, last_clock; int backwards; uint64_t took_us; int ended; } run;

/* plays them all until they end (or `ms`), the way a UI frame loop would */
static void play(hxu_media **ms, int n, run *r, int limit_ms) {
    memset(r, 0, sizeof *r * (size_t)n);
    uint64_t t0 = now_us();
    for (;;) {
        int all = 1;
        for (int i = 0; i < n; i++) {
            if (r[i].ended) continue;
            if (hxu_media_update(ms[i])) {
                r[i].pictures++;
                int64_t c = hxu_media_clock(ms[i]), p = hxu_media_picture_time(ms[i]);
                if (r[i].pictures > 1) {                  /* the first shows at once, as a poster */
                    if (c - p > r[i].worst_lag) r[i].worst_lag = c - p;
                    if (p - c > r[i].worst_lead) r[i].worst_lead = p - c;
                }
            }
            int64_t c = hxu_media_clock(ms[i]);
            if (n == 1 && g_mix && hxm_stream_underruns(g_mix, 0) && g_dry_at < 0) g_dry_at = c;
            if (c < r[i].last_clock) r[i].backwards++;
            r[i].last_clock = c;
            int e = hxu_media_ended(ms[i]);
            if (e) { r[i].ended = e; r[i].took_us = now_us() - t0; } else all = 0;
        }
        if (all || now_us() - t0 > (uint64_t)limit_ms * 1000) break;
        nap(4);                                           /* ~250 updates a second */
    }
}

int main(void) {
    hxu *ui = hxu_open(&(hxu_desc){ .title = "media", .width = HXU_DP(320), .height = HXU_DP(240) });
    hxm_config cfg;
    hxm_config_default(&cfg, RATE);
    cfg.streams = 3;
    hxmix *mix = hxm_create(&cfg);
    hxm_out *out = hxm_out_start(mix, 0);
    g_mix = mix;
    CHECK(ui && mix && out, "set up");

    /* one player, sound and pictures, 1.2 s */
    {
        hxu_media_decoder d = fake_dec(1, 1, 1200);
        hxu_media *m = hxu_media_open(ui, &d, &(hxu_media_desc){ .mix = mix, .out = out });
        CHECK(m && hxu_media_image(m), "opened with a picture");
        run r;
        play(&m, 1, &r, 4000);
        CHECK(r.ended == 1, "it ends (%d)", r.ended);
        CHECK(r.took_us > 1100000 && r.took_us < 1700000, "in about its length: %.2f s", r.took_us / 1e6);
        CHECK(r.pictures >= 28, "nearly every picture shown: %d of 30, %u dropped", r.pictures, hxu_media_dropped(m));
        CHECK(r.worst_lag < 50000, "a picture is never shown late by more than a frame and a poll: %lld us",
              (long long)r.worst_lag);
        CHECK(r.worst_lead <= 0, "nor before its time: %lld us", (long long)r.worst_lead);
        CHECK(r.backwards == 0, "the clock never runs backwards (%d)", r.backwards);
        CHECK(g_dry_at < 0 || g_dry_at >= 1180000, "the sound only runs dry at its end: at %lld us", (long long)g_dry_at);
        g_mix = NULL;
        hxu_media_close(m);
    }

    /* four at once: three get the mixer's lanes, the fourth plays its pictures on wall time */
    {
        hxu_media *m[4];
        int lens[4] = { 800, 1000, 600, 700 };
        for (int i = 0; i < 4; i++) {
            hxu_media_decoder d = fake_dec(1, 1, lens[i]);
            m[i] = hxu_media_open(ui, &d, &(hxu_media_desc){ .mix = mix, .out = out, .pan = (int8_t)(i * 40 - 60) });
        }
        CHECK(m[0] && m[1] && m[2] && m[3], "four open");
        run r[4];
        play(m, 4, r, 4000);
        for (int i = 0; i < 4; i++) {
            CHECK(r[i].ended == 1, "player %d ends", i);
            CHECK(r[i].took_us > (uint64_t)lens[i] * 900 && r[i].took_us < (uint64_t)lens[i] * 1000 + 500000,
                  "player %d in about its length: %.2f s for %d ms", i, r[i].took_us / 1e6, lens[i]);
            CHECK(r[i].worst_lag < 50000 && r[i].worst_lead <= 0 && r[i].backwards == 0,
                  "player %d in sync: lag %lld, lead %lld, backwards %d", i, (long long)r[i].worst_lag,
                  (long long)r[i].worst_lead, r[i].backwards);
        }
        for (int i = 0; i < 4; i++) hxu_media_close(m[i]);
    }

    /* pictures alone, on wall time, as YUV this time */
    {
        hxu_media_decoder d = fake_dec(0, 1, 600);
        ((fake *)d.self)->yuv = 1;
        d.info.format = HXU_MEDIA_I420;
        hxu_media *m = hxu_media_open(ui, &d, &(hxu_media_desc){ .mix = mix, .out = out });
        run r;
        play(&m, 1, &r, 3000);
        CHECK(r.ended == 1 && r.took_us > 500000 && r.took_us < 900000, "video alone: ends after %.2f s", r.took_us / 1e6);
        CHECK(r.pictures >= 14 && r.worst_lag < 50000, "video alone: %d pictures, lag %lld", r.pictures, (long long)r.worst_lag);
        hxu_media_close(m);
    }

    /* sound alone: no picture, still ends when it's been heard */
    {
        hxu_media_decoder d = fake_dec(1, 0, 500);
        hxu_media *m = hxu_media_open(ui, &d, &(hxu_media_desc){ .mix = mix, .out = out });
        CHECK(m && !hxu_media_image(m), "sound alone: no picture");
        run r;
        play(&m, 1, &r, 3000);
        CHECK(r.ended == 1 && r.took_us > 400000 && r.took_us < 900000, "sound alone: ends after %.2f s", r.took_us / 1e6);
        hxu_media_close(m);
    }

    /* closed while playing: returns at once and frees everything (ASan checks) */
    {
        hxu_media_decoder d = fake_dec(1, 1, 5000);
        hxu_media *m = hxu_media_open(ui, &d, &(hxu_media_desc){ .mix = mix, .out = out });
        run r;
        play(&m, 1, &r, 300);
        uint64_t t = now_us();
        hxu_media_close(m);
        CHECK(now_us() - t < 200000, "close mid-play takes %.0f ms", (now_us() - t) / 1e3);
    }

    /* a decoder error ends it with -1 */
    {
        hxu_media_decoder d = fake_dec(1, 1, 5000);
        ((fake *)d.self)->fail_at = 20;
        hxu_media *m = hxu_media_open(ui, &d, &(hxu_media_desc){ .mix = mix, .out = out });
        run r;
        play(&m, 1, &r, 3000);
        CHECK(r.ended == -1, "a read error ends it with -1 (%d)", r.ended);
        hxu_media_close(m);
    }

    hxm_out_stop(out);
    hxm_destroy(mix);
    hxu_close(ui);
    printf(fails ? "media: %d of %d FAILED\n" : "media: %d checks ok\n", fails ? fails : checks, checks);
    return fails != 0;
}
