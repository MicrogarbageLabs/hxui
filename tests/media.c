/* tests/media.c -- hxu_media with a made-up decoder: a tone in 20 ms packets
 * and 25 fps frames, played through hxmix on its timer output (no device).
 * Checks the picture keeps to the sound, several players at once, a player
 * the mixer has no lane left for (wall time), video alone, sound alone,
 * closing mid-play, and a decoder error. */
#define _POSIX_C_SOURCE 200809L
#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "media"
#include "check.h"
#include "hxu_media.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static hxmix *g_mix;              /* for watching lane 0's underruns */
static int64_t g_dry_at = -1;     /* the earliest clock at which lane 0 ran dry */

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
    _Atomic int slow;              /* pictures still to decode slowly (from a keyframe, after a seek) */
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
    if (((fake *)self)->slow > 0) { ((fake *)self)->slow--; nap(30); }
    fake *f = self;
    uint8_t px[VW * VH * 4 + 8];
    memset(px, p->index & 255, sizeof px);
    const uint8_t *pl[3] = { px, px + VW * VH, px + VW * VH + VW * VH / 4 };
    const int st[3] = { f->yuv ? VW : VW * 4, VW / 2, VW / 2 };
    emit(ctx, pl, st, (int64_t)p->index * 1000000 / FPS);
    return 0;
}

static void f_free(void *self, void *packet) { (void)self; free(packet); }

/* seeking lands on the "keyframe" at or before the target: every half second */
static int f_seek(void *self, int64_t us) {
    fake *f = self;
    int64_t key = us / 500000 * 500000;
    f->na = (int)(key * RATE / 1000000 / APKT);
    f->nv = (int)(key * FPS / 1000000);
    f->slow = 8;                   /* 30 ms each: the sound mustn't run ahead meanwhile */
    return 0;
}
static void f_flush(void *self, int kind) { (void)self; (void)kind; }
static void f_close(void *self) { free(self); }

