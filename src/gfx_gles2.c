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

#define MAXQ 1024                 /* quads per draw call: 384 KB of vertices */
#define MAXV (MAXQ * 4)
#define VFLOATS 24                /* pos2 local2 half2 params4 color4 uv2 color2_4 extra4 */

typedef struct {
#define X(ret, name, args) ret (HXU_GLAPI *name) args;
    HXU_GL_FUNCS(X)
#undef X
} glfn;

typedef struct {
    GLuint tex; int w, h; GLuint u, v; int cs;   /* u, v: a YUV image's chroma planes */
    /* a YUV image showing a GPU picture (hxu_image_update_gpu): Y and the
       interleaved UV, imported; the picture is held until the next one */
    GLuint gy, guv;
    int gpu, gcs;
    hxu_gpu_picture *pic;
} gtex;
typedef struct { gtex t; GLuint fbo, rb; int nostencil; } gtarget;   /* rb: the stencil, made when a path needs it */
typedef struct { GLuint fbo; int w, h, flip; gtarget *tg; } gframe;

typedef struct {
    glfn     gl;
    GLuint   prog, vbo, ibo, white;
    GLint    u_xf, u_tex, u_tex1, u_tex2, u_yuv[3], u_cut, u_band;
    float    v[MAXV * VFLOATS];
    int      nq;
    GLuint   cur_tex;             /* bound for the current batch */
    GLuint   cur_u, cur_v;        /* units 1 and 2, for YUV */
    int      cur_cs;              /* the YUV matrix in the uniforms; -1 none */
    gframe   frame, stack[16];
    int      depth;
    char     renderer[128];
    int      offscreen;           /* the "screen" is screen_t, not framebuffer 0 */
    int      win_stencil;         /* the window has a stencil buffer */
    int      sc_on, sc[4];        /* the scissor, as set (GL's coordinates) */
    int      warned;
    void    *screen_t;
} gd;

#define GD(ui) ((gd *)(ui)->gd)

static const char *VS =
    "attribute vec2 a_pos;\n"
    "attribute vec4 a_geo;\n"
    "attribute vec4 a_params;\n"
    "attribute vec4 a_color;\n"
    "attribute vec2 a_uv;\n"
    "attribute vec4 a_color2;\n"
    "attribute vec4 a_extra;\n"
    "uniform vec4 u_xf;\n"
    "varying vec4 v_geo;\n"
    "varying vec4 v_params;\n"
    "varying vec4 v_color;\n"
    "varying vec2 v_uv;\n"
    "varying vec4 v_color2;\n"
    "varying vec4 v_extra;\n"
    "void main() {\n"
    "  v_geo = a_geo; v_params = a_params; v_color = a_color; v_uv = a_uv; v_color2 = a_color2; v_extra = a_extra;\n"
    "  gl_Position = vec4(a_pos * u_xf.xy + u_xf.zw, 0.0, 1.0);\n"
    "}\n";

