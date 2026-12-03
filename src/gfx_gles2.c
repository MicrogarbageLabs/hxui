/* ============================================================
 *  gfx_gles2.c -- the OpenGL ES 2.0 renderer.
 *
 *  Every quad goes into one vertex buffer and one draw call until the
 *  texture, the scissor or the target changes. Shapes are signed
 *  distance fields in the fragment shader (rounded rectangles, filled or
 *  stroked, anti-aliased over one pixel); images are textures. Colours
 *  are premultiplied; gray desaturates and dims in the same shader.
 *
 *  GLSL ES 1.00 only, which also runs on desktop GL drivers that offer an
 *  ES2 context, and on the Pi's VideoCore IV.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxu_internal.h"
#include "hxu_gl.h"

#include <string.h>
#include <stdio.h>

#define MAXQ 1024                 /* quads per draw call: 256 KB of vertices */
#define VFLOATS 16                /* pos2 local2 half2 params4 color4 uv2 */

typedef struct {
#define X(ret, name, args) ret (HXU_GLAPI *name) args;
    HXU_GL_FUNCS(X)
#undef X
} glfn;

typedef struct { GLuint tex; int w, h; GLuint u, v; int cs; } gtex;   /* u, v: a YUV image's chroma planes */
typedef struct { gtex t; GLuint fbo; } gtarget;
typedef struct { GLuint fbo; int w, h, flip; } gframe;

typedef struct {
    glfn     gl;
    GLuint   prog, vbo, ibo, white;
    GLint    u_xf, u_tex, u_tex1, u_tex2, u_yuv[3];
    float    v[MAXQ * 4 * VFLOATS];
    int      nq;
    GLuint   cur_tex;             /* bound for the current batch */
    GLuint   cur_u, cur_v;        /* units 1 and 2, for YUV */
    int      cur_cs;              /* the YUV matrix in the uniforms; -1 none */
    gframe   frame, stack[16];
    int      depth;
    char     renderer[128];
    int      offscreen;           /* the "screen" is screen_t, not framebuffer 0 */
    void    *screen_t;
} gd;

#define GD(ui) ((gd *)(ui)->gd)

static const char *VS =
    "attribute vec2 a_pos;\n"
    "attribute vec2 a_local;\n"
    "attribute vec2 a_half;\n"
    "attribute vec4 a_params;\n"
    "attribute vec4 a_color;\n"
    "attribute vec2 a_uv;\n"
    "uniform vec4 u_xf;\n"
    "varying vec2 v_local;\n"
    "varying vec2 v_half;\n"
    "varying vec4 v_params;\n"
    "varying vec4 v_color;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  v_local = a_local; v_half = a_half; v_params = a_params; v_color = a_color; v_uv = a_uv;\n"
    "  gl_Position = vec4(a_pos * u_xf.xy + u_xf.zw, 0.0, 1.0);\n"
    "}\n";

/* GLSL ES 1.00, which desktop GL 2.0+ also compiles as GLSL 1.10 once the
   precision lines (ES only) are skipped: the same shader runs on Windows' GL */
