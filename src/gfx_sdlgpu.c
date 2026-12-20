/* ============================================================
 *  gfx_sdlgpu.c -- the SDL_GPU renderer (SDL 3).
 *
 *  The same quads, shader and stencil fills as gfx_gles2.c, through SDL's
 *  GPU API. SDL_GPU uploads only outside render passes and fixes stencil
 *  and colour-mask state in pipelines, so drawing is recorded: quads batch
 *  into commands, and the commands run as one render pass (a segment)
 *  whenever something has to happen between them -- an upload, a texture
 *  freed, a render target begun or ended, the frame's end. A segment loads
 *  what the one before it stored, colour and stencil, so a frame cut into
 *  several draws the same as one.
 *
 *  Every frame is drawn into a texture of the UI's own (the screen); the
 *  platform blends that over whatever it shows (hxu_sdlgpu_composite): a
 *  window's swapchain, or a host program's frame.
 *
 *  Shaders are SPIR-V (shaders/, built into src/hxu_sdlgpu_spv.h by
 *  tools/sdlgpu_shaders.sh), so the device must take SPIR-V: Vulkan.
 *  Images and targets are RGBA8, premultiplied; masks and YUV planes R8.
 *  Every target has a stencil. SDL_GPU's render targets and windows share
 *  one orientation (texture row 0 at the top), so unlike GLES2 nothing is
 *  drawn upside down. GPU pictures (zero-copy video) aren't taken.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxu_sdlgpu.h"
#include "hxu_sdlgpu_spv.h"

#include <stdio.h>
#include <string.h>

#define MAXQ    1024              /* quads in one command: the index buffer's reach */
#define VFLOATS 24                /* pos2 local2 half2 params4 color4 uv2 color2_4 extra4 */
#define VBYTES  ((uint32_t)(VFLOATS * sizeof(float)))

typedef struct { SDL_GPUTexture *tex, *u, *v; int w, h, cs; } stex;   /* u, v: a YUV image's chroma */
typedef struct { stex t; SDL_GPUTexture *stencil; } starget;
typedef struct { SDL_GPUTexture *color, *stencil; int w, h; } sframe;

/* the pipelines: one shader, these stencil and colour-write states */
enum { PL_QUAD, PL_WIND_NZ, PL_WIND_EO, PL_EDGE_OUT, PL_EDGE_IN, PL_COVER, PL_ONCE_DRAW, PL_ONCE_CLEAR, NPL };

typedef struct { float yuv[3][4]; float misc[4]; } fragu;   /* the fragment uniforms, std140 */

typedef struct {
    int      pl, quads;           /* quads: indexed, else triangles */
    uint32_t first, count;        /* the first vertex; quads, or vertices */
    SDL_GPUTexture *t[3];
    int      sc_on, sc[4];
    uint8_t  ref;                 /* the stencil reference */
    fragu    fu;
} scmd;

typedef struct {
    SDL_GPUDevice *dev;
    SDL_GPUGraphicsPipeline *pl[NPL];
    struct { SDL_GPUTextureFormat fmt; SDL_GPUGraphicsPipeline *pl; } comp[4];
    int      ncomp;
    SDL_GPUShader *cvs, *cfs;     /* the composite's, kept for more target formats */
    SDL_GPUSampler *lin, *nearest;
    SDL_GPUTexture *white;
    SDL_GPUTextureFormat stencil_fmt;
    SDL_GPUBuffer *ib, *vb;
    uint32_t vb_cap;
    SDL_GPUTransferBuffer *vt, *tt;   /* staging: vertices, texels */
    uint32_t vt_cap, tt_cap;
    SDL_GPUCommandBuffer *cmd;    /* the frame's, between begin and end */
    float   *v;                   /* recorded vertices */
    uint32_t nv, cap_v;
    scmd    *c;
    int      nc, cap_c, open;     /* open: the last command is a quad batch still taking quads */
    sframe   frame, stack[16];
    int      depth;
    int      clear;               /* the next segment clears the frame */
    float    clear_c[4];
    int      sc_on, sc[4];
    fragu    fu;                  /* what new commands take */
    int      cur_cs;              /* the YUV matrix in fu; -1 none */
    starget *screen;
    int      warned;
    char     renderer[96];
} gd;

#define GD(ui) ((gd *)(ui)->gd)

/* ---- recording -------------------------------------------------------------- */

static int grow(void **p, uint32_t *cap, uint32_t need, size_t size) {
    if (need <= *cap) return 0;
    uint32_t n = *cap ? *cap : 256;
    while (n < need) n *= 2;
    void *q = HXU_MALLOC((size_t)n * size);
    if (!q) return -1;
    if (*p) { memcpy(q, *p, (size_t)*cap * size); HXU_FREE(*p); }
    *p = q;
    *cap = n;
    return 0;
}

static float *vtx(gd *d, uint32_t n) {
    if (grow((void **)&d->v, &d->cap_v, d->nv + n, VBYTES)) return NULL;
    float *p = d->v + (size_t)d->nv * VFLOATS;
    d->nv += n;
    return p;
}

static scmd *cmd_new(gd *d, int pl, int quads, SDL_GPUTexture *t0, SDL_GPUTexture *t1, SDL_GPUTexture *t2) {
    uint32_t cap = (uint32_t)d->cap_c;
    if (grow((void **)&d->c, &cap, (uint32_t)d->nc + 1, sizeof(scmd))) return NULL;
    d->cap_c = (int)cap;
    scmd *c = &d->c[d->nc++];
    memset(c, 0, sizeof *c);
    c->pl = pl; c->quads = quads; c->first = d->nv;
    c->t[0] = t0; c->t[1] = t1; c->t[2] = t2;
    c->sc_on = d->sc_on;
    memcpy(c->sc, d->sc, sizeof c->sc);
    c->fu = d->fu;
    d->open = quads;
    return c;
}

/* ---- uploads ------------------------------------------------------------------- */