/* GLSL ES 1.00, which desktop GL 2.0+ also compiles as GLSL 1.10 once the
   precision lines (ES only) are skipped: the same shader runs on Windows' GL.
   v_geo: the point relative to the quad's centre, unturned (xy), and the
   quad's half size (zw; an arc's sin and cos of half its sweep).
   v_params: radius (an arc's), stroke, the mode, gray.
   v_extra: the gradient's coordinate (xy), its kind, the edge's softness.
   Modes: 0 rounded rectangle, 1 image, 2 mask, 3 YUV, 4 NV12, 5 ellipse,
   6 arc (v_uv: round caps, half the width), 7 path triangles (v_uv.x: coverage) */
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
    "uniform float u_cut;\n"        /* path triangles under this coverage are dropped (NO_CUT: none) */
    "uniform vec2 u_band;\n"        /* their coverage: u_band.x + u_band.y * theirs */
    "varying vec4 v_geo;\n"
    "varying vec4 v_params;\n"
    "varying vec4 v_color;\n"
    "varying vec2 v_uv;\n"
    "varying vec4 v_color2;\n"
    "varying vec4 v_extra;\n"
    "void main() {\n"
    "  float m = v_params.z;\n"
    "  float t = v_extra.z > 1.5 ? length(v_extra.xy) : v_extra.x;\n"
    "  vec4 c = mix(v_color, v_color2, clamp(t, 0.0, 1.0));\n"
    "  if (m > 6.5) {\n"
    "    if (v_uv.x < u_cut) discard;\n"
    "    c *= u_band.x + u_band.y * v_uv.x;\n"
    "  } else if (m > 4.5 || m < 0.5) {\n"
    "    vec2 p = v_geo.xy;\n"
    "    float d;\n"
    "    if (m > 5.5) {\n"                 /* an arc about +y */
    "      vec2 sc = v_geo.zw;\n"
    "      p.x = abs(p.x);\n"
    "      float ring = abs(length(p) - v_params.x) - v_uv.y;\n"
    "      if (v_uv.x > 0.5) d = sc.y * p.x > sc.x * p.y ? length(p - sc * v_params.x) - v_uv.y : ring;\n"
    "      else d = max(ring, length(p - sc * clamp(dot(p, sc), 0.0, v_params.x + v_uv.y + 2.0)) * sign(sc.y * p.x - sc.x * p.y));\n"
    "    } else if (m > 4.5) {\n"          /* an ellipse: the distance, nearly */
    "      float s = max(v_geo.z, v_geo.w);\n"
    "      vec2 r = v_geo.zw / s, q = p / s;\n"
    "      float k0 = length(q / r), k1 = length(q / (r * r));\n"
    "      d = k1 > 1e-5 ? s * k0 * (k0 - 1.0) / k1 : -min(v_geo.z, v_geo.w);\n"
    "    } else {\n"
    "      float r = v_params.x;\n"
    "      vec2 q = abs(p) - v_geo.zw + r;\n"
    "      d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;\n"
    "    }\n"
    "    float f = max(v_extra.w, 1.0);\n"
    "    float a = clamp(0.5 - d / f, 0.0, 1.0);\n"
    "    if (f > 1.5) a = a * a * (3.0 - 2.0 * a);\n"
    "    if (v_params.y > 0.0) a *= clamp(d + v_params.y + 0.5, 0.0, 1.0);\n"
    "    c *= a;\n"
    "  } else if (m > 2.5) {\n"
    "    vec4 p = m > 3.5\n"     /* NV12 from the GPU: Y in red; U, V in red, green */
    "      ? vec4(texture2D(u_tex, v_uv).r, texture2D(u_tex1, v_uv).rg, 1.0)\n"
    "      : vec4(texture2D(u_tex, v_uv).a, texture2D(u_tex1, v_uv).a, texture2D(u_tex2, v_uv).a, 1.0);\n"
    "    c *= vec4(clamp(vec3(dot(p, u_yuv[0]), dot(p, u_yuv[1]), dot(p, u_yuv[2])), 0.0, 1.0), 1.0);\n"
    "  } else if (m > 1.5) {\n"
    "    c *= texture2D(u_tex, v_uv).a;\n"
    "  } else {\n"
    "    c *= texture2D(u_tex, v_uv);\n"
    "  }\n"
    "  float l = dot(c.rgb, vec3(0.299, 0.587, 0.114));\n"
    "  c.rgb = mix(c.rgb, vec3(l * 0.6 + 0.12 * c.a), v_params.w);\n"
    "  gl_FragColor = c;\n"
    "}\n";

enum { A_POS, A_GEO, A_PARAMS, A_COLOR, A_UV, A_COLOR2, A_EXTRA };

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

/* the rows that turn normalised Y, U, V into R, G, B, for each matrix and range.
   cs | DEEP16: 10-bit samples held high in 16-bit texels (P010), which read as
   v * 64 / 65535; scaled to v / 1020, the 8-bit convention (8-bit v = 10-bit v / 4) */
#define DEEP16 0x100
static void yuv_rows(int cs, float rows[3][4]) {
    float kr = (cs & HXU_YUV_BT709) ? 0.2126f : 0.299f, kb = (cs & HXU_YUV_BT709) ? 0.0722f : 0.114f, kg = 1 - kr - kb;
    float ys = 1, y0 = 0, cs_ = 1;                 /* full range */
    if (!(cs & HXU_YUV_FULL_RANGE)) { ys = 255.0f / 219.0f; y0 = 16.0f / 255.0f; cs_ = 255.0f / 224.0f; }
    float rv = 2 * (1 - kr) * cs_, bu = 2 * (1 - kb) * cs_;
    float gu = -2 * kb * (1 - kb) / kg * cs_, gv = -2 * kr * (1 - kr) / kg * cs_;
    float k[3][3] = { { ys, 0, rv }, { ys, gu, gv }, { ys, bu, 0 } };
    float in = (cs & DEEP16) ? 65535.0f / (64.0f * 1020.0f) : 1.0f;
    for (int i = 0; i < 3; i++) {
        rows[i][0] = k[i][0] * in; rows[i][1] = k[i][1] * in; rows[i][2] = k[i][2] * in;
        rows[i][3] = -k[i][0] * y0 - (k[i][1] + k[i][2]) * 0.5f;   /* chroma is centred on 0.5 */
    }
}

