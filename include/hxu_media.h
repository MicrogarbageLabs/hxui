/* ============================================================
 *  hxu_media.h -- play audio and video on surfaces, through hxmix.
 *
 *  Optional: compile src/hxu_media.c and src/hxu_audio.c with hxmix (see
 *  hxu_audio.h) to use it. Nothing here decodes anything. A decoder -- yours, or the
 *  FFmpeg adapter in media/ -- turns packets into PCM and RGBA; this file
 *  runs the threads, the queues and the clock:
 *
 *    reader thread   decoder->read: the next packet, into the audio or the
 *                    video queue (may block, e.g. on the network)
 *    audio thread    decoder->audio: PCM into an hxmix stream lane
 *    video thread    decoder->video: frames into a few slots
 *    your thread     hxu_media_update (or a surface from hxu_media_surface)
 *                    shows the frame that is due by the audio clock
 *
 *  The audio being heard is the clock (hxm_stream_position less the
 *  device's queue); without audio, wall time. Each hxu_media is its own
 *  object with its own lane and threads: open as many as the mixer has
 *  stream lanes (hxm_config.streams).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HXU_MEDIA_H
#define HXU_MEDIA_H

#include "hxui.h"
#include "hxmix.h"
#include "hxmix_out.h"

#ifdef __cplusplus
extern "C" {
#endif

/* what decoder->read returns */
enum { HXU_MEDIA_ERROR = -1, HXU_MEDIA_END = 0, HXU_MEDIA_AUDIO = 1, HXU_MEDIA_VIDEO = 2 };

/* the pictures a decoder gives */
enum { HXU_MEDIA_RGBA = 0,  /* one plane, 4 bytes a pixel */
       HXU_MEDIA_I420 = 1   /* YUV 4:2:0: Y, then U and V at half size; converted on the GPU */ };

typedef struct {
    uint32_t rate;          /* audio out of the decoder: Hz */
    uint8_t  channels;      /* 1 or 2, interleaved int16; 0 = no audio */
    int      width, height; /* video out of the decoder; 0 = no video */
    int      format;        /* HXU_MEDIA_RGBA or HXU_MEDIA_I420 */
    int      colorspace;    /* I420: HXU_YUV_* */
    int64_t  duration_us;   /* -1 = unknown (a live stream) */
} hxu_media_info;

typedef void (*hxu_media_pcm_fn)(void *ctx, const int16_t *pcm, int frames, int64_t pts_us);
/* planes[0] for RGBA; Y, U, V for I420. strides in bytes. */
typedef void (*hxu_media_pic_fn)(void *ctx, const uint8_t *const planes[3], const int strides[3], int64_t pts_us);

/* A decoder. read runs on one thread, audio on another, video on a third,
 * all at once, so keep their state apart. pts_us < 0 = carry on from the
 * last one. emit may block until there is room: that's how the queues
 * pace the decoder. */
typedef struct {
    void          *self;
    hxu_media_info info;
    int  (*read)(void *self, void **packet);          /* HXU_MEDIA_AUDIO/VIDEO with a packet, END, ERROR */
    int  (*audio)(void *self, void *packet, hxu_media_pcm_fn emit, void *ctx);   /* 0, or -1 to skip it */
    int  (*video)(void *self, void *packet, hxu_media_pic_fn emit, void *ctx);
    void (*packet_free)(void *self, void *packet);
    void (*abort)(void *self);                        /* optional: make a blocked read return */
    void (*close)(void *self);
    /* optional, for hxu_media_seek. seek runs on the read thread: go to a
     * point at or before us (a keyframe), so the next reads start there.
     * flush runs on the audio or the video thread (kind HXU_MEDIA_AUDIO or
     * _VIDEO) once the seek is done: forget the frames held back. Decoding
     * before the target is dropped for you, so the seek lands exactly. */
    int  (*seek)(void *self, int64_t us);
    void (*flush)(void *self, int kind);
} hxu_media_decoder;

/* From decoder->video, with the ctx it was given, in place of emit: a
 * picture left on the GPU (hxu_gpu_picture; hxui.h). hxu_media takes it
 * and releases it once it has been shown and replaced, or skipped. Only
 * for decoders told the window takes GPU pictures (hxu_gpu_pictures); a
 * decoder can mix them with emit's pictures from memory, frame by frame. */
void hxu_media_emit_gpu(void *ctx, hxu_gpu_picture *p, int64_t pts_us);
/* 1 once the window has turned a GPU picture down (its EGL wouldn't import
 * it): from then on the decoder should emit copies instead, or nothing will
 * show. Any thread. */
int  hxu_media_gpu_refused(void *ctx);

typedef struct {
    hxmix   *mix;           /* NULL = the UI's (hxu_audio_init); without one, silent, video on wall time */
    hxm_out *out;           /* the device's queue for the clock; with mix NULL, the UI's */
    int      silent;        /* no sound even if there's a mixer */
    uint16_t volume;        /* 0 = HXM_UNITY */
    int8_t   pan;
    uint8_t  echo, reverb;  /* sends, 0..15 */
    int      frames;        /* decoded frames held ahead; 0 = 3 */
} hxu_media_desc;

typedef struct hxu_media hxu_media;

/* From the UI's owner thread. Takes the decoder (closes it on failure). */
hxu_media *hxu_media_open(hxu *ui, const hxu_media_decoder *dec, const hxu_media_desc *d);
void       hxu_media_close(hxu_media *m);

/* Owner thread, once a frame: pick up the frame due now. 1 if the picture changed. */
int        hxu_media_update(hxu_media *m);
hxu_image *hxu_media_image(hxu_media *m);          /* the picture; NULL without video */
int64_t    hxu_media_clock(hxu_media *m);          /* the stream time being heard (or shown), us */
int64_t    hxu_media_picture_time(hxu_media *m);   /* the time of the frame on show; -1 before the first */
int        hxu_media_ended(hxu_media *m);          /* 1 when everything has played, -1 on a decoder error */

/* Owner thread. Pausing stops the clock: the sound fades out and holds, the
 * picture stays. Seeking goes to us (clamped at 0): the picture there shows
 * at once, paused or not, and the sound picks up there; -1 if the decoder
 * can't seek. A seek after the end plays again. */
void       hxu_media_pause(hxu_media *m, int paused);
int        hxu_media_paused(hxu_media *m);
int        hxu_media_seek(hxu_media *m, int64_t us);
const hxu_media_info *hxu_media_info_of(const hxu_media *m);
uint32_t   hxu_media_dropped(const hxu_media *m);  /* frames that came too late to show */

enum { HXU_FIT_STRETCH, HXU_FIT_CONTAIN, HXU_FIT_COVER };
/* Draw the picture in r: stretched, letterboxed, or filling r and cropped. */
void hxu_media_draw(hxu_canvas *c, hxu_media *m, hxu_rect r, int fit, hxu_color tint);
/* A child surface that shows m, updating every frame. It uses its user
 * pointer, draw and handler; the media must outlive it. Several surfaces
 * can show one media; `fit` is the media's, so the last one set wins. */
hxu_surface *hxu_media_surface(hxu_surface *parent, const hxu_surface_desc *d, hxu_media *m, int fit);

#ifdef __cplusplus
}
#endif
#endif