static hxu_media_decoder fake_dec(int audio, int video, int ms) {
    fake *f = calloc(1, sizeof *f);
    f->audio = audio; f->video = video; f->ms = ms;
    hxu_media_decoder d = { f, { .rate = audio ? RATE : 0, .channels = (uint8_t)(audio ? 2 : 0), .width = video ? VW : 0, .height = video ? VH : 0, .duration_us = ms * 1000 },
                            f_read, f_audio, f_video, f_free, NULL, f_close, f_seek, f_flush };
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

/* ---- pause and seek ------------------------------------------------------------------ */
typedef struct { int pictures; int64_t first_pic, worst_lag, worst_lead, lo, hi; } watch;

/* update for ms, the way a frame loop would; note the first new picture and how well later ones keep time */
static void pump(hxu_media *m, int ms, watch *w) {
    memset(w, 0, sizeof *w);
    w->first_pic = -1; w->lo = INT64_MAX; w->hi = INT64_MIN;
    uint64_t t0 = now_us();
    while (now_us() - t0 < (uint64_t)ms * 1000) {
        if (hxu_media_update(m)) {
            int64_t c = hxu_media_clock(m), p = hxu_media_picture_time(m);
            if (w->pictures++ == 0) w->first_pic = p;
            else {
                if (c - p > w->worst_lag) w->worst_lag = c - p;
                if (p - c > w->worst_lead) w->worst_lead = p - c;
            }
        }
        int64_t c = hxu_media_clock(m);
        if (c < w->lo) w->lo = c;
        if (c > w->hi) w->hi = c;
        nap(4);
    }
}

static int wait_end(hxu_media *m, int ms) {
    uint64_t t0 = now_us();
    while (now_us() - t0 < (uint64_t)ms * 1000) { hxu_media_update(m); int e = hxu_media_ended(m); if (e) return e; nap(4); }
    return 0;
}

/* ---- the rig: a UI, a mixer with three lanes, its timer output ----------------------------- */
static hxu *ui;
static hxmix *mix;
static hxm_out *out;

static void rig_open(void) {
    ui = hxu_open(&(hxu_desc){ .title = "media", .width = HXU_DP(320), .height = HXU_DP(240) });
    hxm_config cfg;
    hxm_config_default(&cfg, RATE);
    cfg.streams = 3;
    mix = hxm_create(&cfg);
    out = mix ? hxm_out_start(mix, 0) : NULL;
}
static int rig(void) {
    rig_open();
    SETUP(ui && mix && out, "set up");
    return 1;
}
static void rig_close(void) {
    if (out) hxm_out_stop(out);
    if (mix) hxm_destroy(mix);
    if (ui) hxu_close(ui);
    ui = NULL; mix = NULL; out = NULL;
}

HXTEST(sets_up) {
    rig_open();
    CHECK(ui && mix && out, "set up");
    rig_close();
}

/* pause: the clock and the picture stop; resuming carries on from there */
HXTEST(pause_and_resume) {
    rig();
    watch w;
    {
        hxu_media_decoder d = fake_dec(1, 1, 1000);
        hxu_media *m = hxu_media_open(ui, &d, &(hxu_media_desc){ .mix = mix, .out = out });
        pump(m, 300, &w);
        hxu_media_pause(m, 1);
        CHECK(hxu_media_paused(m), "paused");
        nap(30);                                      /* the device's queue drains */
        hxu_media_update(m);                          /* a picture already due at the pause (a slow loop) */
        int64_t c0 = hxu_media_clock(m);
        pump(m, 400, &w);
        CHECK(w.hi - w.lo < 2000 && w.pictures == 0, "paused: the clock holds (%lld us) and no pictures (%d)",
              (long long)(w.hi - w.lo), w.pictures);
        CHECK(c0 > 200000 && c0 < 400000, "it paused where it was: %lld", (long long)c0);
        hxu_media_pause(m, 0);
        uint64_t t = now_us();
        pump(m, 150, &w);
        CHECK(w.lo >= c0 - 2000 && w.lo < c0 + 60000, "resumed from where it paused: %lld after %lld", (long long)w.lo, (long long)c0);
        CHECK(w.worst_lag < 50000 && w.worst_lead <= 0, "in sync after resuming: lag %lld lead %lld",
              (long long)w.worst_lag, (long long)w.worst_lead);
        CHECK(wait_end(m, 3000) == 1, "ends after a pause");
        double left = (now_us() - t) / 1e6;
        CHECK(left > 0.55 && left < 0.95, "the rest took its length: %.2f s for %.2f", left, (1000000 - c0) / 1e6);
        hxu_media_close(m);
    }
    rig_close();
}

/* seek forward while playing: lands exactly, then plays in sync and ends on time; after the end,
   while paused, and 25 at once */
HXTEST(seeking) {
    rig();
    watch w;
    {
        hxu_media_decoder d = fake_dec(1, 1, 4000);
        hxu_media *m = hxu_media_open(ui, &d, &(hxu_media_desc){ .mix = mix, .out = out });
        pump(m, 200, &w);
        uint64_t t = now_us();
        CHECK(hxu_media_seek(m, 2230000) == 0, "seek accepted");
        pump(m, 300, &w);
        CHECK(w.first_pic >= 2230000 - 50000 && w.first_pic <= 2230000, "the first picture is the one at the target: %lld",
              (long long)w.first_pic);
        CHECK(w.lo >= 2230000 - 1000 && w.hi < 2230000 + 360000, "the clock starts at the target: %lld..%lld",
              (long long)w.lo, (long long)w.hi);
        CHECK(w.worst_lag < 50000 && w.worst_lead <= 0, "in sync after the seek: lag %lld lead %lld",
              (long long)w.worst_lag, (long long)w.worst_lead);
        CHECK(wait_end(m, 4000) == 1, "ends after a seek");
        double took = (now_us() - t) / 1e6;
        CHECK(took > 1.65 && took < 2.2, "from the seek to the end: %.2f s for 1.77 s of clip", took);
        CHECK(hxm_stream_underruns(mix, 0) <= 255, "-");
        /* after the end, seek back: it plays again */
        CHECK(hxu_media_seek(m, 3500000) == 0 && !hxu_media_ended(m), "seek after the end: not ended");
        t = now_us();
        CHECK(wait_end(m, 3000) == 1, "plays to the end again");
        took = (now_us() - t) / 1e6;
        CHECK(took > 0.4 && took < 0.9, "half a second of it: %.2f s", took);
        /* seek while paused: the picture there shows, the clock sits at the target, no sound moves */
        hxu_media_pause(m, 1);
        hxu_media_seek(m, 1010000);
        pump(m, 300, &w);
        CHECK(w.pictures == 1 && w.first_pic >= 960000 && w.first_pic <= 1010000, "paused seek shows one picture: %d at %lld",
              w.pictures, (long long)w.first_pic);
        CHECK(w.lo == 1010000 && w.hi == 1010000, "and the clock sits at the target: %lld..%lld", (long long)w.lo, (long long)w.hi);
        hxu_media_pause(m, 0);
        pump(m, 300, &w);
        CHECK(w.lo >= 1009000 && w.hi > 1200000 && w.hi < 1400000, "then plays on from there: %lld..%lld", (long long)w.lo, (long long)w.hi);
        CHECK(w.worst_lag < 50000 && w.worst_lead <= 0, "in sync: lag %lld lead %lld", (long long)w.worst_lag, (long long)w.worst_lead);
        /* a burst of seeks, back and forth, faster than anything can decode: still lands on the last */
        for (int i = 0; i < 25; i++) { hxu_media_seek(m, (int64_t)(i * 7919 % 37) * 100000); hxu_media_update(m); nap(i % 3); }
        hxu_media_seek(m, 2600000);
        pump(m, 300, &w);
        CHECK(w.first_pic >= 2550000 && w.first_pic <= 2600000 && w.lo >= 2599000 && w.hi < 2600000 + 360000,
              "after 25 quick seeks it lands on the last: picture %lld, clock %lld..%lld", (long long)w.first_pic,
              (long long)w.lo, (long long)w.hi);
        hxu_media_close(m);
    }
    rig_close();
}

/* pictures alone: seeking and pausing on wall time */
HXTEST(video_alone_seeks_and_pauses) {
    rig();
    watch w;
    {
        hxu_media_decoder d = fake_dec(0, 1, 3000);
        hxu_media *m = hxu_media_open(ui, &d, &(hxu_media_desc){ .mix = mix, .out = out });
        pump(m, 100, &w);
        hxu_media_seek(m, 1500000);
        pump(m, 200, &w);
        CHECK(w.first_pic >= 1450000 && w.first_pic <= 1500000 && w.lo >= 1500000 && w.hi < 1500000 + 260000,
              "video alone: seek lands (picture %lld, clock %lld..%lld)", (long long)w.first_pic, (long long)w.lo, (long long)w.hi);
        hxu_media_pause(m, 1);
        pump(m, 200, &w);
        CHECK(w.hi == w.lo && w.pictures == 0, "video alone: paused holds");
        hxu_media_pause(m, 0);
        CHECK(wait_end(m, 3000) == 1, "video alone: ends");
        hxu_media_close(m);
    }
    rig_close();
}

/* a decoder that can't seek says so */
HXTEST(no_seek_in_the_decoder) {
    rig();
    {
        hxu_media_decoder d = fake_dec(1, 1, 300);
        d.seek = NULL;
        hxu_media *m = hxu_media_open(ui, &d, &(hxu_media_desc){ .mix = mix, .out = out });
        CHECK(hxu_media_seek(m, 100000) == -1, "no seek in the decoder: -1");
        hxu_media_close(m);
    }
    rig_close();
}

/* one player, sound and pictures, 1.2 s */
HXTEST(one_player_keeps_to_the_sound) {
    rig();
    g_mix = mix;
    g_dry_at = -1;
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
    rig_close();
}

/* four at once: three get the mixer's lanes, the fourth plays its pictures on wall time */
HXTEST(four_players_three_lanes) {
    rig();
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
    rig_close();
}

/* pictures alone, on wall time, as YUV this time */
HXTEST(video_alone_as_yuv) {
    rig();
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
    rig_close();
}

/* sound alone: no picture, still ends when it's been heard */
HXTEST(sound_alone) {
    rig();
    {
        hxu_media_decoder d = fake_dec(1, 0, 500);
        hxu_media *m = hxu_media_open(ui, &d, &(hxu_media_desc){ .mix = mix, .out = out });
        CHECK(m && !hxu_media_image(m), "sound alone: no picture");
        run r;
        play(&m, 1, &r, 3000);
        CHECK(r.ended == 1 && r.took_us > 400000 && r.took_us < 900000, "sound alone: ends after %.2f s", r.took_us / 1e6);
        hxu_media_close(m);
    }
    rig_close();
}

/* closed while playing: returns at once and frees everything (ASan checks) */
HXTEST(closed_mid_play) {
    rig();
    {
        hxu_media_decoder d = fake_dec(1, 1, 5000);
        hxu_media *m = hxu_media_open(ui, &d, &(hxu_media_desc){ .mix = mix, .out = out });
        run r;
        play(&m, 1, &r, 300);
        uint64_t t = now_us();
        hxu_media_close(m);
        CHECK(now_us() - t < 200000, "close mid-play takes %.0f ms", (now_us() - t) / 1e3);
    }
    rig_close();
}

/* a decoder error ends it with -1 */
HXTEST(a_decoder_error_ends_it) {
    rig();
    {
        hxu_media_decoder d = fake_dec(1, 1, 5000);
        ((fake *)d.self)->fail_at = 20;
        hxu_media *m = hxu_media_open(ui, &d, &(hxu_media_desc){ .mix = mix, .out = out });
        run r;
        play(&m, 1, &r, 3000);
        CHECK(r.ended == -1, "a read error ends it with -1 (%d)", r.ended);
        hxu_media_close(m);
    }

    rig_close();
}

HXTESTS_MAIN()