static SDL_GPUTransferBuffer *staging(gd *d, SDL_GPUTransferBuffer **t, uint32_t *cap, uint32_t size) {
    if (*t && *cap >= size) return *t;
    if (*t) SDL_ReleaseGPUTransferBuffer(d->dev, *t);
    uint32_t n = *cap ? *cap : 65536;
    while (n < size) n *= 2;
    *t = SDL_CreateGPUTransferBuffer(d->dev, &(SDL_GPUTransferBufferCreateInfo){
        .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = n });
    *cap = *t ? n : 0;
    return *t;
}

static void exec(gd *d);

/* w x h texels of bpp bytes, rows stride bytes apart, into tex at (x, y). What's
   recorded so far still sees the old texels, so it runs first. */
static void upload(gd *d, SDL_GPUTexture *tex, int x, int y, int w, int h, int bpp, const void *src, int stride) {
    if (w <= 0 || h <= 0) return;
    exec(d);
    uint32_t row = (uint32_t)(w * bpp), size = row * (uint32_t)h;
    if (!staging(d, &d->tt, &d->tt_cap, size)) return;
    uint8_t *p = SDL_MapGPUTransferBuffer(d->dev, d->tt, true);
    if (!p) return;
    for (int r = 0; r < h; r++) {
        if (src) memcpy(p + (size_t)r * row, (const uint8_t *)src + (size_t)r * (size_t)stride, row);
        else memset(p + (size_t)r * row, stride, row);   /* no source: stride is the byte to fill with */
    }
    SDL_UnmapGPUTransferBuffer(d->dev, d->tt);
    SDL_GPUCommandBuffer *cb = d->cmd ? d->cmd : SDL_AcquireGPUCommandBuffer(d->dev);
    if (!cb) return;
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
    SDL_UploadToGPUTexture(cp, &(SDL_GPUTextureTransferInfo){ .transfer_buffer = d->tt, .pixels_per_row = (Uint32)w,
                                                              .rows_per_layer = (Uint32)h },
                           &(SDL_GPUTextureRegion){ .texture = tex, .x = (Uint32)x, .y = (Uint32)y,
                                                    .w = (Uint32)w, .h = (Uint32)h, .d = 1 }, false);
    SDL_EndGPUCopyPass(cp);
    if (cb != d->cmd) SDL_SubmitGPUCommandBuffer(cb);
}

static SDL_GPUTexture *tex_new(gd *d, int w, int h, SDL_GPUTextureFormat f, SDL_GPUTextureUsageFlags use) {
    return SDL_CreateGPUTexture(d->dev, &(SDL_GPUTextureCreateInfo){
        .type = SDL_GPU_TEXTURETYPE_2D, .format = f, .usage = use, .width = (Uint32)w, .height = (Uint32)h,
        .layer_count_or_depth = 1, .num_levels = 1, .sample_count = SDL_GPU_SAMPLECOUNT_1 });
}

/* a sampled texture filled with one byte value */
static SDL_GPUTexture *tex_filled(gd *d, int w, int h, SDL_GPUTextureFormat f, int bpp, int byte) {
    SDL_GPUTexture *t = tex_new(d, w, h, f, SDL_GPU_TEXTUREUSAGE_SAMPLER);
    if (t) upload(d, t, 0, 0, w, h, bpp, NULL, byte);
    return t;
}

/* ---- running a segment -------------------------------------------------------------- */

