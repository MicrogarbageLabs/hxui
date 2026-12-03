/* ============================================================
 *  hxu_audio.h -- the UI's sound: an hxmix mixer on the system's sound
 *  device, opened with the UI and closed with it.
 *
 *  Optional: compile src/hxu_audio.c with hxmix (src/hxmix.c, src/hxm_wav.c)
 *  and one hxmix output -- out/hxm_out_alsa.c on Linux, out/hxm_out_wasapi.c
 *  on Windows (link -lole32), out/hxm_out_null.c for none -- with hxmix's
 *  include/ on the path. Bare metal gives hxm_render to its sound device
 *  instead and calls hxu_audio_attach.
 *
 *      hxu_audio_init(ui, NULL);
 *      int click = hxu_audio_wav(ui, click_wav, click_wav_size);
 *      ...
 *      hxu_audio_play(ui, click);
 *
 *  Everything else is hxmix's own API on hxu_audio_mixer(ui): pitch, pan,
 *  envelopes, echo, reverb, streams. hxu_media players use this mixer
 *  unless told to be silent.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HXU_AUDIO_H
#define HXU_AUDIO_H

#include "hxui.h"
#include "hxmix.h"
#include "hxmix_out.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t rate;           /* output Hz; 0 = the device's own (so nothing resamples twice) */
    uint16_t voices;         /* 0 = 32 */
    uint16_t streams;        /* stream lanes: each hxu_media with sound takes one; 0 = 8 */
    uint32_t stream_ms;      /* each lane's ring; 0 = 500 (room for a network or SD card stall) */
    uint32_t echo_ms;        /* the longest echo delay; 0 = 340 ms */
    uint8_t  no_echo, no_reverb;   /* leave them out (the reverb's 32 KB, the echo's line) */
    uint32_t period_frames;  /* the device's period; 0 = about 10 ms */
} hxu_audio_desc;

/* Owner thread. 0, or -1 if there's no sound device (the UI then runs silent;
 * hxu_audio_mixer stays NULL) or it was already done. d may be NULL. */
int      hxu_audio_init(hxu *ui, const hxu_audio_desc *d);
/* Owner thread. Stops the sound. hxu_close does it; close hxu_media players first. */
void     hxu_audio_close(hxu *ui);

/* For bare metal or a host with its own sound loop: the UI takes a mixer you
 * render yourself (out NULL) and frees it when it closes if `own` is set. */
int      hxu_audio_attach(hxu *ui, hxmix *m, hxm_out *out, int own);

hxmix   *hxu_audio_mixer(hxu *ui);       /* NULL without sound */
hxm_out *hxu_audio_out(hxu *ui);

/* A sound from a WAV file's bytes (8/16-bit PCM, IMA ADPCM; they must stay
 * valid while it can play), added to the mixer: its number, or -1. */
int      hxu_audio_wav(hxu *ui, const void *bytes, size_t size);
/* The same, kept as IMA ADPCM in memory the UI owns (freed when the audio
 * closes), so the bytes can go at once: PCM is packed as it loads (stereo
 * mixed to mono; effort 0 fast, 1 best -- see hxm_ima_pack), IMA is copied.
 * About a quarter of the memory of 16-bit, for effects. */
int      hxu_audio_wav_packed(hxu *ui, const void *bytes, size_t size, int effort);
/* Play a sound as it is; 0 if it couldn't (no sound, no voice). */
hxm_id   hxu_audio_play(hxu *ui, int sound);

#ifdef __cplusplus
}
#endif
#endif
