/* ============================================================
 *  hxc_pack.h -- codec packs: decoders in small libraries, loaded when a
 *  stream needs them.
 *
 *  A pack is a shared library (.so / .dll) holding a few decoders, with its
 *  own private copy of whatever it is built from (packs/ builds them from a
 *  trimmed FFmpeg). It exports one symbol, hxc_pack, which hands back the
 *  table below. Nothing FFmpeg's crosses this line: packets go in as bytes,
 *  pictures come out as 8-bit I420 planes and sound as interleaved int16,
 *  so a pack can be built from any FFmpeg version -- or from something else
 *  entirely, such as a board's hardware decoder.
 *
 *  Packs are ordered by how much they are needed (packs/README.md):
 *    1 basic      H.264, AAC, MP3, FLAC, PCM
 *    2 web        VP8, VP9, Opus, Vorbis
 *    3 broadcast  MPEG-1/2, MPEG-4 part 2, H.263, MP2, AC-3/E-AC-3
 *    4 modern     HEVC, AV1
 *    5 legacy     the rest
 *  and per platform a hardware pack, hxc_hw: H.264, HEVC, VP9 and AV1 on the
 *  GPU's decoder (VAAPI or NVDEC on Linux, D3D11VA or NVDEC on Windows),
 *  pictures copied back to memory; on a stream the GPU can't take, or with
 *  no GPU decoder at all, the same pack decodes in software (AV1 excepted).
 *  On boards, hxc_v4l2 is the hardware pack: the board's own decoder (the
 *  Raspberry Pi's) through Linux's V4L2, with no FFmpeg in it.
 *
 *  Codecs are named as FFmpeg names them ("h264", "aac", "mp3", ...).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HXC_PACK_H
#define HXC_PACK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HXC_ABI 3
#define HXC_NOPTS INT64_MIN    /* a time that isn't known */

enum { HXC_VIDEO = 1, HXC_AUDIO = 2 };
/* colour of a picture: a matrix, | HXC_FULL_RANGE */
enum { HXC_BT601 = 0, HXC_BT709 = 1, HXC_BT2020 = 2, HXC_FULL_RANGE = 0x100 };
/* what receive returns */
enum { HXC_AGAIN = 0, HXC_FRAME = 1, HXC_END = -1, HXC_ERROR = -2 };

typedef struct {
    const char *codec;          /* FFmpeg's name for it */
    int         kind;           /* HXC_VIDEO or HXC_AUDIO */
    const void *extra;          /* codec setup from the container (avcC, esds, ...) */
    size_t      extra_size;
    int         width, height;  /* video, if the container says */
    int         rate, channels; /* audio, if the container says */
    int         block_align, bits;   /* audio: for PCM and the like */
    int         threads;        /* video: decoding threads; 0 = the pack picks, 1 = none */
    int         gpu;            /* video: HXC_GPU_* kinds the caller can draw straight from the GPU */
} hxc_params;

/* A picture left on the GPU (zero-copy), when hxc_params.gpu allows and the
 * pack can: two planes, Y and then U and V interleaved at half size (NV12,
 * or P010 for 10-bit), each a Linux DMA-BUF. The caller owns it and must
 * call release once it's no longer drawn (any thread): until then the
 * decoder won't reuse its memory. */
enum { HXC_GPU_DMABUF = 1 };
typedef struct hxc_gpu {
    int type;                   /* HXC_GPU_DMABUF */
    int width, height, color;   /* shown size (the planes may be padded); HXC_BT* | HXC_FULL_RANGE */
    int nplanes;                /* 2 */
    struct {
        int      fd;
        uint32_t fourcc;        /* DRM format: R8 then GR88, or R16 then GR1616 */
        uint32_t offset, pitch;
        uint64_t modifier;      /* DRM format modifier */
    } plane[2];
    void (*release)(struct hxc_gpu *g);
} hxc_gpu;

/* a packet: what the container gave, as it gave it */
typedef struct {
    const void *data;
    size_t      size;
    int64_t     pts;            /* microseconds (may be negative); HXC_NOPTS if unknown */
    int         keyframe;
    /* audio: samples to drop from the start and the end of what this packet
     * decodes to -- the encoder's priming and padding, which the container
     * says (an MP4 edit list, an MP3's gapless header). Without them sound
     * starts late by that much: 1024 samples for AAC, ~1100 for LAME MP3. */
    int         skip_start, skip_end;
} hxc_packet;

typedef struct {
    int64_t pts;                /* microseconds, from the packet's; HXC_NOPTS if unknown */
    /* video: 8-bit I420 */
    int            width, height, color;
    const uint8_t *planes[3];
    int            strides[3];
    /* audio: interleaved int16, 1 or 2 channels (more are mixed down) */
    int            rate, channels, frames;
    const int16_t *pcm;
    /* video, instead of planes: a picture left on the GPU, now the caller's */
    hxc_gpu       *gpu;
} hxc_frame;

typedef struct hxc_decoder hxc_decoder;

typedef struct {
    int                abi;        /* HXC_ABI */
    const char        *name;       /* "basic", ... */
    const char *const *codecs;     /* what it decodes; NULL ends the list */
    /* NULL on failure, with the reason in err */
    hxc_decoder *(*open)(const hxc_params *p, char *err, size_t err_size);
    /* one packet; NULL drains what is held back. Call receive until
     * HXC_AGAIN before sending the next. 0, or HXC_ERROR */
    int  (*send)(hxc_decoder *d, const hxc_packet *p);
    /* HXC_FRAME into f (valid until the next call), HXC_AGAIN for more
     * packets, HXC_END once drained, HXC_ERROR */
    int  (*receive)(hxc_decoder *d, hxc_frame *f);
    void (*flush)(hxc_decoder *d);  /* forget what is held back, e.g. after a seek */
    void (*close)(hxc_decoder *d);
    /* what it decodes with: "software", or the hardware's API ("vaapi",
     * "cuda", "d3d11va"); settled once the first picture is out */
    const char *(*backend)(hxc_decoder *d);
} hxc_pack_api;

typedef const hxc_pack_api *(*hxc_pack_fn)(void);
#define HXC_PACK_SYMBOL "hxc_pack"

/* ---- loading them (media/hxc_load.c) --------------------------------------
 * dir holds the packs and packs.txt, the master list: one line a codec
 * and pack, "h264 hxc_basic", '#' for comments. A codec may have several
 * lines: they are tried in order, so the hardware pack goes first and a
 * software one after it, for when the hardware's pack won't load (no
 * libva, say) or won't open. The library file is the name plus .so or
 * .dll. A pack loads once and stays until hxc_unload_all; several decoders
 * can come from it at once.
 *
 *      const hxc_pack_api *api;
 *      hxc_decoder *d = hxc_open("packs", &params, &api, err, sizeof err);
 *      ... api->send(d, ...) ... api->close(d);
 */
hxc_decoder *hxc_open(const char *dir, const hxc_params *p, const hxc_pack_api **api, char *err, size_t err_size);
/* the first pack listed for codec that loads */
const hxc_pack_api *hxc_find(const char *dir, const char *codec, char *err, size_t err_size);
/* a pack by its file name (no extension), not through the list */
const hxc_pack_api *hxc_load(const char *dir, const char *file, char *err, size_t err_size);
void hxc_unload_all(void);

#ifdef __cplusplus
}
#endif
#endif
