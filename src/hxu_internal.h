/* ============================================================
 *  hxu_internal.h -- what the core, the renderers and the platforms
 *  share. Not part of the public API.
 *
 *  A platform (plat_*.c) owns the window, input, vsync and threads, and
 *  defines `hxu_platform`. A renderer (gfx_*.c) draws quads, images and
 *  render targets; the platform picks one and sets ui->gfx.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HXU_INTERNAL_H
#define HXU_INTERNAL_H

#include "hxui.h"
#include <stdatomic.h>

#ifndef HXU_MALLOC
#include <stdlib.h>
#define HXU_MALLOC(n)  malloc(n)
#define HXU_FREE(p)    free(p)
#endif

/* ---- the renderer ----------------------------------------------------------
 * One primitive: an axis-aligned quad in target pixels, either an
 * anti-aliased rounded rectangle (filled, or stroked if stroke > 0) or an
 * image. Colours are premultiplied. gray 0..1 desaturates and dims. */
typedef struct {
    float x0, y0, x1, y1;
    float radius, stroke;
    float r, g, b, a;
    float gray;
    void *img;               /* NULL: the shape */
    int   mask;              /* img is a coverage mask (text): colour * coverage */
    float u0, v0, u1, v1;
} hxu_quad;

typedef struct hxu_gfx {
    const char *name;
    void  (*begin)(hxu *ui, int w, int h, hxu_color clear);   /* a frame on the screen */
    void  (*end)(hxu *ui);
    void  (*quad)(hxu *ui, const hxu_quad *q);
    void  (*scissor)(hxu *ui, const int *r);                  /* {x, y, w, h} target px, top-left; NULL off */
    void *(*image_new)(hxu *ui, int w, int h, const uint32_t *argb);
    void  (*image_free)(hxu *ui, void *img);
    /* render targets, for HXU_CACHE: begin pushes, end pops back */
    void *(*target_new)(hxu *ui, int w, int h);
    void  (*target_free)(hxu *ui, void *t);
    void  (*target_begin)(hxu *ui, void *t);                  /* cleared to transparent */
    void  (*target_end)(hxu *ui);
    void *(*target_image)(void *t);                           /* to composite with quad.img */
    int   (*read)(hxu *ui, uint32_t *argb);                   /* the frame just drawn; may be NULL */
    /* coverage masks, 1 byte a pixel (the glyph atlas) */
    void *(*mask_new)(hxu *ui, int w, int h);                 /* cleared to 0 */
    void  (*mask_update)(hxu *ui, void *m, int x, int y, int w, int h, const uint8_t *a);
    void  (*mask_free)(hxu *ui, void *m);
    void  (*flush)(hxu *ui);                                  /* draw what's batched now */
    void  (*image_update)(hxu *ui, void *img, int x, int y, int w, int h, const void *rgba, int stride);
    /* YUV 4:2:0 images (HXU_YUV_*), drawn as images: converted in the shader */
    void *(*yuv_new)(hxu *ui, int w, int h, int colorspace);
    void  (*yuv_update)(hxu *ui, void *img, const uint8_t *const planes[3], const int strides[3]);
} hxu_gfx;

/* ---- the platform ------------------------------------------------------------ */
typedef struct hxu_plat {
    const char *name;
    int      (*open)(hxu *ui, const hxu_desc *d);   /* sets w_px, h_px, dpi, gfx */
    void     (*close)(hxu *ui);
    void     (*pump)(hxu *ui);                      /* feed pending input (hxu_feed_*) */
    void     (*wait)(hxu *ui, int timeout_ms);      /* until input or a wake; -1 forever */
    void     (*wake)(hxu *ui);                      /* any thread */
    void     (*present)(hxu *ui);                   /* swap, at vsync */
    void     (*title)(hxu *ui, const char *t);
    void     (*begin_move)(hxu *ui);
    void     (*begin_resize)(hxu *ui, int edges);
    void     (*lock)(hxu *ui);
    void     (*unlock)(hxu *ui);
    uintptr_t (*self)(void);                        /* the calling thread */
    uint64_t (*now_us)(void);
    uintptr_t (*handle)(hxu *ui);                   /* the native window (X Window, HWND); may be NULL */
} hxu_plat;

extern const hxu_plat hxu_platform;   /* the one compiled in */