static const char *FS =
    "#ifdef GL_ES\n"
    "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
    "precision highp float;\n"
    "#else\n"
    "precision mediump float;\n"
    "#endif\n"
    "#endif\n"
    "uniform sampler2D u_tex;\n"
    "uniform sampler2D u_tex1;\n"   /* YUV: the U and V planes; Y is u_tex */
    "uniform sampler2D u_tex2;\n"
    "uniform vec4 u_yuv[3];\n"      /* rows of R, G, B from (Y, U, V, 1) */
    "varying vec2 v_local;\n"
    "varying vec2 v_half;\n"
    "varying vec4 v_params;\n"   /* radius, stroke, 0 shape / 1 image / 2 mask / 3 YUV, gray */
    "varying vec4 v_color;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  vec4 c = v_color;\n"
    "  if (v_params.z > 2.5) {\n"
    "    vec4 p = vec4(texture2D(u_tex, v_uv).a, texture2D(u_tex1, v_uv).a, texture2D(u_tex2, v_uv).a, 1.0);\n"
    "    c *= vec4(clamp(vec3(dot(p, u_yuv[0]), dot(p, u_yuv[1]), dot(p, u_yuv[2])), 0.0, 1.0), 1.0);\n"
    "  } else if (v_params.z > 1.5) {\n"
    "    c *= texture2D(u_tex, v_uv).a;\n"
    "  } else if (v_params.z > 0.5) {\n"
    "    c *= texture2D(u_tex, v_uv);\n"
    "  } else {\n"
    "    float r = v_params.x;\n"
    "    vec2 q = abs(v_local) - v_half + r;\n"
    "    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;\n"
    "    float a = clamp(0.5 - d, 0.0, 1.0);\n"
    "    if (v_params.y > 0.0) a *= clamp(d + v_params.y + 0.5, 0.0, 1.0);\n"
    "    c *= a;\n"
    "  }\n"
    "  float l = dot(c.rgb, vec3(0.299, 0.587, 0.114));\n"
    "  c.rgb = mix(c.rgb, vec3(l * 0.6 + 0.12 * c.a), v_params.w);\n"
    "  gl_FragColor = c;\n"
    "}\n";

enum { A_POS, A_LOCAL, A_HALF, A_PARAMS, A_COLOR, A_UV };

static GLuint shader(gd *d, GLenum type, const char *src) {
    GLuint s = d->gl.CreateShader(type);
    d->gl.ShaderSource(s, 1, &src, NULL);
    d->gl.CompileShader(s);
    GLint ok = 0;
    d->gl.GetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        d->gl.GetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "hxui gles2: shader: %s\n", log);
        d->gl.DeleteShader(s);
        return 0;
    }
    return s;
}

/* ---- batching ---------------------------------------------------------------- */

static void use_frame(gd *d) {
    gframe *f = &d->frame;
    d->gl.BindFramebuffer(GL_FRAMEBUFFER, f->fbo);
    d->gl.Viewport(0, 0, f->w, f->h);
    /* window px (top-left origin) to clip space; a target is drawn upside
     * down so its texture reads top row first */
    if (f->flip) d->gl.Uniform4f(d->u_xf, 2.0f / (float)f->w, 2.0f / (float)f->h, -1.0f, -1.0f);
    else d->gl.Uniform4f(d->u_xf, 2.0f / (float)f->w, -2.0f / (float)f->h, -1.0f, 1.0f);
}

static void flush(gd *d) {
    if (!d->nq) return;
    d->gl.BindBuffer(GL_ARRAY_BUFFER, d->vbo);
    d->gl.BufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)(sizeof(float) * (size_t)d->nq * 4 * VFLOATS), d->v);
    d->gl.DrawElements(GL_TRIANGLES, d->nq * 6, GL_UNSIGNED_SHORT, 0);
    d->nq = 0;
}

static void bind_tex(gd *d, GLuint t) {
    if (t == d->cur_tex) return;
    flush(d);
    d->gl.BindTexture(GL_TEXTURE_2D, t);
    d->cur_tex = t;
}

/* the rows that turn normalised Y, U, V into R, G, B, for each matrix and range */
static void yuv_rows(int cs, float rows[3][4]) {
    float kr = (cs & HXU_YUV_BT709) ? 0.2126f : 0.299f, kb = (cs & HXU_YUV_BT709) ? 0.0722f : 0.114f, kg = 1 - kr - kb;
    float ys = 1, y0 = 0, cs_ = 1;                 /* full range */
    if (!(cs & HXU_YUV_FULL_RANGE)) { ys = 255.0f / 219.0f; y0 = 16.0f / 255.0f; cs_ = 255.0f / 224.0f; }
    float rv = 2 * (1 - kr) * cs_, bu = 2 * (1 - kb) * cs_;
    float gu = -2 * kb * (1 - kb) / kg * cs_, gv = -2 * kr * (1 - kr) / kg * cs_;
    float k[3][3] = { { ys, 0, rv }, { ys, gu, gv }, { ys, bu, 0 } };
    for (int i = 0; i < 3; i++) {
        rows[i][0] = k[i][0]; rows[i][1] = k[i][1]; rows[i][2] = k[i][2];
        rows[i][3] = -k[i][0] * y0 - (k[i][1] + k[i][2]) * 0.5f;   /* chroma is centred on 0.5 */
    }
}