static void bind_yuv(gd *d, const gtex *t) {
    GLuint y = t->gpu ? t->gy : t->tex, u = t->gpu ? t->guv : t->u, v = t->gpu ? 0 : t->v;
    int cs = t->gpu ? t->gcs : t->cs;
    if (y == d->cur_tex && u == d->cur_u && v == d->cur_v && cs == d->cur_cs) return;
    flush(d);
    d->gl.ActiveTexture(GL_TEXTURE0 + 1);
    d->gl.BindTexture(GL_TEXTURE_2D, u);
    d->gl.ActiveTexture(GL_TEXTURE0 + 2);
    d->gl.BindTexture(GL_TEXTURE_2D, v);
    d->gl.ActiveTexture(GL_TEXTURE0);
    d->gl.BindTexture(GL_TEXTURE_2D, y);
    d->cur_tex = y; d->cur_u = u; d->cur_v = v;
    if (cs != d->cur_cs) {
        float r[3][4];
        yuv_rows(cs, r);
        for (int i = 0; i < 3; i++) d->gl.Uniform4f(d->u_yuv[i], r[i][0], r[i][1], r[i][2], r[i][3]);
        d->cur_cs = cs;
    }
}

/* where a gradient is at (x, y): linear, how far from start to end; radial, the offset over the radius */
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

/* one vertex: everything but the shape's own */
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
    int img = q->img != NULL, yuv = img && ((gtex *)q->img)->u;
    if (yuv) bind_yuv(d, q->img);
    else if (img) bind_tex(d, ((gtex *)q->img)->tex);
    if (d->nq == MAXQ) flush(d);
    float pad = img ? 0.0f : 1.0f + q->feather * 0.5f;     /* room for the soft edge */
    float cx = (q->x0 + q->x1) * 0.5f, cy = (q->y0 + q->y1) * 0.5f;
    float hx = (q->x1 - q->x0) * 0.5f, hy = (q->y1 - q->y0) * 0.5f;
    float cs = q->cs, sn = q->sn;
    if (cs == 0 && sn == 0) cs = 1;
    float ls[2] = { -hx - pad, hx + pad }, lt[2] = { -hy - pad, hy + pad };
    float us[2] = { q->u0, q->u1 }, vs[2] = { q->v0, q->v1 };
    float mode = img ? (yuv ? (((gtex *)q->img)->gpu ? 4.0f : 3.0f) : q->mask ? 2.0f : 1.0f)
                     : q->shape == HXU_SHAPE_ELLIPSE ? 5.0f : q->shape == HXU_SHAPE_ARC ? 6.0f : 0.0f;
    int arc = !img && q->shape == HXU_SHAPE_ARC;
    float *v = &d->v[(size_t)d->nq * 4 * VFLOATS];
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
    d->nq++;
}

static void g_scissor(hxu *ui, const int *r) {
    gd *d = GD(ui);
    flush(d);
    if (!r) { d->sc_on = 0; d->gl.Disable(GL_SCISSOR_TEST); return; }
    d->gl.Enable(GL_SCISSOR_TEST);
    int y = d->frame.flip ? r[1] : d->frame.h - (r[1] + r[3]);
    d->sc_on = 1;
    d->sc[0] = r[0]; d->sc[1] = y; d->sc[2] = r[2] < 0 ? 0 : r[2]; d->sc[3] = r[3] < 0 ? 0 : r[3];
    d->gl.Scissor(d->sc[0], d->sc[1], d->sc[2], d->sc[3]);
}

/* ---- paths: triangles, and the stencil ------------------------------------------- */

/* u_cut when nothing is to be cut: below 0, not 0. A pixel centre on an outline has
   coverage 0 there, which interpolation may make a hair negative (llvmpipe does): at a
   cut of 0 that pixel would be discarded, and its soft edge left out */