/* ---- the tree ----------------------------------------------------------------- */
struct hxu_surface {
    hxu         *ui;
    hxu_surface *parent, *first, *last, *prev, *next;
    char        *name;
    hxu_anchor   anchor;
    hxu_unit     l, t, r, b, dw, dh;
    uint32_t     flags;
    hxu_draw_fn  draw;
    hxu_handler  on;
    hxu_hit_fn   hit;
    void        *user;
    hxu_visual   vis;
    /* layout */
    hxu_rect     lr;          /* in the parent's content units */
    hxu_unit     cw, ch;      /* content size: lr.w/h, or the design size */
    float        ox, oy, s;   /* window px of local (0, 0); px per local unit */
    float        fs;          /* px per unit before the visual's scale (cache resolution) */
    uint8_t      resized;
    /* drawing */
    void        *cache;
    int          cache_w, cache_h;
    uint8_t      dirty;       /* its cache must be drawn again */
};

struct hxu_image { hxu *ui; void *tex; int w, h, yuv; };

struct hxu_canvas {
    hxu         *ui;
    hxu_surface *s;
    float        ox, oy, sc;   /* target px of local (0, 0); px per unit */
    float        alpha;
    hxu_color    tint;
    float        gray;
};

typedef struct { void (*fn)(hxu *, void *); void *arg; } hxu_post_t;

typedef struct hxu_rec hxu_rec;       /* the recorder, hxu_record.c */

struct hxu {
    const hxu_plat *plat;
    const hxu_gfx  *gfx;
    void           *pd;               /* the platform's */
    void           *gd;               /* the renderer's */
    hxu_desc        desc;

    hxu_surface    *root;
    int             w_px, h_px;
    float           dpi, ppu;         /* px per unit */

    /* input state */
    hxu_surface    *capture, *hover, *focus;
    uint8_t         buttons;
    float           px, py;           /* the last pointer position, px */

    /* events */
    char          **names;            /* interned beyond the built-ins */
    uint32_t        nnames, maxnames;

    /* the loop */
    uint8_t         dirty, layout_dirty, quitting;
    int             quit_code;
    uint32_t        frame;
    uint64_t        t0, last_us;
    uintptr_t       owner;

    /* hxu_post */
    hxu_post_t     *q;
    uint32_t        qmask;
    _Atomic uint32_t qhead, qtail;
    atomic_flag     qlock;

    hxu_rec        *rec;
    hxu_surface    *graveyard;     /* freed at the end of the frame */
    void           *text;          /* the glyph cache, hxu_text.c */
    void           *audio;         /* hxu_audio.c's, closed with the UI */
    void          (*audio_close)(hxu *ui);
};

/* core.c, for the recorder */
hxu_surface *hxu__hit(hxu *ui, float px, float py);
void hxu__path(const hxu_surface *s, char *buf, size_t n);
void hxu__pointer_px(hxu *ui, hxu_evt type, float x, float y, int button, uint16_t mods, int from_replay);
void hxu__wheel_px(hxu *ui, float x, float y, int32_t dx, int32_t dy, uint16_t mods, int from_replay);
void hxu__key(hxu *ui, hxu_evt type, uint32_t key, uint32_t sc, uint16_t mods, int repeat, int from_replay);
void hxu__text(hxu *ui, const char *utf8, int from_replay);
void hxu__layout(hxu *ui);
void hxu__request_close(hxu *ui);
void hxu__redraw(hxu *ui);           /* layout, draw, present: only outside handlers */   /* the window's close button: "close" to the root, unhandled = quit */

/* record.c, for the core */
void hxu__rec_pointer(hxu *ui, hxu_evt type, hxu_surface *target, float px, float py, int button, uint16_t mods);
void hxu__rec_wheel(hxu *ui, hxu_surface *target, float px, float py, int32_t dx, int32_t dy, uint16_t mods);
void hxu__rec_key(hxu *ui, hxu_evt type, uint32_t key, uint32_t sc, uint16_t mods, int repeat);
void hxu__rec_text(hxu *ui, const char *utf8);
void hxu__rec_tick(hxu *ui);       /* the replay's events for this frame */
void hxu__rec_free(hxu *ui);

/* text.c, for the core */
void hxu__text_free(hxu *ui);

/* small helpers without libc */
size_t hxu__strlen(const char *s);
int    hxu__streq(const char *a, const char *b);
char  *hxu__strdup(const char *s);

#endif