static void bind_yuv(gd *d, const gtex *t) {
    if (t->tex == d->cur_tex && t->u == d->cur_u && t->v == d->cur_v && t->cs == d->cur_cs) return;
    flush(d);
    d->gl.ActiveTexture(GL_TEXTURE0 + 1);
    d->gl.BindTexture(GL_TEXTURE_2D, t->u);
    d->gl.ActiveTexture(GL_TEXTURE0 + 2);
    d->gl.BindTexture(GL_TEXTURE_2D, t->v);
    d->gl.ActiveTexture(GL_TEXTURE0);
    d->gl.BindTexture(GL_TEXTURE_2D, t->tex);
    d->cur_tex = t->tex; d->cur_u = t->u; d->cur_v = t->v;
    if (t->cs != d->cur_cs) {
        float r[3][4];
        yuv_rows(t->cs, r);
        for (int i = 0; i < 3; i++) d->gl.Uniform4f(d->u_yuv[i], r[i][0], r[i][1], r[i][2], r[i][3]);
        d->cur_cs = t->cs;
    }
}

static void g_quad(hxu *ui, const hxu_quad *q) {
    gd *d = GD(ui);
    int img = q->img != NULL, yuv = img && ((gtex *)q->img)->u;
    if (yuv) bind_yuv(d, q->img);
    else if (img) bind_tex(d, ((gtex *)q->img)->tex);
    if (d->nq == MAXQ) flush(d);
    float pad = img ? 0.0f : 1.0f;     /* room for the anti-aliased edge */
    float cx = (q->x0 + q->x1) * 0.5f, cy = (q->y0 + q->y1) * 0.5f;
    float hx = (q->x1 - q->x0) * 0.5f, hy = (q->y1 - q->y0) * 0.5f;
    float xs[2] = { q->x0 - pad, q->x1 + pad }, ys[2] = { q->y0 - pad, q->y1 + pad };
    float us[2] = { q->u0, q->u1 }, vs[2] = { q->v0, q->v1 };
    float *v = &d->v[(size_t)d->nq * 4 * VFLOATS];
    for (int k = 0; k < 4; k++) {
        int i = k & 1, j = k >> 1;
        float *p = v + k * VFLOATS;
        p[0] = xs[i]; p[1] = ys[j];
        p[2] = xs[i] - cx; p[3] = ys[j] - cy;
        p[4] = hx; p[5] = hy;
        p[6] = q->radius; p[7] = q->stroke; p[8] = !img ? 0.0f : yuv ? 3.0f : q->mask ? 2.0f : 1.0f; p[9] = q->gray;
        p[10] = q->r; p[11] = q->g; p[12] = q->b; p[13] = q->a;
        p[14] = us[i]; p[15] = vs[j];
    }
    d->nq++;
}

static void g_scissor(hxu *ui, const int *r) {
    gd *d = GD(ui);
    flush(d);
    if (!r) { d->gl.Disable(GL_SCISSOR_TEST); return; }
    d->gl.Enable(GL_SCISSOR_TEST);
    int y = d->frame.flip ? r[1] : d->frame.h - (r[1] + r[3]);
    d->gl.Scissor(r[0], y, r[2] < 0 ? 0 : r[2], r[3] < 0 ? 0 : r[3]);
}

static void *g_target_new(hxu *ui, int w, int h);
static void g_target_free(hxu *ui, void *p);

static void g_begin(hxu *ui, int w, int h, hxu_color c) {
    gd *d = GD(ui);
    d->depth = 0;
    GLuint fbo = 0;
    if (d->offscreen) {                         /* the frame goes to a texture, for a platform to read back */
        gtarget *t = d->screen_t;
        if (t && (t->t.w != w || t->t.h != h)) { g_target_free(ui, t); t = d->screen_t = NULL; }
        if (!t) t = d->screen_t = g_target_new(ui, w, h);
        if (t) fbo = t->fbo;
    }
    d->frame = (gframe){ fbo, w, h, 0 };       /* drawn the right way up, like a window */
    d->gl.UseProgram(d->prog);
    use_frame(d);
    d->gl.Disable(GL_SCISSOR_TEST);
    float a = (float)(c >> 24) / 255.0f;
    d->gl.ClearColor((float)((c >> 16) & 255) / 255.0f * a, (float)((c >> 8) & 255) / 255.0f * a,
                     (float)(c & 255) / 255.0f * a, a);
    d->gl.Clear(GL_COLOR_BUFFER_BIT);
}