#define NO_CUT (-1.0f)

/* a stencil on what's being drawn into: the window's, or a target's, made now */
static int stencil_ready(gd *d) {
    gtarget *t = d->frame.tg;
    if (!t) return d->win_stencil;
    if (t->rb) return 1;
    if (t->nostencil) return 0;
    static const GLenum fmts[2] = { GL_STENCIL_INDEX8, GL_DEPTH24_STENCIL8 };
    d->gl.GenRenderbuffers(1, &t->rb);
    for (int i = 0; i < 2; i++) {
        d->gl.BindRenderbuffer(GL_RENDERBUFFER, t->rb);
        d->gl.RenderbufferStorage(GL_RENDERBUFFER, fmts[i], t->t.w, t->t.h);
        if (i) d->gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, t->rb);
        d->gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, t->rb);
        if (d->gl.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
            d->gl.Disable(GL_SCISSOR_TEST);
            d->gl.ClearStencil(0);
            d->gl.Clear(GL_STENCIL_BUFFER_BIT);
            if (d->sc_on) d->gl.Enable(GL_SCISSOR_TEST);
            return 1;
        }
        d->gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
        if (i) d->gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
    }
    d->gl.DeleteRenderbuffers(1, &t->rb);
    t->rb = 0;
    t->nostencil = 1;
    return 0;
}

static void tris(gd *d, const hxu_vtx *t, int n, const hxu_path_draw *p) {
    d->gl.BindBuffer(GL_ARRAY_BUFFER, d->vbo);
    for (int at = 0; at < n;) {
        int k = n - at < MAXV / 3 * 3 ? n - at : MAXV / 3 * 3;
        for (int i = 0; i < k; i++) {
            float *v = &d->v[(size_t)i * VFLOATS];
            memset(v, 0, sizeof(float) * VFLOATS);
            put_paint(v, t[at + i].x, t[at + i].y, p->r, p->g, p->b, p->a, &p->grad);
            v[8] = 7; v[9] = p->gray;
            v[14] = t[at + i].cov;
        }
        d->gl.BufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)(sizeof(float) * (size_t)k * VFLOATS), d->v);
        d->gl.DrawArrays(GL_TRIANGLES, 0, k);
        at += k;
    }
}

/* see hxu_path_draw. The stencil's low 7 bits count the winding; the top bit
   marks a pixel the soft edge has drawn. */