/* the recorded commands, as one render pass on the current frame */
static void exec(gd *d) {
    d->open = 0;
    if (!d->nc && !d->clear) return;
    sframe *f = &d->frame;
    if (!f->color) { d->nc = 0; d->nv = 0; d->clear = 0; return; }
    SDL_GPUCommandBuffer *cb = d->cmd ? d->cmd : SDL_AcquireGPUCommandBuffer(d->dev);
    if (!cb) { d->nc = 0; d->nv = 0; return; }
    uint32_t bytes = d->nv * VBYTES;
    if (bytes) {
        if (d->vb_cap < bytes) {
            if (d->vb) SDL_ReleaseGPUBuffer(d->dev, d->vb);
            uint32_t n = d->vb_cap ? d->vb_cap : 65536;
            while (n < bytes) n *= 2;
            d->vb = SDL_CreateGPUBuffer(d->dev, &(SDL_GPUBufferCreateInfo){ .usage = SDL_GPU_BUFFERUSAGE_VERTEX, .size = n });
            d->vb_cap = d->vb ? n : 0;
        }
        void *p = d->vb && staging(d, &d->vt, &d->vt_cap, bytes) ? SDL_MapGPUTransferBuffer(d->dev, d->vt, true) : NULL;
        if (!p) { d->nc = 0; d->nv = 0; if (cb != d->cmd) SDL_CancelGPUCommandBuffer(cb); return; }
        memcpy(p, d->v, bytes);
        SDL_UnmapGPUTransferBuffer(d->dev, d->vt);
        SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
        /* cycled: commands already recorded on the old contents keep them */
        SDL_UploadToGPUBuffer(cp, &(SDL_GPUTransferBufferLocation){ .transfer_buffer = d->vt },
                              &(SDL_GPUBufferRegion){ .buffer = d->vb, .size = bytes }, true);
        SDL_EndGPUCopyPass(cp);
    }
    SDL_GPUColorTargetInfo ct = { .texture = f->color, .store_op = SDL_GPU_STOREOP_STORE,
                                  .load_op = d->clear ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD,
                                  .clear_color = { d->clear_c[0], d->clear_c[1], d->clear_c[2], d->clear_c[3] } };
    SDL_GPUDepthStencilTargetInfo ds = { .texture = f->stencil, .clear_depth = 1,
                                         .load_op = SDL_GPU_LOADOP_DONT_CARE, .store_op = SDL_GPU_STOREOP_DONT_CARE,
                                         .stencil_load_op = d->clear ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD,
                                         .stencil_store_op = SDL_GPU_STOREOP_STORE, .clear_stencil = 0 };
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cb, &ct, 1, &ds);
    if (rp && d->nc) {
        SDL_BindGPUVertexBuffers(rp, 0, &(SDL_GPUBufferBinding){ .buffer = d->vb }, 1);
        SDL_BindGPUIndexBuffer(rp, &(SDL_GPUBufferBinding){ .buffer = d->ib }, SDL_GPU_INDEXELEMENTSIZE_16BIT);
        SDL_SetGPUViewport(rp, &(SDL_GPUViewport){ 0, 0, (float)f->w, (float)f->h, 0, 1 });
        float xf[4] = { 2.0f / (float)f->w, -2.0f / (float)f->h, -1.0f, 1.0f };   /* px, top left, to clip space */
        SDL_PushGPUVertexUniformData(cb, 0, xf, sizeof xf);
        int pl = -1;
        for (int i = 0; i < d->nc; i++) {
            scmd *c = &d->c[i];
            if (!c->count) continue;
            SDL_Rect r = { 0, 0, f->w, f->h };
            if (c->sc_on) {
                int x0 = c->sc[0] < 0 ? 0 : c->sc[0], y0 = c->sc[1] < 0 ? 0 : c->sc[1];
                int x1 = c->sc[0] + c->sc[2], y1 = c->sc[1] + c->sc[3];
                if (x1 > f->w) x1 = f->w;
                if (y1 > f->h) y1 = f->h;
                if (x1 <= x0 || y1 <= y0) continue;   /* clipped away */
                r = (SDL_Rect){ x0, y0, x1 - x0, y1 - y0 };
            }
            if (c->pl != pl) SDL_BindGPUGraphicsPipeline(rp, d->pl[pl = c->pl]);
            SDL_SetGPUScissor(rp, &r);
            SDL_SetGPUStencilReference(rp, c->ref);
            SDL_GPUTextureSamplerBinding tb[3];
            for (int k = 0; k < 3; k++) tb[k] = (SDL_GPUTextureSamplerBinding){ c->t[k] ? c->t[k] : d->white, d->lin };
            SDL_BindGPUFragmentSamplers(rp, 0, tb, 3);
            SDL_PushGPUFragmentUniformData(cb, 0, &c->fu, sizeof c->fu);
            if (c->quads) SDL_DrawGPUIndexedPrimitives(rp, c->count * 6, 1, 0, (Sint32)c->first, 0);
            else SDL_DrawGPUPrimitives(rp, c->count, 1, c->first, 0);
        }
    }
    if (rp) SDL_EndGPURenderPass(rp);
    if (cb != d->cmd) SDL_SubmitGPUCommandBuffer(cb);
    d->nc = 0;
    d->nv = 0;
    d->clear = 0;
}

/* ---- drawing -------------------------------------------------------------------- */

/* the rows that turn normalised Y, U, V into R, G, B: gfx_gles2.c's yuv_rows */
static void yuv_rows(int cs, float rows[3][4]) {
    float kr = (cs & HXU_YUV_BT709) ? 0.2126f : 0.299f, kb = (cs & HXU_YUV_BT709) ? 0.0722f : 0.114f, kg = 1 - kr - kb;
    float ys = 1, y0 = 0, cs_ = 1;
    if (!(cs & HXU_YUV_FULL_RANGE)) { ys = 255.0f / 219.0f; y0 = 16.0f / 255.0f; cs_ = 255.0f / 224.0f; }
    float rv = 2 * (1 - kr) * cs_, bu = 2 * (1 - kb) * cs_;
    float gu = -2 * kb * (1 - kb) / kg * cs_, gv = -2 * kr * (1 - kr) / kg * cs_;
    float k[3][3] = { { ys, 0, rv }, { ys, gu, gv }, { ys, bu, 0 } };
    for (int i = 0; i < 3; i++) {
        rows[i][0] = k[i][0]; rows[i][1] = k[i][1]; rows[i][2] = k[i][2];
        rows[i][3] = -k[i][0] * y0 - (k[i][1] + k[i][2]) * 0.5f;
    }
}

static void grad_at(const hxu_grad *g, float x, float y, float *gx, float *gy) {
    *gx = *gy = 0;
    if (g->kind == HXU_LINEAR) {
        float dx = g->x1 - g->x0, dy = g->y1 - g->y0, l2 = dx * dx + dy * dy;
        if (l2 > 0) *gx = ((x - g->x0) * dx + (y - g->y0) * dy) / l2;
    } else if (g->kind == HXU_RADIAL) {
        float r = g->x1 > 0 ? g->x1 : 1;
        *gx = (x - g->x0) / r; *gy = (y - g->y0) / r;
    }
}

static void put_paint(float *p, float x, float y, float r, float g, float b, float a, const hxu_grad *gr) {
    p[0] = x; p[1] = y;
    p[10] = r; p[11] = g; p[12] = b; p[13] = a;
    if (gr->kind) { p[16] = gr->r2; p[17] = gr->g2; p[18] = gr->b2; p[19] = gr->a2; }
    else { p[16] = r; p[17] = g; p[18] = b; p[19] = a; }
    grad_at(gr, x, y, &p[20], &p[21]);
    p[22] = (float)gr->kind;
}