static void g_end(hxu *ui) { flush(GD(ui)); }

/* ---- textures and targets -------------------------------------------------------- */

static GLuint make_tex_fmt(gd *d, int w, int h, GLenum fmt, const void *data) {
    GLuint t;
    flush(d);
    d->gl.GenTextures(1, &t);
    d->gl.BindTexture(GL_TEXTURE_2D, t);
    d->gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    d->gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    d->gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    d->gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    d->gl.PixelStorei(GL_UNPACK_ALIGNMENT, fmt == GL_ALPHA ? 1 : 4);
    d->gl.TexImage2D(GL_TEXTURE_2D, 0, (GLint)fmt, w, h, 0, fmt, GL_UNSIGNED_BYTE, data);
    d->gl.BindTexture(GL_TEXTURE_2D, d->cur_tex);
    return t;
}

static GLuint make_tex(gd *d, int w, int h, const void *rgba) { return make_tex_fmt(d, w, h, GL_RGBA, rgba); }

static void *g_image_new(hxu *ui, int w, int h, const uint32_t *argb) {
    gd *d = GD(ui);
    gtex *t = HXU_MALLOC(sizeof *t);
    if (!t) return NULL;
    memset(t, 0, sizeof *t);
    if (!argb) {                                               /* transparent, to be updated */
        t->tex = make_tex(d, w, h, NULL);
        t->w = w; t->h = h;
        return t;
    }
    uint8_t *px = HXU_MALLOC((size_t)w * (size_t)h * 4);
    if (!px) { HXU_FREE(t); return NULL; }
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {      /* premultiply */
        uint32_t c = argb[i], a = c >> 24;
        px[4 * i + 0] = (uint8_t)((((c >> 16) & 255) * a + 127) / 255);
        px[4 * i + 1] = (uint8_t)((((c >> 8) & 255) * a + 127) / 255);
        px[4 * i + 2] = (uint8_t)(((c & 255) * a + 127) / 255);
        px[4 * i + 3] = (uint8_t)a;
    }
    t->tex = make_tex(d, w, h, px);
    t->w = w; t->h = h;
    HXU_FREE(px);
    return t;
}

static void g_image_update(hxu *ui, void *p, int x, int y, int w, int h, const void *rgba, int stride) {
    gd *d = GD(ui);
    gtex *t = p;
    flush(d);                                   /* quads batched so far still see the old pixels */
    d->gl.BindTexture(GL_TEXTURE_2D, t->tex);
    d->gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
    if (stride == w * 4) {
        d->gl.TexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    } else {                                    /* ES 2 has no row length: a row at a time */
        if (stride & 3) d->gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
        for (int r = 0; r < h; r++)
            d->gl.TexSubImage2D(GL_TEXTURE_2D, 0, x, y + r, w, 1, GL_RGBA, GL_UNSIGNED_BYTE,
                                (const uint8_t *)rgba + (size_t)r * (size_t)stride);
    }
    d->gl.BindTexture(GL_TEXTURE_2D, d->cur_tex);
}

static void g_image_free(hxu *ui, void *p) {
    gd *d = GD(ui);
    gtex *t = p;
    flush(d);
    if (d->cur_tex == t->tex) d->cur_tex = d->white;
    if (t->u) {
        if (d->cur_u == t->u) d->cur_u = 0;
        if (d->cur_v == t->v) d->cur_v = 0;
        d->gl.DeleteTextures(1, &t->u);
        d->gl.DeleteTextures(1, &t->v);
    }
    d->gl.DeleteTextures(1, &t->tex);
    HXU_FREE(t);
}