static void g_path(hxu *ui, const hxu_path_draw *p) {
    gd *d = GD(ui);
    flush(d);
    int st = (p->nfill || p->once) && stencil_ready(d);
    if (p->nfill && !st) {
        if (!d->warned++) fprintf(stderr, "hxui gles2: no stencil buffer: filled paths are left out\n");
        return;
    }
    if (!st) { tris(d, p->edge, p->nedge, p); return; }
    d->gl.Enable(GL_STENCIL_TEST);
    if (p->nfill) {
        /* 1. the winding, as px counts it (the shoelace sign). The window's y points up and
           a target's (drawn upside down) down, so which of those is GL's front differs */
        d->gl.ColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        d->gl.StencilMask(0x7F);
        d->gl.StencilFunc(GL_ALWAYS, 0, 0xFF);
        int up = d->frame.flip;                            /* px's positive triangles are GL's front */
        if (p->evenodd) d->gl.StencilOp(GL_KEEP, GL_KEEP, GL_INVERT);
        else {
            d->gl.StencilOpSeparate(GL_FRONT, GL_KEEP, GL_KEEP, up ? GL_INCR_WRAP : GL_DECR_WRAP);
            d->gl.StencilOpSeparate(GL_BACK, GL_KEEP, GL_KEEP, up ? GL_DECR_WRAP : GL_INCR_WRAP);
        }
        tris(d, p->fill, p->nfill, p);
        d->gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        /* 2. the soft edge outside: 0.5 - how far, each pixel once (the top bit) */
        d->gl.StencilMask(0x80);
        d->gl.StencilFunc(GL_EQUAL, 0, 0xFF);
        d->gl.StencilOp(GL_KEEP, GL_KEEP, GL_INVERT);
        d->gl.Uniform2f(d->u_band, 0.5f, -1.0f);
        tris(d, p->edge, p->nedge, p);
        tris(d, p->edge2, p->nedge2, p);
        /* 3. inside, where the outline is a boundary: 0.5 + how far, then cleared */
        d->gl.StencilMask(0xFF);
        d->gl.StencilOp(GL_KEEP, GL_KEEP, GL_ZERO);
        d->gl.Uniform2f(d->u_band, 0.5f, 1.0f);
        d->gl.StencilFunc(GL_EQUAL, 0x7F, 0xFF);                       /* -1, or odd */
        tris(d, p->edge, p->nedge, p);
        d->gl.StencilFunc(GL_EQUAL, p->evenodd ? 0x7F : 0x01, 0xFF);    /* +1, or odd */
        tris(d, p->edge2, p->nedge2, p);
        d->gl.Uniform2f(d->u_band, 0.0f, 1.0f);
        /* 4. the rest of the inside, and every bit cleared */
        d->gl.StencilFunc(GL_NOTEQUAL, 0, 0x7F);
        d->gl.StencilOp(GL_ZERO, GL_ZERO, GL_ZERO);
        const hxu_vtx cover[6] = { { p->x0, p->y0, 1 }, { p->x1, p->y0, 1 }, { p->x1, p->y1, 1 },
                                   { p->x0, p->y0, 1 }, { p->x1, p->y1, 1 }, { p->x0, p->y1, 1 } };
        tris(d, cover, 6, p);
    } else {
        /* each pixel once: the solid middle, then the soft edges left, then the stencil cleared */
        d->gl.StencilMask(0xFF);
        d->gl.StencilFunc(GL_EQUAL, 0, 0xFF);
        d->gl.StencilOp(GL_KEEP, GL_KEEP, GL_INCR);
        d->gl.Uniform1f(d->u_cut, 0.996f);
        tris(d, p->edge, p->nedge, p);
        d->gl.Uniform1f(d->u_cut, NO_CUT);
        tris(d, p->edge, p->nedge, p);
        d->gl.ColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        d->gl.StencilFunc(GL_ALWAYS, 0, 0xFF);
        d->gl.StencilOp(GL_ZERO, GL_ZERO, GL_ZERO);
        tris(d, p->edge, p->nedge, p);
        d->gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }
    d->gl.StencilMask(0xFF);
    d->gl.Disable(GL_STENCIL_TEST);
}

static void *g_target_new(hxu *ui, int w, int h);
static void g_target_free(hxu *ui, void *p);

static void g_begin(hxu *ui, int w, int h, hxu_color c) {
    gd *d = GD(ui);
    d->depth = 0;
    GLuint fbo = 0;
    gtarget *tg = NULL;
    if (d->offscreen) {                         /* the frame goes to a texture, for a platform to read back */
        gtarget *t = d->screen_t;
        if (t && (t->t.w != w || t->t.h != h)) { g_target_free(ui, t); t = d->screen_t = NULL; }
        if (!t) t = d->screen_t = g_target_new(ui, w, h);
        if (t) { fbo = t->fbo; tg = t; }
    }
    d->frame = (gframe){ fbo, w, h, 0, tg };   /* drawn the right way up, like a window */
    d->gl.UseProgram(d->prog);
    use_frame(d);
    d->gl.Disable(GL_SCISSOR_TEST);
    d->sc_on = 0;
    float a = (float)(c >> 24) / 255.0f;
    d->gl.ClearColor((float)((c >> 16) & 255) / 255.0f * a, (float)((c >> 8) & 255) / 255.0f * a,
                     (float)(c & 255) / 255.0f * a, a);
    d->gl.ClearStencil(0);
    d->gl.Clear(GL_COLOR_BUFFER_BIT | ((tg ? tg->rb != 0 : d->win_stencil) ? GL_STENCIL_BUFFER_BIT : 0));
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
    if (t->gy) {
        if (d->cur_tex == t->gy) d->cur_tex = d->white;
        if (d->cur_u == t->guv) d->cur_u = 0;
        d->gl.DeleteTextures(1, &t->gy);
        d->gl.DeleteTextures(1, &t->guv);
    }
    if (t->pic && t->pic->release) t->pic->release(t->pic);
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
    if (t->gpu) {                                 /* back to planes from memory: let the GPU picture go */
        t->gpu = 0;
        if (t->pic && t->pic->release) t->pic->release(t->pic);
        t->pic = NULL;
    }
    d->gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    plane(d, t->tex, t->w, t->h, pl[0], stride[0]);
    plane(d, t->u, cw, ch, pl[1], stride[1]);
    plane(d, t->v, cw, ch, pl[2], stride[2]);
    d->gl.BindTexture(GL_TEXTURE_2D, d->cur_tex);
}