static void g_quad(hxu *ui, const hxu_quad *q) {
    gd *d = GD(ui);
    const stex *img = q->img;
    SDL_GPUTexture *t0 = img ? img->tex : d->white, *t1 = img && img->u ? img->u : d->white, *t2 = img && img->v ? img->v : d->white;
    int yuv = img && img->u;
    if (yuv && img->cs != d->cur_cs) {
        yuv_rows(img->cs, d->fu.yuv);
        d->cur_cs = img->cs;
        d->open = 0;
    }
    scmd *c = d->nc ? &d->c[d->nc - 1] : NULL;
    if (!d->open || !c || c->t[0] != t0 || c->t[1] != t1 || c->t[2] != t2 || c->count >= MAXQ)
        c = cmd_new(d, PL_QUAD, 1, t0, t1, t2);
    float *v = c ? vtx(d, 4) : NULL;
    if (!v) return;
    float pad = img ? 0.0f : 1.0f + q->feather * 0.5f;
    float cx = (q->x0 + q->x1) * 0.5f, cy = (q->y0 + q->y1) * 0.5f;
    float hx = (q->x1 - q->x0) * 0.5f, hy = (q->y1 - q->y0) * 0.5f;
    float cs = q->cs, sn = q->sn;
    if (cs == 0 && sn == 0) cs = 1;
    float ls[2] = { -hx - pad, hx + pad }, lt[2] = { -hy - pad, hy + pad };
    float us[2] = { q->u0, q->u1 }, vs[2] = { q->v0, q->v1 };
    float mode = img ? (yuv ? 3.0f : q->mask ? 2.0f : 1.0f)
                     : q->shape == HXU_SHAPE_ELLIPSE ? 5.0f : q->shape == HXU_SHAPE_ARC ? 6.0f : 0.0f;
    int arc = !img && q->shape == HXU_SHAPE_ARC;
    for (int k = 0; k < 4; k++) {
        int i = k & 1, j = k >> 1;
        float *p = v + k * VFLOATS;
        float lx = ls[i], ly = lt[j];
        put_paint(p, cx + cs * lx - sn * ly, cy + sn * lx + cs * ly, q->r, q->g, q->b, q->a, &q->grad);
        p[2] = lx; p[3] = ly;
        p[4] = arc ? q->arc_s : hx; p[5] = arc ? q->arc_c : hy;
        p[6] = arc ? q->arc_r : q->radius; p[7] = arc ? 0.0f : q->stroke;
        p[8] = mode; p[9] = q->gray;
        p[14] = arc ? (float)q->arc_round : us[i]; p[15] = arc ? q->arc_w : vs[j];
        p[23] = q->feather;
    }
    c->count++;
}

static void g_scissor(hxu *ui, const int *r) {
    gd *d = GD(ui);
    d->open = 0;
    d->sc_on = r != NULL;
    if (r) { d->sc[0] = r[0]; d->sc[1] = r[1]; d->sc[2] = r[2] < 0 ? 0 : r[2]; d->sc[3] = r[3] < 0 ? 0 : r[3]; }
}

/* path triangles as one command: through a pipeline, a stencil reference, the
   coverage cut and band */
/* the cut when nothing is to be cut: below 0, not 0. A pixel centre on an outline has
   coverage 0 there, which interpolation may make a hair negative: at a cut of 0 it
   would be discarded, and its soft edge left out */
#define NO_CUT (-1.0f)

static void tris(gd *d, int pl, int ref, float cut, float b0, float b1, const hxu_vtx *t, int n, const hxu_path_draw *p) {
    if (n <= 0) return;
    scmd *c = cmd_new(d, pl, 0, d->white, d->white, d->white);
    float *v = c ? vtx(d, (uint32_t)n) : NULL;
    if (!v) { if (c) d->nc--; return; }
    c->ref = (uint8_t)ref;
    c->fu.misc[0] = cut; c->fu.misc[1] = b0; c->fu.misc[2] = b1;
    for (int i = 0; i < n; i++) {
        float *q = v + (size_t)i * VFLOATS;
        memset(q, 0, VBYTES);
        put_paint(q, t[i].x, t[i].y, p->r, p->g, p->b, p->a, &p->grad);
        q[8] = 7; q[9] = p->gray;
        q[14] = t[i].cov;
    }
    c->count = (uint32_t)n;
    d->open = 0;
}

/* see hxu_path_draw, and gfx_gles2.c's g_path: the same steps, each a pipeline.
   The stencil's low 7 bits count the winding; the top bit marks a pixel the soft
   edge has drawn. */
static void g_path(hxu *ui, const hxu_path_draw *p) {
    gd *d = GD(ui);
    d->open = 0;
    if (p->nfill) {
        tris(d, p->evenodd ? PL_WIND_EO : PL_WIND_NZ, 0, NO_CUT, 0, 1, p->fill, p->nfill, p);
        tris(d, PL_EDGE_OUT, 0, NO_CUT, 0.5f, -1.0f, p->edge, p->nedge, p);
        tris(d, PL_EDGE_OUT, 0, NO_CUT, 0.5f, -1.0f, p->edge2, p->nedge2, p);
        tris(d, PL_EDGE_IN, 0x7F, NO_CUT, 0.5f, 1.0f, p->edge, p->nedge, p);
        tris(d, PL_EDGE_IN, p->evenodd ? 0x7F : 0x01, NO_CUT, 0.5f, 1.0f, p->edge2, p->nedge2, p);
        const hxu_vtx cover[6] = { { p->x0, p->y0, 1 }, { p->x1, p->y0, 1 }, { p->x1, p->y1, 1 },
                                   { p->x0, p->y0, 1 }, { p->x1, p->y1, 1 }, { p->x0, p->y1, 1 } };
        tris(d, PL_COVER, 0, NO_CUT, 0, 1, cover, 6, p);
    } else if (p->once) {
        tris(d, PL_ONCE_DRAW, 0, 0.996f, 0, 1, p->edge, p->nedge, p);
        tris(d, PL_ONCE_DRAW, 0, NO_CUT, 0, 1, p->edge, p->nedge, p);
        tris(d, PL_ONCE_CLEAR, 0, NO_CUT, 0, 1, p->edge, p->nedge, p);
    } else tris(d, PL_QUAD, 0, NO_CUT, 0, 1, p->edge, p->nedge, p);
}

/* ---- frames, textures, targets ---------------------------------------------------- */

static void *g_target_new(hxu *ui, int w, int h);
static void g_target_free(hxu *ui, void *p);

