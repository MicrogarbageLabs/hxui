/* ============================================================
 *  hxu_ffmpeg.h -- an hxu_media decoder made of FFmpeg.
 *
 *  The only code in hxui that includes FFmpeg's headers or links its
 *  libraries: compile media/hxu_ffmpeg.c with them and link
 *  -lavformat -lavcodec -lswresample -lswscale -lavutil (the .so files on
 *  Linux, FFmpeg's shared build on Windows). Anything FFmpeg opens works:
 *  files, http(s), rtsp, hls, ...
 *
 *  With hxu_ffmpeg_opts.packs, FFmpeg only opens and demuxes: decoding is
 *  done by codec packs (media/hxc_pack.h; compile media/hxc_load.c too),
 *  loaded from that folder as streams need them. A codec no pack has is
 *  left out, with the reason on stderr.
 *
 *      hxu_media_decoder dec;
 *      if (hxu_ffmpeg_open(&dec, "movie.mkv", NULL) == 0)
 *          player = hxu_media_open(ui, &dec, &(hxu_media_desc){ .mix = mix, .out = out });
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HXU_FFMPEG_H
#define HXU_FFMPEG_H

#include "hxu_media.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int max_width, max_height;   /* scale pictures down to fit; 0 = as they are */
    int no_audio, no_video;      /* leave a stream out */
    int threads;                 /* video decoding threads; 0 = FFmpeg picks */
    int rgba;                    /* pictures as RGBA, converted here, instead of YUV for the shader */
    const char *packs;           /* decode through the codec packs in this folder; NULL = libavcodec's decoders */
    int gpu;                     /* packs mode: hxu_gpu_pictures(ui), to let pictures a hardware pack decodes
                                    stay on the GPU and be drawn from there (zero-copy); 0 = copy them */
} hxu_ffmpeg_opts;

/* Open url and fill dec. 0, or -1 with the reason on stderr. */
int hxu_ffmpeg_open(hxu_media_decoder *dec, const char *url, const hxu_ffmpeg_opts *o);

#ifdef __cplusplus
}
#endif
#endif
