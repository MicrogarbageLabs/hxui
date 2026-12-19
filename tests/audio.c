/* tests/audio.c -- hxu_audio: the UI's mixer on hxmix's timer output (no
 * device). Opening, sounds from WAV bytes that play, a player taking the UI's
 * mixer by default (or not, when silent), closing with the UI. ASan checks
 * nothing is left behind. */
#define _POSIX_C_SOURCE 200809L
#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "audio"
#include "check.h"
#include "hxu_audio.h"
#include "hxu_media.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void nap(int ms) { struct timespec t = { 0, ms * 1000000L }; nanosleep(&t, NULL); }

/* a 16-bit mono WAV of n frames at 48 kHz, built here */
static uint8_t wav[44 + 2 * 48000];
static size_t make_wav(int n) {
    uint8_t *p = wav;
    uint32_t data = (uint32_t)n * 2, riff = 36 + data, rate = 48000, bps = 96000, f16 = 16;
    uint16_t pcm = 1, ch = 1, align = 2, bits = 16;
    memcpy(p, "RIFF", 4); memcpy(p + 4, &riff, 4); memcpy(p + 8, "WAVEfmt ", 8);
    memcpy(p + 16, &f16, 4); memcpy(p + 20, &pcm, 2); memcpy(p + 22, &ch, 2); memcpy(p + 24, &rate, 4);
    memcpy(p + 28, &bps, 4); memcpy(p + 32, &align, 2); memcpy(p + 34, &bits, 2);
    memcpy(p + 36, "data", 4); memcpy(p + 40, &data, 4);
    for (int i = 0; i < n; i++) { int16_t v = (int16_t)(i % 100 < 50 ? 4000 : -4000); memcpy(p + 44 + 2 * i, &v, 2); }
    return 44 + data;
}

/* a decoder with only sound: 20 ms packets of silence, 0.3 s */
typedef struct { int n; } fake;
static int f_read(void *self, void **pkt) {
    fake *f = self;
    if (f->n >= 15) return HXU_MEDIA_END;
    *pkt = malloc(1);
    f->n++;
    return HXU_MEDIA_AUDIO;
}
static int f_audio(void *self, void *pkt, hxu_media_pcm_fn emit, void *ctx) {
    (void)self; (void)pkt;
    static int16_t pcm[960 * 2];
    emit(ctx, pcm, 960, -1);
    return 0;
}
static void f_free(void *self, void *pkt) { (void)self; free(pkt); }
static void f_close(void *self) { free(self); }
static hxu_media_decoder dec(void) {
    hxu_media_decoder d = { calloc(1, sizeof(fake)), { .rate = 48000, .channels = 2, .duration_us = 300000 },
                            f_read, f_audio, NULL, f_free, NULL, f_close, NULL, NULL };
    return d;
}

static hxu *open_ui(void) {
    hxu *ui = hxu_open(&(hxu_desc){ .title = "audio", .width = HXU_DP(100), .height = HXU_DP(100) });
    SETUP(ui != NULL, "hxu_open failed");
    return ui;
}

/* a UI with its mixer at 48 kHz, two lanes */
static hxu *open_audio(hxmix **m) {
    hxu *ui = open_ui();
    SETUP(hxu_audio_init(ui, &(hxu_audio_desc){ .rate = 48000, .streams = 2 }) == 0, "hxu_audio_init failed");
    *m = hxu_audio_mixer(ui);
    SETUP(*m != NULL, "no mixer");
    return ui;
}

HXTEST(nothing_before_init) {
    hxu *ui = open_ui();
    CHECK(!hxu_audio_mixer(ui) && hxu_audio_play(ui, 0) == 0 && hxu_audio_wav(ui, wav, 10) == -1,
          "before init: no mixer, and nothing plays");
    hxu_close(ui);
}

HXTEST(init_once) {
    hxu *ui = open_ui();
    CHECK(hxu_audio_init(ui, &(hxu_audio_desc){ .rate = 48000, .streams = 2 }) == 0, "init");
    CHECK(hxu_audio_init(ui, NULL) == -1, "a second init is refused");
    hxmix *m = hxu_audio_mixer(ui);
    CHECK(m && hxu_audio_out(ui) && hxm_rate(m) == 48000, "a mixer at 48 kHz with an output");
    hxu_close(ui);
}