static void g_begin(hxu *ui, int w, int h, hxu_color c) {
    gd *d = GD(ui);
    exec(d);
    if (d->screen && (d->screen->t.w != w || d->screen->t.h != h)) { g_target_free(ui, d->screen); d->screen = NULL; }
    if (!d->screen) d->screen = g_target_new(ui, w, h);
    d->cmd = SDL_AcquireGPUCommandBuffer(d->dev);
    d->depth = 0;
    d->frame = d->screen ? (sframe){ d->screen->t.tex, d->screen->stencil, w, h } : (sframe){ 0 };
    float a = (float)(c >> 24) / 255.0f;
    d->clear_c[0] = (float)((c >> 16) & 255) / 255.0f * a;
    d->clear_c[1] = (float)((c >> 8) & 255) / 255.0f * a;
    d->clear_c[2] = (float)(c & 255) / 255.0f * a;
    d->clear_c[3] = a;
    d->clear = 1;
    d->sc_on = 0;
}

static void g_end(hxu *ui) {
    gd *d = GD(ui);
    exec(d);
    if (d->cmd) SDL_SubmitGPUCommandBuffer(d->cmd);
    d->cmd = NULL;
}

static void *g_image_new(hxu *ui, int w, int h, const uint32_t *argb) {
    gd *d = GD(ui);
    stex *t = HXU_MALLOC(sizeof *t);
    if (!t) return NULL;
    memset(t, 0, sizeof *t);
    t->w = w; t->h = h;
    if (!argb) {                                        /* transparent, to be updated */
        t->tex = tex_filled(d, w, h, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, 4, 0);
        if (!t->tex) { HXU_FREE(t); return NULL; }
        return t;
    }
    uint8_t *px = HXU_MALLOC((size_t)w * (size_t)h * 4);
    t->tex = px ? tex_new(d, w, h, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER) : NULL;
    if (!t->tex) { HXU_FREE(px); HXU_FREE(t); return NULL; }
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {    /* premultiply */
        uint32_t c = argb[i], a = c >> 24;
        px[4 * i + 0] = (uint8_t)((((c >> 16) & 255) * a + 127) / 255);
        px[4 * i + 1] = (uint8_t)((((c >> 8) & 255) * a + 127) / 255);
        px[4 * i + 2] = (uint8_t)(((c & 255) * a + 127) / 255);
        px[4 * i + 3] = (uint8_t)a;
    }
    upload(d, t->tex, 0, 0, w, h, 4, px, w * 4);
    HXU_FREE(px);
    return t;
}

static void g_image_update(hxu *ui, void *p, int x, int y, int w, int h, const void *rgba, int stride) {
    upload(GD(ui), ((stex *)p)->tex, x, y, w, h, 4, rgba, stride);
}

static void g_image_free(hxu *ui, void *p) {
    gd *d = GD(ui);
    stex *t = p;
    exec(d);                                            /* what's recorded may still draw it */
    if (t->u) SDL_ReleaseGPUTexture(d->dev, t->u);
    if (t->v) SDL_ReleaseGPUTexture(d->dev, t->v);
    if (t->tex) SDL_ReleaseGPUTexture(d->dev, t->tex);
    HXU_FREE(t);
}

static void *g_yuv_new(hxu *ui, int w, int h, int cs) {
    gd *d = GD(ui);
    int cw = (w + 1) / 2, ch = (h + 1) / 2;
    stex *t = HXU_MALLOC(sizeof *t);
    if (!t) return NULL;
    memset(t, 0, sizeof *t);
    t->w = w; t->h = h; t->cs = cs;
    t->tex = tex_filled(d, w, h, SDL_GPU_TEXTUREFORMAT_R8_UNORM, 1, (cs & HXU_YUV_FULL_RANGE) ? 0 : 16);
    t->u = tex_filled(d, cw, ch, SDL_GPU_TEXTUREFORMAT_R8_UNORM, 1, 128);
    t->v = tex_filled(d, cw, ch, SDL_GPU_TEXTUREFORMAT_R8_UNORM, 1, 128);
    if (!t->tex || !t->u || !t->v) { g_image_free(ui, t); return NULL; }
    return t;
}

static void g_yuv_update(hxu *ui, void *img, const uint8_t *const pl[3], const int stride[3]) {
    gd *d = GD(ui);
    stex *t = img;
    int cw = (t->w + 1) / 2, ch = (t->h + 1) / 2;
    upload(d, t->tex, 0, 0, t->w, t->h, 1, pl[0], stride[0]);
    upload(d, t->u, 0, 0, cw, ch, 1, pl[1], stride[1]);
    upload(d, t->v, 0, 0, cw, ch, 1, pl[2], stride[2]);
}

static void *g_target_new(hxu *ui, int w, int h) {
    gd *d = GD(ui);
    starget *t = HXU_MALLOC(sizeof *t);
    if (!t) return NULL;
    memset(t, 0, sizeof *t);
    t->t.w = w; t->t.h = h;
    t->t.tex = tex_new(d, w, h, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                       SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET);
    t->stencil = tex_new(d, w, h, d->stencil_fmt, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET);
    if (!t->t.tex || !t->stencil) {
        if (t->t.tex) SDL_ReleaseGPUTexture(d->dev, t->t.tex);
        if (t->stencil) SDL_ReleaseGPUTexture(d->dev, t->stencil);
        HXU_FREE(t);
        return NULL;
    }
    return t;
}

static void g_target_free(hxu *ui, void *p) {
    gd *d = GD(ui);
    starget *t = p;
    exec(d);
    SDL_ReleaseGPUTexture(d->dev, t->stencil);
    SDL_ReleaseGPUTexture(d->dev, t->t.tex);
    HXU_FREE(t);
}

static void g_target_begin(hxu *ui, void *p) {
    gd *d = GD(ui);
    starget *t = p;
    exec(d);
    d->stack[d->depth++ & 15] = d->frame;
    d->frame = (sframe){ t->t.tex, t->stencil, t->t.w, t->t.h };
    d->clear = 1;                                       /* to transparent */
    d->clear_c[0] = d->clear_c[1] = d->clear_c[2] = d->clear_c[3] = 0;
    d->sc_on = 0;
}