/* YUV 4:2:0: three one-byte planes, chroma at half size each way, black to start */
static void *g_yuv_new(hxu *ui, int w, int h, int cs) {
    gd *d = GD(ui);
    int cw = (w + 1) / 2, ch = (h + 1) / 2;
    gtex *t = HXU_MALLOC(sizeof *t);
    uint8_t *fill = HXU_MALLOC((size_t)w * (size_t)h);
    if (!t || !fill) { HXU_FREE(t); HXU_FREE(fill); return NULL; }
    memset(t, 0, sizeof *t);
    memset(fill, (cs & HXU_YUV_FULL_RANGE) ? 0 : 16, (size_t)w * (size_t)h);
    t->tex = make_tex_fmt(d, w, h, GL_ALPHA, fill);
    memset(fill, 128, (size_t)cw * (size_t)ch);
    t->u = make_tex_fmt(d, cw, ch, GL_ALPHA, fill);
    t->v = make_tex_fmt(d, cw, ch, GL_ALPHA, fill);
    t->w = w; t->h = h; t->cs = cs;
    HXU_FREE(fill);
    return t;
}

static void plane(gd *d, GLuint tex, int w, int h, const uint8_t *p, int stride) {
    d->gl.BindTexture(GL_TEXTURE_2D, tex);
    if (stride == w) d->gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_ALPHA, GL_UNSIGNED_BYTE, p);
    else for (int r = 0; r < h; r++)            /* ES 2 has no row length */
        d->gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, r, w, 1, GL_ALPHA, GL_UNSIGNED_BYTE, p + (size_t)r * (size_t)stride);
}

static void g_yuv_update(hxu *ui, void *img, const uint8_t *const pl[3], const int stride[3]) {
    gd *d = GD(ui);
    gtex *t = img;
    int cw = (t->w + 1) / 2, ch = (t->h + 1) / 2;
    flush(d);
    d->gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    plane(d, t->tex, t->w, t->h, pl[0], stride[0]);
    plane(d, t->u, cw, ch, pl[1], stride[1]);
    plane(d, t->v, cw, ch, pl[2], stride[2]);
    d->gl.BindTexture(GL_TEXTURE_2D, d->cur_tex);
}

static void *g_target_new(hxu *ui, int w, int h) {
    gd *d = GD(ui);
    gtarget *t = HXU_MALLOC(sizeof *t);
    if (!t) return NULL;
    memset(t, 0, sizeof *t);
    t->t.tex = make_tex(d, w, h, NULL);
    t->t.w = w; t->t.h = h;
    d->gl.GenFramebuffers(1, &t->fbo);
    d->gl.BindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    d->gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->t.tex, 0);
    GLenum st = d->gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
    d->gl.BindFramebuffer(GL_FRAMEBUFFER, d->frame.fbo);
    if (st != GL_FRAMEBUFFER_COMPLETE) {
        d->gl.DeleteFramebuffers(1, &t->fbo);
        d->gl.DeleteTextures(1, &t->t.tex);
        HXU_FREE(t);
        return NULL;
    }
    return t;
}

static void g_target_free(hxu *ui, void *p) {
    gd *d = GD(ui);
    gtarget *t = p;
    flush(d);
    if (d->cur_tex == t->t.tex) d->cur_tex = d->white;
    d->gl.DeleteFramebuffers(1, &t->fbo);
    d->gl.DeleteTextures(1, &t->t.tex);
    HXU_FREE(t);
}

static void g_target_begin(hxu *ui, void *p) {
    gd *d = GD(ui);
    gtarget *t = p;
    flush(d);
    d->stack[d->depth++ & 15] = d->frame;
    d->frame = (gframe){ t->fbo, t->t.w, t->t.h, 1 };
    if (d->cur_tex == t->t.tex) { d->gl.BindTexture(GL_TEXTURE_2D, d->white); d->cur_tex = d->white; }
    use_frame(d);
    d->gl.Disable(GL_SCISSOR_TEST);
    d->gl.ClearColor(0, 0, 0, 0);
    d->gl.Clear(GL_COLOR_BUFFER_BIT);
}

static void g_target_end(hxu *ui) {
    gd *d = GD(ui);
    flush(d);
    d->frame = d->stack[--d->depth & 15];
    use_frame(d);
}