/* a sound from WAV bytes plays: the timer output renders it */
HXTEST(a_wav_plays) {
    hxmix *m;
    hxu *ui = open_audio(&m);
    int snd = hxu_audio_wav(ui, wav, make_wav(24000));
    CHECK(snd >= 0, "a WAV becomes sound %d", snd);
    CHECK(hxu_audio_wav(ui, "RIFF....WAVE", 12) == -1, "a broken one is refused");
    uint32_t f0 = hxm_frames(m);
    CHECK(hxu_audio_play(ui, snd) != 0, "it plays");
    nap(100);
    CHECK(hxm_active_voices(m) == 1, "a voice is on it (%u)", hxm_active_voices(m));
    CHECK(hxm_frames(m) - f0 > 3000, "the output is running: %u frames in 100 ms", hxm_frames(m) - f0);
    nap(500);
    CHECK(hxm_active_voices(m) == 0, "and it ends after its half second (%u)", hxm_active_voices(m));
    hxu_close(ui);
}

/* packed: the WAV's bytes can go at once; it plays from the UI's own, smaller copy */
HXTEST(a_packed_wav_plays) {
    hxmix *m;
    hxu *ui = open_audio(&m);
    size_t n = make_wav(24000);
    uint8_t *copy = malloc(n);
    memcpy(copy, wav, n);
    int ps = hxu_audio_wav_packed(ui, copy, n, 0);
    memset(copy, 0x55, n);                      /* scribble over the original, then let it go */
    free(copy);
    CHECK(ps >= 0, "packed into sound %d", ps);
    CHECK(hxu_audio_play(ui, ps) != 0, "the packed one plays");
    nap(100);
    CHECK(hxm_active_voices(m) == 1, "a voice is on it (%u)", hxm_active_voices(m));
    nap(500);
    CHECK(hxm_active_voices(m) == 0, "and it ends on time (%u)", hxm_active_voices(m));
    CHECK(hxu_audio_wav_packed(ui, wav, make_wav(4800), 1) >= 0, "best effort packs too");
    hxu_close(ui);
}

/* a player takes the UI's mixer by default */
HXTEST(a_player_takes_the_ui_mixer) {
    hxmix *m;
    hxu *ui = open_audio(&m);
    hxu_media_decoder d = dec();
    hxu_media *p = hxu_media_open(ui, &d, NULL);
    int ended = 0;
    for (int i = 0; i < 200 && !(ended = hxu_media_ended(p)); i++) { hxu_media_update(p); nap(5); }
    CHECK(ended == 1, "a player with no mixer given plays on the UI's and ends");
    CHECK(hxm_stream_position(m, 0) >= 14000, "through the UI's lane 0: %u frames", hxm_stream_position(m, 0));
    hxu_media_close(p);
    d = dec();
    p = hxu_media_open(ui, &d, &(hxu_media_desc){ .silent = 1 });
    for (int i = 0; i < 100 && !hxu_media_ended(p); i++) { hxu_media_update(p); nap(5); }
    CHECK(hxu_media_ended(p) == 1, "a silent player runs on wall time");
    hxu_media_close(p);
    hxu_close(ui);
}

/* close and init again; then hxu_close does the closing */
HXTEST(close_and_init_again) {
    hxmix *m;
    hxu *ui = open_audio(&m);
    hxu_audio_close(ui);
    CHECK(!hxu_audio_mixer(ui), "closed");
    CHECK(hxu_audio_init(ui, &(hxu_audio_desc){ .no_echo = 1, .no_reverb = 1 }) == 0, "init again, without effects");
    hxu_audio_play(ui, hxu_audio_wav(ui, wav, make_wav(48000)));
    nap(50);
    hxu_close(ui);                                   /* stops the sound mid-play, frees it all */
}

HXTESTS_MAIN()