static void g_target_end(hxu *ui) {
    gd *d = GD(ui);
    exec(d);
    d->frame = d->stack[--d->depth & 15];
    d->sc_on = 0;
}

static void *g_target_image(void *t) { return &((starget *)t)->t; }

static void *g_mask_new(hxu *ui, int w, int h) {
    gd *d = GD(ui);
    stex *t = HXU_MALLOC(sizeof *t);
    if (!t) return NULL;
    memset(t, 0, sizeof *t);
    t->w = w; t->h = h;
    t->tex = tex_filled(d, w, h, SDL_GPU_TEXTUREFORMAT_R8_UNORM, 1, 0);
    if (!t->tex) { HXU_FREE(t); return NULL; }
    return t;
}

static void g_mask_update(hxu *ui, void *m, int x, int y, int w, int h, const uint8_t *a) {
    upload(GD(ui), ((stex *)m)->tex, x, y, w, h, 1, a, w);
}

static void g_flush(hxu *ui) { GD(ui)->open = 0; }

/* the screen texture, read back: w_px x h_px, 0xAARRGGBB, top row first */
static int g_read(hxu *ui, uint32_t *argb) {
    gd *d = GD(ui);
    exec(d);
    starget *s = d->screen;
    if (!s) return -1;
    uint32_t size = (uint32_t)s->t.w * (uint32_t)s->t.h * 4;
    SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(d->dev, &(SDL_GPUTransferBufferCreateInfo){
        .usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, .size = size });
    SDL_GPUCommandBuffer *cb = tb ? SDL_AcquireGPUCommandBuffer(d->dev) : NULL;
    if (!cb) { if (tb) SDL_ReleaseGPUTransferBuffer(d->dev, tb); return -1; }
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
    SDL_DownloadFromGPUTexture(cp, &(SDL_GPUTextureRegion){ .texture = s->t.tex, .w = (Uint32)s->t.w, .h = (Uint32)s->t.h, .d = 1 },
                               &(SDL_GPUTextureTransferInfo){ .transfer_buffer = tb, .pixels_per_row = (Uint32)s->t.w,
                                                              .rows_per_layer = (Uint32)s->t.h });
    SDL_EndGPUCopyPass(cp);
    SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cb);
    int ok = fence && SDL_WaitForGPUFences(d->dev, true, &fence, 1);
    if (fence) SDL_ReleaseGPUFence(d->dev, fence);
    const uint8_t *p = ok ? SDL_MapGPUTransferBuffer(d->dev, tb, false) : NULL;
    if (p) {
        for (size_t i = 0; i < (size_t)s->t.w * (size_t)s->t.h; i++)
            argb[i] = ((uint32_t)p[4 * i + 3] << 24) | ((uint32_t)p[4 * i] << 16) | ((uint32_t)p[4 * i + 1] << 8) | p[4 * i + 2];
        SDL_UnmapGPUTransferBuffer(d->dev, tb);
    }
    SDL_ReleaseGPUTransferBuffer(d->dev, tb);
    return p ? 0 : -1;
}

const hxu_gfx hxu_sdlgpu = {
    "sdlgpu", g_begin, g_end, g_quad, g_scissor, g_image_new, g_image_free,
    g_target_new, g_target_free, g_target_begin, g_target_end, g_target_image, g_read,
    g_mask_new, g_mask_update, g_image_free, g_flush, g_image_update, g_yuv_new, g_yuv_update, NULL,
    g_path
};

/* ---- compositing ------------------------------------------------------------------- */

static SDL_GPUGraphicsPipeline *comp_pipeline(gd *d, SDL_GPUTextureFormat fmt) {
    for (int i = 0; i < d->ncomp; i++) if (d->comp[i].fmt == fmt) return d->comp[i].pl;
    if (d->ncomp == 4) return NULL;
    SDL_GPUColorTargetDescription ct = { .format = fmt, .blend_state = {
        .enable_blend = true, .src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE,
        .dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, .color_blend_op = SDL_GPU_BLENDOP_ADD,
        .src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE, .dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
        .alpha_blend_op = SDL_GPU_BLENDOP_ADD } };
    SDL_GPUGraphicsPipeline *pl = SDL_CreateGPUGraphicsPipeline(d->dev, &(SDL_GPUGraphicsPipelineCreateInfo){
        .vertex_shader = d->cvs, .fragment_shader = d->cfs, .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
        .rasterizer_state = { .fill_mode = SDL_GPU_FILLMODE_FILL, .cull_mode = SDL_GPU_CULLMODE_NONE },
        .target_info = { .color_target_descriptions = &ct, .num_color_targets = 1 } });
    if (pl) { d->comp[d->ncomp].fmt = fmt; d->comp[d->ncomp++].pl = pl; }
    return pl;
}

void hxu_sdlgpu_composite(hxu *ui, SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *target, SDL_GPUTextureFormat fmt, int clear) {
    gd *d = GD(ui);
    if (!d || !cmd || !target) return;
    SDL_GPUGraphicsPipeline *pl = d->screen ? comp_pipeline(d, fmt) : NULL;
    SDL_GPUColorTargetInfo ct = { .texture = target, .store_op = SDL_GPU_STOREOP_STORE,
                                  .load_op = clear ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD, .clear_color = { 0, 0, 0, 1 } };
    if (!pl && !clear) return;
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cmd, &ct, 1, NULL);
    if (!rp) return;
    if (pl) {
        SDL_BindGPUGraphicsPipeline(rp, pl);
        /* at the UI's own size from the top left: a frame that lags a resize isn't stretched */
        SDL_SetGPUViewport(rp, &(SDL_GPUViewport){ 0, 0, (float)d->screen->t.w, (float)d->screen->t.h, 0, 1 });
        SDL_BindGPUFragmentSamplers(rp, 0, &(SDL_GPUTextureSamplerBinding){ d->screen->t.tex, d->nearest }, 1);
        SDL_DrawGPUPrimitives(rp, 3, 1, 0, 0);
    }
    SDL_EndGPURenderPass(rp);
}