static void *g_target_image(void *t) { return &((gtarget *)t)->t; }

static void *g_mask_new(hxu *ui, int w, int h) {
    gd *d = GD(ui);
    gtex *t = HXU_MALLOC(sizeof *t);
    uint8_t *zero = HXU_MALLOC((size_t)w * (size_t)h);
    if (!t || !zero) { HXU_FREE(t); HXU_FREE(zero); return NULL; }
    memset(t, 0, sizeof *t);
    memset(zero, 0, (size_t)w * (size_t)h);
    t->tex = make_tex_fmt(d, w, h, GL_ALPHA, zero);
    t->w = w; t->h = h;
    HXU_FREE(zero);
    return t;
}

static void g_mask_update(hxu *ui, void *m, int x, int y, int w, int h, const uint8_t *a) {
    gd *d = GD(ui);
    gtex *t = m;
    d->gl.BindTexture(GL_TEXTURE_2D, t->tex);
    d->gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    d->gl.TexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_ALPHA, GL_UNSIGNED_BYTE, a);
    d->gl.BindTexture(GL_TEXTURE_2D, d->cur_tex);
}

static void g_flush(hxu *ui) { flush(GD(ui)); }

static int g_read(hxu *ui, uint32_t *argb) {
    gd *d = GD(ui);
    int w = d->frame.w, h = d->frame.h;
    uint8_t *px = HXU_MALLOC((size_t)w * (size_t)h * 4);
    if (!px) return -1;
    d->gl.PixelStorei(GL_PACK_ALIGNMENT, 4);
    d->gl.ReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (int y = 0; y < h; y++)           /* GL's rows run bottom up */
        for (int x = 0; x < w; x++) {
            const uint8_t *p = px + ((size_t)(h - 1 - y) * (size_t)w + (size_t)x) * 4;
            argb[(size_t)y * (size_t)w + (size_t)x] =
                ((uint32_t)p[3] << 24) | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
        }
    HXU_FREE(px);
    return 0;
}

const hxu_gfx hxu_gles2 = {
    "gles2", g_begin, g_end, g_quad, g_scissor, g_image_new, g_image_free,
    g_target_new, g_target_free, g_target_begin, g_target_end, g_target_image, g_read,
    g_mask_new, g_mask_update, g_image_free, g_flush, g_image_update, g_yuv_new, g_yuv_update
};

/* ---- setting up ------------------------------------------------------------------ */