/* a texture with no storage yet: the platform points it at a GPU picture's plane */
static GLuint empty_tex(gd *d) {
    GLuint t;
    d->gl.GenTextures(1, &t);
    d->gl.BindTexture(GL_TEXTURE_2D, t);
    d->gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    d->gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    d->gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    d->gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

/* a GPU picture: its planes imported by the platform into two textures of
   our own (nothing copied); the last one is let go once this one is in */
static int g_yuv_gpu(hxu *ui, void *img, hxu_gpu_picture *p) {
    gd *d = GD(ui);
    gtex *t = img;
    flush(d);                                     /* quads so far still show the last picture */
    if (!t->gy) { t->gy = empty_tex(d); t->guv = empty_tex(d); }
    int ok = p->nplanes == 2 && p->width > 0 && p->height > 0;
    d->gl.BindTexture(GL_TEXTURE_2D, t->gy);
    ok = ok && ui->plat->gpu_bind(ui, p, 0, p->width, p->height) == 0;
    d->gl.BindTexture(GL_TEXTURE_2D, t->guv);
    ok = ok && ui->plat->gpu_bind(ui, p, 1, (p->width + 1) / 2, (p->height + 1) / 2) == 0;
    d->gl.BindTexture(GL_TEXTURE_2D, d->cur_tex);
    d->cur_u = (GLuint)-1;                        /* the textures changed under any binding */
    if (t->pic && t->pic->release) t->pic->release(t->pic);
    t->pic = NULL;
    if (!ok) {                                    /* half in, maybe: show the planes from memory instead */
        t->gpu = 0;
        if (p->release) p->release(p);
        return -1;
    }
    t->pic = p;
    t->gpu = 1;
    t->gcs = p->colorspace | (p->plane[0].fourcc == 0x20363152u ? DEEP16 : 0);   /* DRM_FORMAT_R16 */
    return 0;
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
    if (t->rb) d->gl.DeleteRenderbuffers(1, &t->rb);
    d->gl.DeleteFramebuffers(1, &t->fbo);
    d->gl.DeleteTextures(1, &t->t.tex);
    HXU_FREE(t);
}

static void g_target_begin(hxu *ui, void *p) {
    gd *d = GD(ui);
    gtarget *t = p;
    flush(d);
    d->stack[d->depth++ & 15] = d->frame;
    d->frame = (gframe){ t->fbo, t->t.w, t->t.h, 1, t };
    if (d->cur_tex == t->t.tex) { d->gl.BindTexture(GL_TEXTURE_2D, d->white); d->cur_tex = d->white; }
    use_frame(d);
    d->gl.Disable(GL_SCISSOR_TEST);
    d->sc_on = 0;
    d->gl.ClearColor(0, 0, 0, 0);
    d->gl.ClearStencil(0);
    d->gl.Clear(GL_COLOR_BUFFER_BIT | (t->rb ? GL_STENCIL_BUFFER_BIT : 0));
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
    g_mask_new, g_mask_update, g_image_free, g_flush, g_image_update, g_yuv_new, g_yuv_update, g_yuv_gpu,
    g_path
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
    static const char *names[] = { "a_pos", "a_geo", "a_params", "a_color", "a_uv", "a_color2", "a_extra" };
    for (GLuint i = 0; i < 7; i++) d->gl.BindAttribLocation(d->prog, i, names[i]);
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
    d->u_cut = d->gl.GetUniformLocation(d->prog, "u_cut");
    d->gl.Uniform1f(d->u_cut, NO_CUT);
    d->u_band = d->gl.GetUniformLocation(d->prog, "u_band");
    d->gl.Uniform2f(d->u_band, 0.0f, 1.0f);
    d->cur_cs = -1;
    GLint sb = 0;
    d->gl.GetIntegerv(GL_STENCIL_BITS, &sb);
    d->win_stencil = sb > 0;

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
        { A_POS, 2, 0 }, { A_GEO, 4, 2 }, { A_PARAMS, 4, 6 }, { A_COLOR, 4, 10 }, { A_UV, 2, 14 },
        { A_COLOR2, 4, 16 }, { A_EXTRA, 4, 20 }
    };
    for (int i = 0; i < 7; i++) {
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