/* ---- setting up ------------------------------------------------------------------ */

static SDL_GPUShader *shader(gd *d, const unsigned char *code, size_t n, SDL_GPUShaderStage st, Uint32 samplers, Uint32 ubufs) {
    return SDL_CreateGPUShader(d->dev, &(SDL_GPUShaderCreateInfo){
        .code = code, .code_size = n, .entrypoint = "main", .format = SDL_GPU_SHADERFORMAT_SPIRV, .stage = st,
        .num_samplers = samplers, .num_uniform_buffers = ubufs });
}

static SDL_GPUStencilOpState sop(SDL_GPUCompareOp cmp, SDL_GPUStencilOp fail, SDL_GPUStencilOp pass) {
    return (SDL_GPUStencilOpState){ .fail_op = fail, .pass_op = pass, .depth_fail_op = fail, .compare_op = cmp };
}

static int pipelines(gd *d) {
    SDL_GPUShader *vs = shader(d, SPV_SDLGPU_VERT, sizeof SPV_SDLGPU_VERT, SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
    SDL_GPUShader *fs = shader(d, SPV_SDLGPU_FRAG, sizeof SPV_SDLGPU_FRAG, SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 1);
    d->cvs = shader(d, SPV_SDLGPU_COMP_VERT, sizeof SPV_SDLGPU_COMP_VERT, SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
    d->cfs = shader(d, SPV_SDLGPU_COMP_FRAG, sizeof SPV_SDLGPU_COMP_FRAG, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);
    int ok = vs && fs && d->cvs && d->cfs;
    static const struct { Uint32 loc; SDL_GPUVertexElementFormat f; int off; } at[7] = {
        { 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, 0 }, { 1, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 2 },
        { 2, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 6 }, { 3, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 10 },
        { 4, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, 14 }, { 5, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 16 },
        { 6, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 20 } };
    SDL_GPUVertexAttribute attrs[7];
    for (int i = 0; i < 7; i++)
        attrs[i] = (SDL_GPUVertexAttribute){ at[i].loc, 0, at[i].f, (Uint32)(at[i].off * (int)sizeof(float)) };
    SDL_GPUVertexBufferDescription vb = { .slot = 0, .pitch = VBYTES, .input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX };
    /* the stencil steps of gfx_gles2.c's g_path; see there */
    const SDL_GPUCompareOp A = SDL_GPU_COMPAREOP_ALWAYS, EQ = SDL_GPU_COMPAREOP_EQUAL, NE = SDL_GPU_COMPAREOP_NOT_EQUAL;
    const SDL_GPUStencilOp K = SDL_GPU_STENCILOP_KEEP, Z = SDL_GPU_STENCILOP_ZERO, INV = SDL_GPU_STENCILOP_INVERT;
    struct { int stencil, color; SDL_GPUStencilOpState front, back; Uint8 cmask, wmask; } spec[NPL] = {
        [PL_QUAD]       = { 0, 1, { 0 }, { 0 }, 0, 0 },
        /* the winding as px counts it: px's positive triangles are SDL_GPU's back faces */
        [PL_WIND_NZ]    = { 1, 0, sop(A, K, SDL_GPU_STENCILOP_DECREMENT_AND_WRAP), sop(A, K, SDL_GPU_STENCILOP_INCREMENT_AND_WRAP), 0xFF, 0x7F },
        [PL_WIND_EO]    = { 1, 0, sop(A, K, INV), sop(A, K, INV), 0xFF, 0x7F },
        [PL_EDGE_OUT]   = { 1, 1, sop(EQ, K, INV), sop(EQ, K, INV), 0xFF, 0x80 },
        [PL_EDGE_IN]    = { 1, 1, sop(EQ, K, Z), sop(EQ, K, Z), 0xFF, 0xFF },
        [PL_COVER]      = { 1, 1, sop(NE, Z, Z), sop(NE, Z, Z), 0x7F, 0xFF },
        [PL_ONCE_DRAW]  = { 1, 1, sop(EQ, K, SDL_GPU_STENCILOP_INCREMENT_AND_CLAMP), sop(EQ, K, SDL_GPU_STENCILOP_INCREMENT_AND_CLAMP), 0xFF, 0xFF },
        [PL_ONCE_CLEAR] = { 1, 0, sop(A, Z, Z), sop(A, Z, Z), 0xFF, 0xFF },
    };
    for (int i = 0; ok && i < NPL; i++) {
        SDL_GPUColorTargetDescription ct = { .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, .blend_state = {
            .enable_blend = true, .src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE,
            .dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, .color_blend_op = SDL_GPU_BLENDOP_ADD,
            .src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE, .dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
            .alpha_blend_op = SDL_GPU_BLENDOP_ADD,
            .color_write_mask = spec[i].color ? 0xF : 0, .enable_color_write_mask = !spec[i].color } };
        d->pl[i] = SDL_CreateGPUGraphicsPipeline(d->dev, &(SDL_GPUGraphicsPipelineCreateInfo){
            .vertex_shader = vs, .fragment_shader = fs,
            .vertex_input_state = { .vertex_buffer_descriptions = &vb, .num_vertex_buffers = 1,
                                    .vertex_attributes = attrs, .num_vertex_attributes = 7 },
            .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
            .rasterizer_state = { .fill_mode = SDL_GPU_FILLMODE_FILL, .cull_mode = SDL_GPU_CULLMODE_NONE,
                                  .front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE },
            .depth_stencil_state = { .enable_stencil_test = spec[i].stencil != 0, .front_stencil_state = spec[i].front,
                                     .back_stencil_state = spec[i].back, .compare_mask = spec[i].cmask,
                                     .write_mask = spec[i].wmask },
            .target_info = { .color_target_descriptions = &ct, .num_color_targets = 1,
                             .depth_stencil_format = d->stencil_fmt, .has_depth_stencil_target = true } });
        ok = d->pl[i] != NULL;
    }
    if (vs) SDL_ReleaseGPUShader(d->dev, vs);
    if (fs) SDL_ReleaseGPUShader(d->dev, fs);
    return ok ? 0 : -1;
}

int hxu_sdlgpu_init(hxu *ui, SDL_GPUDevice *dev) {
    if (!(SDL_GetGPUShaderFormats(dev) & SDL_GPU_SHADERFORMAT_SPIRV)) {
        fprintf(stderr, "hxui sdlgpu: the device doesn't take SPIR-V (%s)\n", SDL_GetGPUDeviceDriver(dev));
        return -1;
    }
    gd *d = HXU_MALLOC(sizeof *d);
    if (!d) return -1;
    memset(d, 0, sizeof *d);
    d->dev = dev;
    d->cur_cs = -1;
    d->fu.misc[2] = 1;                                  /* band 0 + 1 x coverage */
    ui->gd = d;
    d->stencil_fmt = SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT, SDL_GPU_TEXTURETYPE_2D,
                                                  SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)
                         ? SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT : SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT;
    d->lin = SDL_CreateGPUSampler(dev, &(SDL_GPUSamplerCreateInfo){
        .min_filter = SDL_GPU_FILTER_LINEAR, .mag_filter = SDL_GPU_FILTER_LINEAR,
        .mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST, .address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
        .address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE, .address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE });
    d->nearest = SDL_CreateGPUSampler(dev, &(SDL_GPUSamplerCreateInfo){
        .min_filter = SDL_GPU_FILTER_NEAREST, .mag_filter = SDL_GPU_FILTER_NEAREST,
        .mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST, .address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
        .address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE, .address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE });
    d->white = tex_filled(d, 1, 1, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, 4, 255);
    /* the index buffer never changes: two triangles a quad */
    d->ib = SDL_CreateGPUBuffer(dev, &(SDL_GPUBufferCreateInfo){ .usage = SDL_GPU_BUFFERUSAGE_INDEX,
                                                                 .size = (Uint32)(sizeof(uint16_t) * MAXQ * 6) });
    SDL_GPUTransferBuffer *it = SDL_CreateGPUTransferBuffer(dev, &(SDL_GPUTransferBufferCreateInfo){
        .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = (Uint32)(sizeof(uint16_t) * MAXQ * 6) });
    uint16_t *idx = it ? SDL_MapGPUTransferBuffer(dev, it, false) : NULL;
    if (idx) {
        for (int i = 0; i < MAXQ; i++) {
            uint16_t b = (uint16_t)(i * 4), *p = &idx[i * 6];
            p[0] = b; p[1] = (uint16_t)(b + 1); p[2] = (uint16_t)(b + 2);
            p[3] = (uint16_t)(b + 1); p[4] = (uint16_t)(b + 3); p[5] = (uint16_t)(b + 2);
        }
        SDL_UnmapGPUTransferBuffer(dev, it);
        SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
        SDL_GPUCopyPass *cp = cb ? SDL_BeginGPUCopyPass(cb) : NULL;
        if (cp) {
            SDL_UploadToGPUBuffer(cp, &(SDL_GPUTransferBufferLocation){ .transfer_buffer = it },
                                  &(SDL_GPUBufferRegion){ .buffer = d->ib, .size = (Uint32)(sizeof(uint16_t) * MAXQ * 6) }, false);
            SDL_EndGPUCopyPass(cp);
        }
        if (cb) SDL_SubmitGPUCommandBuffer(cb);
    }
    if (it) SDL_ReleaseGPUTransferBuffer(dev, it);
    if (!d->lin || !d->nearest || !d->white || !d->ib || !idx || pipelines(d)) {
        fprintf(stderr, "hxui sdlgpu: %s\n", SDL_GetError());
        hxu_sdlgpu_done(ui);
        return -1;
    }
    snprintf(d->renderer, sizeof d->renderer, "sdlgpu / %s", SDL_GetGPUDeviceDriver(dev));
    ui->gfx = &hxu_sdlgpu;
    return 0;
}

void hxu_sdlgpu_done(hxu *ui) {
    gd *d = GD(ui);
    if (!d) return;
    if (d->cmd) { exec(d); SDL_SubmitGPUCommandBuffer(d->cmd); d->cmd = NULL; }
    SDL_WaitForGPUIdle(d->dev);
    if (d->screen) g_target_free(ui, d->screen);
    for (int i = 0; i < NPL; i++) if (d->pl[i]) SDL_ReleaseGPUGraphicsPipeline(d->dev, d->pl[i]);
    for (int i = 0; i < d->ncomp; i++) SDL_ReleaseGPUGraphicsPipeline(d->dev, d->comp[i].pl);
    if (d->cvs) SDL_ReleaseGPUShader(d->dev, d->cvs);
    if (d->cfs) SDL_ReleaseGPUShader(d->dev, d->cfs);
    if (d->lin) SDL_ReleaseGPUSampler(d->dev, d->lin);
    if (d->nearest) SDL_ReleaseGPUSampler(d->dev, d->nearest);
    if (d->white) SDL_ReleaseGPUTexture(d->dev, d->white);
    if (d->ib) SDL_ReleaseGPUBuffer(d->dev, d->ib);
    if (d->vb) SDL_ReleaseGPUBuffer(d->dev, d->vb);
    if (d->vt) SDL_ReleaseGPUTransferBuffer(d->dev, d->vt);
    if (d->tt) SDL_ReleaseGPUTransferBuffer(d->dev, d->tt);
    HXU_FREE(d->v);
    HXU_FREE(d->c);
    HXU_FREE(d);
    ui->gd = NULL;
}

const char *hxu_sdlgpu_renderer(hxu *ui) { return GD(ui) ? GD(ui)->renderer : ""; }