int hxu_gles2_init(hxu *ui, void *(*getproc)(const char *)) {
    gd *d = HXU_MALLOC(sizeof *d);
    if (!d) return -1;
    memset(d, 0, sizeof *d);
#define X(ret, name, args) \
    if (!(*(void **)&d->gl.name = getproc("gl" #name))) { fprintf(stderr, "hxui gles2: no gl" #name "\n"); HXU_FREE(d); return -1; }
    HXU_GL_FUNCS(X)
#undef X
    GLuint vs = shader(d, GL_VERTEX_SHADER, VS), fs = shader(d, GL_FRAGMENT_SHADER, FS);
    if (!vs || !fs) { HXU_FREE(d); return -1; }
    d->prog = d->gl.CreateProgram();
    d->gl.AttachShader(d->prog, vs);
    d->gl.AttachShader(d->prog, fs);
    static const char *names[] = { "a_pos", "a_local", "a_half", "a_params", "a_color", "a_uv" };
    for (GLuint i = 0; i < 6; i++) d->gl.BindAttribLocation(d->prog, i, names[i]);
    d->gl.LinkProgram(d->prog);
    d->gl.DeleteShader(vs);
    d->gl.DeleteShader(fs);
    GLint ok = 0;
    d->gl.GetProgramiv(d->prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512];
        d->gl.GetProgramInfoLog(d->prog, sizeof log, NULL, log);
        fprintf(stderr, "hxui gles2: link: %s\n", log);
        HXU_FREE(d);
        return -1;
    }
    d->gl.UseProgram(d->prog);
    d->u_xf = d->gl.GetUniformLocation(d->prog, "u_xf");
    d->u_tex = d->gl.GetUniformLocation(d->prog, "u_tex");
    d->u_tex1 = d->gl.GetUniformLocation(d->prog, "u_tex1");
    d->u_tex2 = d->gl.GetUniformLocation(d->prog, "u_tex2");
    d->gl.Uniform1i(d->u_tex, 0);
    d->gl.Uniform1i(d->u_tex1, 1);
    d->gl.Uniform1i(d->u_tex2, 2);
    d->u_yuv[0] = d->gl.GetUniformLocation(d->prog, "u_yuv[0]");
    d->u_yuv[1] = d->gl.GetUniformLocation(d->prog, "u_yuv[1]");
    d->u_yuv[2] = d->gl.GetUniformLocation(d->prog, "u_yuv[2]");
    d->cur_cs = -1;

    /* the index buffer never changes: two triangles a quad. Built, uploaded, freed. */
    uint16_t *idx = HXU_MALLOC(sizeof(uint16_t) * MAXQ * 6);
    if (!idx) { HXU_FREE(d); return -1; }
    for (int i = 0; i < MAXQ; i++) {
        uint16_t b = (uint16_t)(i * 4);
        uint16_t *p = &idx[i * 6];
        p[0] = b; p[1] = (uint16_t)(b + 1); p[2] = (uint16_t)(b + 2);
        p[3] = (uint16_t)(b + 1); p[4] = (uint16_t)(b + 3); p[5] = (uint16_t)(b + 2);
    }
    d->gl.GenBuffers(1, &d->ibo);
    d->gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, d->ibo);
    d->gl.BufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof(uint16_t) * MAXQ * 6), idx, GL_STATIC_DRAW);
    HXU_FREE(idx);
    d->gl.GenBuffers(1, &d->vbo);
    d->gl.BindBuffer(GL_ARRAY_BUFFER, d->vbo);
    d->gl.BufferData(GL_ARRAY_BUFFER, sizeof d->v, NULL, GL_STREAM_DRAW);
    const GLsizei stride = VFLOATS * sizeof(float);
    static const struct { GLuint a; GLint n; int off; } at[] = {
        { A_POS, 2, 0 }, { A_LOCAL, 2, 2 }, { A_HALF, 2, 4 }, { A_PARAMS, 4, 6 }, { A_COLOR, 4, 10 }, { A_UV, 2, 14 }
    };
    for (int i = 0; i < 6; i++) {
        d->gl.EnableVertexAttribArray(at[i].a);
        d->gl.VertexAttribPointer(at[i].a, at[i].n, GL_FLOAT, GL_FALSE, stride, (const void *)(sizeof(float) * (size_t)at[i].off));
    }
    d->gl.ActiveTexture(GL_TEXTURE0);
    uint32_t white = 0xFFFFFFFFu;
    d->white = make_tex(d, 1, 1, &white);
    d->gl.BindTexture(GL_TEXTURE_2D, d->white);
    d->cur_tex = d->white;
    d->gl.Enable(GL_BLEND);
    d->gl.BlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    d->gl.Disable(GL_DEPTH_TEST);
    d->gl.Disable(GL_CULL_FACE);
    const GLubyte *rn = d->gl.GetString(GL_RENDERER), *vn = d->gl.GetString(GL_VERSION);
    snprintf(d->renderer, sizeof d->renderer, "%s / %s", rn ? (const char *)rn : "?", vn ? (const char *)vn : "?");
    ui->gd = d;
    return 0;
}

void hxu_gles2_done(hxu *ui) {
    gd *d = GD(ui);
    if (!d) return;
    if (d->screen_t) g_target_free(ui, d->screen_t);
    d->gl.DeleteBuffers(1, &d->vbo);
    d->gl.DeleteBuffers(1, &d->ibo);
    d->gl.DeleteTextures(1, &d->white);
    d->gl.DeleteProgram(d->prog);
    HXU_FREE(d);
    ui->gd = NULL;
}

void hxu_gles2_offscreen(hxu *ui, int on) { if (GD(ui)) GD(ui)->offscreen = on; }

const char *hxu_gles2_renderer(hxu *ui) { return GD(ui) ? GD(ui)->renderer : ""; }
