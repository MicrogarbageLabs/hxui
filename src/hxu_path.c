/* ============================================================
 *  hxu_path.c -- paths: outlines of lines, curves and arcs, filled or
 *  stroked by the GPU.
 *
 *  A path keeps its commands in local units. Drawing flattens it in
 *  target pixels, so a curve gets as many segments as its size on the
 *  screen needs (a quarter of a pixel off at most), then:
 *
 *  - fill: one outline that is convex becomes a fan of triangles, shrunk
 *    half a pixel, with a one-pixel soft edge around it: no stencil.
 *    Anything else (concave, crossing itself, holes) goes through the
 *    stencil: fans set the winding, the soft edge is drawn outside it,
 *    and the bounds cover what's inside (gfx->path).
 *  - stroke: a strip of cross-sections along each outline, four points
 *    across (the soft edge, the full width, the soft edge), with caps and
 *    joins made of more cross-sections at the same point. A translucent
 *    stroke is drawn once per pixel, so its overlaps don't darken.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxu_internal.h"
#include <math.h>
#include <string.h>

#define TOL 0.25f                 /* how far a flattened curve may stray, px */
#define PI_F 3.14159265f

enum { P_MOVE, P_LINE, P_QUAD, P_CUBIC, P_ARC, P_CLOSE };
static const int nargs[] = { 2, 2, 4, 6, 5, 0 };

struct hxu_path { float *d; int n, cap; };

/* ---- building ------------------------------------------------------------------- */

hxu_path *hxu_path_new(void) {
    hxu_path *p = HXU_MALLOC(sizeof *p);
    if (p) memset(p, 0, sizeof *p);
    return p;
}

void hxu_path_free(hxu_path *p) {
    if (!p) return;
    HXU_FREE(p->d);
    HXU_FREE(p);
}

void hxu_path_reset(hxu_path *p) { if (p) p->n = 0; }

static void cmd(hxu_path *p, int op, const float *a) {
    if (!p) return;
    int need = p->n + 1 + nargs[op];
    if (need > p->cap) {
        int cap = p->cap ? p->cap * 2 : 64;
        while (cap < need) cap *= 2;
        float *d = HXU_MALLOC(sizeof *d * (size_t)cap);
        if (!d) return;
        if (p->n) memcpy(d, p->d, sizeof *d * (size_t)p->n);
        HXU_FREE(p->d);
        p->d = d; p->cap = cap;
    }
    p->d[p->n++] = (float)op;
    for (int i = 0; i < nargs[op]; i++) p->d[p->n++] = a[i];
}

void hxu_path_move(hxu_path *p, hxu_unit x, hxu_unit y) { float a[] = { (float)x, (float)y }; cmd(p, P_MOVE, a); }
void hxu_path_line(hxu_path *p, hxu_unit x, hxu_unit y) { float a[] = { (float)x, (float)y }; cmd(p, P_LINE, a); }
void hxu_path_quad(hxu_path *p, hxu_unit cx, hxu_unit cy, hxu_unit x, hxu_unit y) {
    float a[] = { (float)cx, (float)cy, (float)x, (float)y };
    cmd(p, P_QUAD, a);
}
void hxu_path_cubic(hxu_path *p, hxu_unit c1x, hxu_unit c1y, hxu_unit c2x, hxu_unit c2y, hxu_unit x, hxu_unit y) {
    float a[] = { (float)c1x, (float)c1y, (float)c2x, (float)c2y, (float)x, (float)y };
    cmd(p, P_CUBIC, a);
}
void hxu_path_arc(hxu_path *p, hxu_unit cx, hxu_unit cy, hxu_unit r, float a0, float sweep) {
    float a[] = { (float)cx, (float)cy, (float)r, a0, sweep };
    if (r > 0) cmd(p, P_ARC, a);
}
void hxu_path_close(hxu_path *p) { cmd(p, P_CLOSE, NULL); }

void hxu_path_rect(hxu_path *p, hxu_rect r, hxu_unit radius) {
    if (r.w <= 0 || r.h <= 0) return;
    hxu_unit m = (r.w < r.h ? r.w : r.h) / 2;
    if (radius > m) radius = m;
    if (radius <= 0) {
        hxu_path_move(p, r.x, r.y);
        hxu_path_line(p, r.x + r.w, r.y);
        hxu_path_line(p, r.x + r.w, r.y + r.h);
        hxu_path_line(p, r.x, r.y + r.h);
    } else {
        float q = PI_F * 0.5f;
        hxu_path_move(p, r.x + radius, r.y);
        hxu_path_arc(p, r.x + r.w - radius, r.y + radius, radius, -q, q);
        hxu_path_arc(p, r.x + r.w - radius, r.y + r.h - radius, radius, 0, q);
        hxu_path_arc(p, r.x + radius, r.y + r.h - radius, radius, q, q);
        hxu_path_arc(p, r.x + radius, r.y + radius, radius, 2 * q, q);
    }
    hxu_path_close(p);
}

void hxu_path_ellipse(hxu_path *p, hxu_rect r) {
    if (r.w <= 0 || r.h <= 0) return;
    float rx = (float)r.w * 0.5f, ry = (float)r.h * 0.5f, cx = (float)r.x + rx, cy = (float)r.y + ry;
    float k = 0.5522847f, kx = rx * k, ky = ry * k;      /* four cubics: within 0.03% of the ellipse */
#define U(v) ((hxu_unit)lrintf(v))
    hxu_path_move(p, U(cx + rx), U(cy));
    hxu_path_cubic(p, U(cx + rx), U(cy + ky), U(cx + kx), U(cy + ry), U(cx), U(cy + ry));
    hxu_path_cubic(p, U(cx - kx), U(cy + ry), U(cx - rx), U(cy + ky), U(cx - rx), U(cy));
    hxu_path_cubic(p, U(cx - rx), U(cy - ky), U(cx - kx), U(cy - ry), U(cx), U(cy - ry));
    hxu_path_cubic(p, U(cx + kx), U(cy - ry), U(cx + rx), U(cy - ky), U(cx + rx), U(cy));
#undef U
    hxu_path_close(p);
}

/* ---- flattening ------------------------------------------------------------------- */

typedef struct { int start, n, closed; } contour;

typedef struct {
    float   *pt;   int npt, cpt;      /* x, y pairs, px */
    contour *ct;   int nct, cct;
    hxu_vtx *fill; int nfill, cfill;
    hxu_vtx *edge; int nedge, cedge;
    hxu_vtx *edge2; int nedge2, cedge2;
    float   *sec;  int nsec, csec;    /* a stroke's cross-sections: 4 x (x, y, cov) */
    float    off[4];                  /* across a section: the soft edge, the full width, the soft edge */
    int      oom;
} scratch;

static int grow(scratch *s, void **buf, int *cap, int need, size_t size) {
    if (need <= *cap) return 1;
    int c = *cap ? *cap : 256;
    while (c < need) c *= 2;
    void *b = HXU_MALLOC(size * (size_t)c);
    if (!b) { s->oom = 1; return 0; }
    if (*buf) { memcpy(b, *buf, size * (size_t)*cap); HXU_FREE(*buf); }
    *buf = b; *cap = c;
    return 1;
}

static scratch *scratch_of(hxu *ui) {
    if (!ui->paths) {
        scratch *s = HXU_MALLOC(sizeof *s);
        if (!s) return NULL;
        memset(s, 0, sizeof *s);
        ui->paths = s;
    }
    scratch *s = ui->paths;
    s->npt = s->nct = s->nfill = s->nedge = s->nedge2 = s->nsec = 0;
    s->oom = 0;
    return s;
}

void hxu__path_free(hxu *ui) {
    scratch *s = ui->paths;
    if (!s) return;
    HXU_FREE(s->pt); HXU_FREE(s->ct); HXU_FREE(s->fill); HXU_FREE(s->edge); HXU_FREE(s->edge2); HXU_FREE(s->sec);
    HXU_FREE(s);
    ui->paths = NULL;
}

static contour *open_ct(scratch *s) {
    if (s->nct && s->ct[s->nct - 1].closed < 0) return &s->ct[s->nct - 1];   /* closed -1: still open */
    if (!grow(s, (void **)&s->ct, &s->cct, s->nct + 1, sizeof *s->ct)) return NULL;
    contour *c = &s->ct[s->nct++];
    c->start = s->npt; c->n = 0; c->closed = -1;
    return c;
}

static void add(scratch *s, float x, float y) {
    contour *c = open_ct(s);
    if (!c) return;
    if (c->n) {
        const float *l = &s->pt[2 * (s->npt - 1)];
        if (fabsf(l[0] - x) < 1e-3f && fabsf(l[1] - y) < 1e-3f) return;
    }
    if (!grow(s, (void **)&s->pt, &s->cpt, 2 * (s->npt + 1), sizeof *s->pt)) return;
    s->pt[2 * s->npt] = x; s->pt[2 * s->npt + 1] = y;
    s->npt++; c->n++;
}

static void end_ct(scratch *s, int closed) {
    if (!s->nct || s->ct[s->nct - 1].closed >= 0) return;
    contour *c = &s->ct[s->nct - 1];
    if (c->n > 1) {                                   /* closed back onto the start: drop the repeat */
        const float *a = &s->pt[2 * c->start], *b = &s->pt[2 * (c->start + c->n - 1)];
        if (fabsf(a[0] - b[0]) < 1e-3f && fabsf(a[1] - b[1]) < 1e-3f) { c->n--; s->npt--; closed = 1; }
    }
    c->closed = closed && c->n > 2;
    if (c->n < 2) { s->npt -= c->n; s->nct--; }       /* a point: nothing to draw */
}

static int steps(float n, int most) {
    int k = (int)ceilf(n);
    return k < 1 ? 1 : k > most ? most : k;
}

static void flatten(const hxu_canvas *cv, const hxu_path *p, scratch *s) {
    float sc = hxu__scale(cv), turn = cv->turned ? atan2f(cv->tb, cv->ta) : 0.0f;
    float cx = 0, cy = 0, sx = 0, sy = 0;           /* the pen and the outline's start, px */
    for (int i = 0; i < p->n;) {
        int op = (int)p->d[i];
        const float *a = &p->d[i + 1];
        i += 1 + nargs[op];
        float x, y, x1, y1, x2, y2;
        switch (op) {
        case P_MOVE:
            end_ct(s, 0);
            hxu__to_px(cv, a[0], a[1], &cx, &cy);
            sx = cx; sy = cy;
            add(s, cx, cy);
            break;
        case P_LINE:
            if (!s->nct || s->ct[s->nct - 1].closed >= 0) add(s, cx, cy);
            hxu__to_px(cv, a[0], a[1], &cx, &cy);
            add(s, cx, cy);
            break;
        case P_QUAD: {
            if (!s->nct || s->ct[s->nct - 1].closed >= 0) add(s, cx, cy);
            hxu__to_px(cv, a[0], a[1], &x1, &y1);
            hxu__to_px(cv, a[2], a[3], &x, &y);
            float ddx = cx - 2 * x1 + x, ddy = cy - 2 * y1 + y;
            int n = steps(sqrtf(sqrtf(ddx * ddx + ddy * ddy) * 0.25f / TOL), 256);
            for (int k = 1; k <= n; k++) {
                float t = (float)k / (float)n, u = 1 - t;
                add(s, u * u * cx + 2 * u * t * x1 + t * t * x, u * u * cy + 2 * u * t * y1 + t * t * y);
            }
            cx = x; cy = y;
            break;
        }
        case P_CUBIC: {
            if (!s->nct || s->ct[s->nct - 1].closed >= 0) add(s, cx, cy);
            hxu__to_px(cv, a[0], a[1], &x1, &y1);
            hxu__to_px(cv, a[2], a[3], &x2, &y2);
            hxu__to_px(cv, a[4], a[5], &x, &y);
            float ax = cx - 2 * x1 + x2, ay = cy - 2 * y1 + y2, bx = x1 - 2 * x2 + x, by = y1 - 2 * y2 + y;
            float m = sqrtf(ax * ax + ay * ay), m2 = sqrtf(bx * bx + by * by);
            int n = steps(sqrtf((m > m2 ? m : m2) * 0.75f / TOL), 256);   /* Wang's formula */
            for (int k = 1; k <= n; k++) {
                float t = (float)k / (float)n, u = 1 - t;
                float b0 = u * u * u, b1 = 3 * u * u * t, b2 = 3 * u * t * t, b3 = t * t * t;
                add(s, b0 * cx + b1 * x1 + b2 * x2 + b3 * x, b0 * cy + b1 * y1 + b2 * y2 + b3 * y);
            }
            cx = x; cy = y;
            break;
        }
        case P_ARC: {
            float ox, oy, r = a[2] * sc, a0 = a[3] + turn, sw = a[4];
            hxu__to_px(cv, a[0], a[1], &ox, &oy);
            float step = r > TOL ? 2 * acosf(1 - TOL / r) : PI_F;
            int n = steps(fabsf(sw) / step, 1024);
            r += r * (1 - cosf(sw / (float)n * 0.5f)) * 0.5f;     /* the chords straddle the circle */
            int fresh = !s->nct || s->ct[s->nct - 1].closed >= 0;
            if (fresh) { sx = ox + r * cosf(a0); sy = oy + r * sinf(a0); }
            for (int k = 0; k <= n; k++) {
                float t = a0 + sw * (float)k / (float)n;
                add(s, ox + r * cosf(t), oy + r * sinf(t));
            }
            cx = ox + r * cosf(a0 + sw); cy = oy + r * sinf(a0 + sw);
            break;
        }
        case P_CLOSE:
            end_ct(s, 1);
            cx = sx; cy = sy;
            break;
        }
    }
    end_ct(s, 0);
}

/* ---- filling ------------------------------------------------------------------------ */

static void vtx(scratch *s, hxu_vtx **buf, int *n, int *cap, float x, float y, float cov) {
    if (!grow(s, (void **)buf, cap, *n + 1, sizeof **buf)) return;
    (*buf)[(*n)++] = (hxu_vtx){ x, y, cov };
}
#define EDGE(x, y, c) vtx(s, &s->edge, &s->nedge, &s->cedge, x, y, c)
#define EDGE2(x, y, c) vtx(s, &s->edge2, &s->nedge2, &s->cedge2, x, y, c)
#define FILL(x, y)    vtx(s, &s->fill, &s->nfill, &s->cfill, x, y, 1)

static void quad_tris(scratch *s, const float *a, const float *b, const float *c, const float *d) {
    EDGE(a[0], a[1], a[2]); EDGE(b[0], b[1], b[2]); EDGE(c[0], c[1], c[2]);
    EDGE(a[0], a[1], a[2]); EDGE(c[0], c[1], c[2]); EDGE(d[0], d[1], d[2]);
}

static void quad_tris2(scratch *s, const float *a, const float *b, const float *c, const float *d) {
    EDGE2(a[0], a[1], a[2]); EDGE2(b[0], b[1], b[2]); EDGE2(c[0], c[1], c[2]);
    EDGE2(a[0], a[1], a[2]); EDGE2(c[0], c[1], c[2]); EDGE2(d[0], d[1], d[2]);
}

/* the unit normal of the edge from a to b (to the left, as y points down) */
static void normal(const float *a, const float *b, float *nx, float *ny) {
    float dx = b[0] - a[0], dy = b[1] - a[1], l = sqrtf(dx * dx + dy * dy);
    if (l < 1e-6f) { *nx = 0; *ny = 0; return; }
    *nx = dy / l; *ny = -dx / l;
}

/* the miter at a corner, from the normals either side: as long as it must be to
   keep the edges parallel, up to `most` times */
static void miter(float n0x, float n0y, float n1x, float n1y, float most, float *mx, float *my) {
    float x = (n0x + n1x) * 0.5f, y = (n0y + n1y) * 0.5f, d = x * x + y * y;
    if (d < 1e-6f) { *mx = n0x; *my = n0y; return; }
    float k = 1 / d;
    if (k > most * most) k = most * most;
    *mx = x * k; *my = y * k;
}

static float area(const float *p, int n) {
    float a = 0;
    for (int i = 0; i < n; i++) {
        const float *u = &p[2 * i], *v = &p[2 * ((i + 1) % n)];
        a += u[0] * v[1] - v[0] * u[1];
    }
    return a * 0.5f;
}

/* turns one way only, once round */
static int convex(const float *p, int n) {
    if (n < 3) return 0;
    float sign = 0, total = 0;
    for (int i = 0; i < n; i++) {
        const float *a = &p[2 * i], *b = &p[2 * ((i + 1) % n)], *c = &p[2 * ((i + 2) % n)];
        float ux = b[0] - a[0], uy = b[1] - a[1], vx = c[0] - b[0], vy = c[1] - b[1];
        float cr = ux * vy - uy * vx, dt = ux * vx + uy * vy;
        if (fabsf(cr) > 1e-6f) {
            if (sign == 0) sign = cr > 0 ? 1.0f : -1.0f;
            else if ((cr > 0) != (sign > 0)) return 0;
        }
        total += atan2f(cr, dt);
    }
    return fabsf(fabsf(total) - 2 * PI_F) < 0.1f;
}

/* a row across the outline at b, for the soft edge: b - m, b, b + m with the coverage each */
static void row(scratch *s, const float *b, float mx, float my, float c0, float c1, float c2) {
    if (!grow(s, (void **)&s->sec, &s->csec, (s->nsec + 1) * 12, sizeof *s->sec)) return;
    float *o = &s->sec[s->nsec++ * 12];
    o[0] = b[0] - mx; o[1] = b[1] - my; o[2] = c0;
    o[3] = b[0];      o[4] = b[1];      o[5] = c1;
    o[6] = b[0] + mx; o[7] = b[1] + my; o[8] = c2;
}

static void tess_fill(scratch *s, int *stencil) {
    *stencil = !(s->nct == 1 && convex(&s->pt[2 * s->ct[0].start], s->ct[0].n));
    for (int ci = 0; ci < s->nct; ci++) {
        const contour *c = &s->ct[ci];
        const float *p = &s->pt[2 * c->start];
        int n = c->n;
        if (n < 3) continue;
        float out = *stencil ? 1.0f : (area(p, n) > 0 ? 1.0f : -1.0f);   /* convex: which side is out */
        s->nsec = 0;
        for (int k = 0; k < n; k++) {
            const float *a = &p[2 * ((k + n - 1) % n)], *b = &p[2 * k], *d = &p[2 * ((k + 1) % n)];
            float n0x, n0y, n1x, n1y, mx, my;
            normal(a, b, &n0x, &n0y);
            normal(b, d, &n1x, &n1y);
            if (!*stencil) {          /* in by half a pixel (solid: the fan's edge), out by half (clear) */
                miter(n0x, n0y, n1x, n1y, 4, &mx, &my);
                row(s, b, mx * 0.5f * out, my * 0.5f * out, 1, 0, 0);
                continue;
            }
            /* half a pixel each side, the coverage how far from the outline; a sharp corner beveled */
            float hx = (n0x + n1x) * 0.5f, hy = (n0y + n1y) * 0.5f;
            if (hx * hx + hy * hy < 0.45f) {
                row(s, b, n0x * 0.5f, n0y * 0.5f, 0.5f, 0, 0.5f);
                row(s, b, n1x * 0.5f, n1y * 0.5f, 0.5f, 0, 0.5f);
            } else {
                miter(n0x, n0y, n1x, n1y, 4, &mx, &my);
                row(s, b, mx * 0.5f, my * 0.5f, 0.5f, 0, 0.5f);
            }
        }
        if (s->oom) return;
        for (int i = 0; i < s->nsec; i++) {
            const float *u = &s->sec[i * 12], *v = &s->sec[((i + 1) % s->nsec) * 12];
            if (!*stencil) quad_tris(s, &u[0], &u[6], &v[6], &v[0]);
            else {                    /* the normal's side (normal()), then the other */
                quad_tris(s, &u[3], &u[6], &v[6], &v[3]);
                quad_tris2(s, &u[0], &u[3], &v[3], &v[0]);
            }
        }
        if (*stencil)
            for (int i = 1; i + 1 < n; i++) { FILL(p[0], p[1]); FILL(p[2 * i], p[2 * i + 1]); FILL(p[2 * i + 2], p[2 * i + 3]); }
        else {                        /* the fan, inside */
            const float *f = &s->sec[0];
            for (int i = 1; i + 1 < s->nsec; i++) {
                const float *u = &s->sec[i * 12], *v = &s->sec[(i + 1) * 12];
                EDGE(f[0], f[1], 1); EDGE(u[0], u[1], 1); EDGE(v[0], v[1], 1);
            }
        }
    }
}

/* ---- stroking ------------------------------------------------------------------------- */

static const float covs[4] = { 0, 1, 1, 0 };

/* a cross-section: four points, x y each, across the stroke from the normal's far side to its near one */
static void sec4(scratch *s, const float *pt, float cov) {
    if (!grow(s, (void **)&s->sec, &s->csec, (s->nsec + 1) * 12, sizeof *s->sec)) return;
    float *o = &s->sec[s->nsec++ * 12];
    for (int k = 0; k < 4; k++) { o[3 * k] = pt[2 * k]; o[3 * k + 1] = pt[2 * k + 1]; o[3 * k + 2] = covs[k] * cov; }
}

static void section(scratch *s, float x, float y, float nx, float ny, float cov) {
    float pt[8];
    for (int k = 0; k < 4; k++) { pt[2 * k] = x + nx * s->off[k]; pt[2 * k + 1] = y + ny * s->off[k]; }
    sec4(s, pt, cov);
}

static int fan_steps(float by, float hw) {
    float r = hw + 0.5f, step = 2 * acosf(1 - TOL / (r > TOL ? r : TOL));
    return steps(fabsf(by) / (step > 0.05f ? step : 0.05f), 128);
}

/* a round cap: the half disc about p on the side the normal (nx, ny) turned by `by` / 2 points to,
   solid to hw - 0.5 and soft to hw + 0.5; it meets the sections at p with the normal (nx, ny) */
static void round_cap(scratch *s, const float *p, float nx, float ny, float by, float hw) {
    int n = fan_steps(by, hw);
    float ri = hw - 0.5f, ro = hw + 0.5f, ux = nx, uy = ny;
    for (int k = 1; k <= n; k++) {
        float t = by * (float)k / (float)n, vx = nx * cosf(t) - ny * sinf(t), vy = nx * sinf(t) + ny * cosf(t);
        float c[3] = { p[0], p[1], 1 };
        float a0[3] = { p[0] + ux * ri, p[1] + uy * ri, 1 }, a1[3] = { p[0] + vx * ri, p[1] + vy * ri, 1 };
        float b0[3] = { p[0] + ux * ro, p[1] + uy * ro, 0 }, b1[3] = { p[0] + vx * ro, p[1] + vy * ro, 0 };
        EDGE(c[0], c[1], 1); EDGE(a0[0], a0[1], 1); EDGE(a1[0], a1[1], 1);
        quad_tris(s, a0, b0, b1, a1);
        ux = vx; uy = vy;
    }
}

static void cap_start(scratch *s, const float *p, float dx, float dy, float nx, float ny, int cap, float hw) {
    if (cap == HXU_CAP_ROUND) {            /* the normal turned back through -d */
        round_cap(s, p, nx, ny, -PI_F, hw);
        section(s, p[0], p[1], nx, ny, 1);
        return;
    }
    float e = cap == HXU_CAP_SQUARE ? hw : 0;
    section(s, p[0] - dx * (e + 0.5f), p[1] - dy * (e + 0.5f), nx, ny, 0);
    section(s, p[0] - dx * (e - 0.5f), p[1] - dy * (e - 0.5f), nx, ny, 1);
}

static void cap_end(scratch *s, const float *p, float dx, float dy, float nx, float ny, int cap, float hw) {
    if (cap == HXU_CAP_ROUND) {
        section(s, p[0], p[1], nx, ny, 1);
        round_cap(s, p, nx, ny, PI_F, hw);
        return;
    }
    float e = cap == HXU_CAP_SQUARE ? hw : 0;
    section(s, p[0] + dx * (e - 0.5f), p[1] + dy * (e - 0.5f), nx, ny, 1);
    section(s, p[0] + dx * (e + 0.5f), p[1] + dy * (e + 0.5f), nx, ny, 0);
}

/* the sections at corner b, between the edge a-b and the edge b-c. The outer side
   turns (one section with a miter, two with a bevel, a fan when round); the inner
   side stays at the point where the two edges' inner sides cross, so nothing of
   the join lies inside the stroke, unless the edges are too short for that. */
static void join(scratch *s, const float *a, const float *b, const float *c, int how, float limit, float hw) {
    float n0x, n0y, n1x, n1y;
    normal(a, b, &n0x, &n0y);
    normal(b, c, &n1x, &n1y);
    float cr = n0x * n1y - n0y * n1x, dt = n0x * n1x + n0y * n1y, turn = atan2f(cr, dt);
    if (fabsf(turn) < 1e-3f) { section(s, b[0], b[1], n1x, n1y, 1); return; }
    float half = cosf(turn * 0.5f), mx, my;
    if (how == HXU_JOIN_MITER && half > 1e-3f && 1 / half <= limit) {
        miter(n0x, n0y, n1x, n1y, limit, &mx, &my);
        section(s, b[0], b[1], mx, my, 1);
        return;
    }
    float l0 = sqrtf((b[0] - a[0]) * (b[0] - a[0]) + (b[1] - a[1]) * (b[1] - a[1]));
    float l1 = sqrtf((c[0] - b[0]) * (c[0] - b[0]) + (c[1] - b[1]) * (c[1] - b[1]));
    float reach = half > 1e-3f ? (hw + 0.5f) * sqrtf(1 - half * half) / half : 1e30f;   /* how far along the edges the inner point lies */
    int n = how == HXU_JOIN_ROUND ? fan_steps(turn, hw) : 1;
    if (reach > (l0 < l1 ? l0 : l1)) {     /* too short: the whole section turns */
        section(s, b[0], b[1], n0x, n0y, 1);
        for (int k = 1; k <= n; k++) {
            float t = turn * (float)k / (float)n;
            section(s, b[0], b[1], n0x * cosf(t) - n0y * sinf(t), n0x * sinf(t) + n0y * cosf(t), 1);
        }
        return;
    }
    miter(n0x, n0y, n1x, n1y, 1e6f, &mx, &my);
    int outer = turn > 0 ? 2 : 0;          /* the rows on the outside of the turn */
    for (int k = 0; k <= n; k++) {
        float t = turn * (float)k / (float)n, nx = n0x * cosf(t) - n0y * sinf(t), ny = n0x * sinf(t) + n0y * cosf(t);
        float pt[8];
        for (int r = 0; r < 4; r++) {
            int out = r >= outer && r < outer + 2;
            pt[2 * r] = b[0] + (out ? nx : mx) * s->off[r];
            pt[2 * r + 1] = b[1] + (out ? ny : my) * s->off[r];
        }
        sec4(s, pt, 1);
    }
}

static void bands(scratch *s, int from) {
    for (int i = from; i + 1 < s->nsec; i++) {
        const float *a = &s->sec[i * 12], *b = &s->sec[(i + 1) * 12];
        for (int k = 0; k < 3; k++) quad_tris(s, &a[3 * k], &a[3 * k + 3], &b[3 * k + 3], &b[3 * k]);
    }
}

static void tess_stroke(scratch *s, float hw, int cap, int how, float limit) {
    s->off[0] = -(hw + 0.5f); s->off[1] = -(hw - 0.5f); s->off[2] = hw - 0.5f; s->off[3] = hw + 0.5f;
    for (int ci = 0; ci < s->nct; ci++) {
        const contour *c = &s->ct[ci];
        const float *p = &s->pt[2 * c->start];
        int n = c->n;
        s->nsec = 0;
        if (c->closed) {
            join(s, &p[2 * (n - 1)], &p[0], &p[2], how, limit, hw);
            memmove(&s->sec[0], &s->sec[(s->nsec - 1) * 12], sizeof *s->sec * 12);   /* start from the corner's last section */
            s->nsec = 1;
            for (int i = 1; i < n; i++) join(s, &p[2 * (i - 1)], &p[2 * i], &p[2 * ((i + 1) % n)], how, limit, hw);
            join(s, &p[2 * (n - 1)], &p[0], &p[2], how, limit, hw);
        } else {
            float nx, ny;
            normal(&p[0], &p[2], &nx, &ny);
            cap_start(s, &p[0], -ny, nx, nx, ny, cap, hw);
            for (int i = 1; i + 1 < n; i++) join(s, &p[2 * (i - 1)], &p[2 * i], &p[2 * (i + 1)], how, limit, hw);
            normal(&p[2 * (n - 2)], &p[2 * (n - 1)], &nx, &ny);
            cap_end(s, &p[2 * (n - 1)], -ny, nx, nx, ny, cap, hw);
        }
        bands(s, 0);
    }
}

/* ---- drawing --------------------------------------------------------------------------- */

static void paint(const hxu_canvas *c, hxu_color col, hxu_path_draw *d, float fade) {
    hxu_quad q;
    memset(&q, 0, sizeof q);
    hxu__paint(c, col, &q);
    d->r = q.r * fade; d->g = q.g * fade; d->b = q.b * fade; d->a = q.a * fade; d->gray = q.gray;
    d->grad = q.grad;
    d->grad.r2 *= fade; d->grad.g2 *= fade; d->grad.b2 *= fade; d->grad.a2 *= fade;
}

static int seen(const hxu_path_draw *d) { return d->a > 0 || (d->grad.kind && d->grad.a2 > 0); }

void hxu_fill_path(hxu_canvas *c, const hxu_path *p, int rule, hxu_color color) {
    hxu *ui = c->ui;
    if (!p || !p->n || !ui->gfx || !ui->gfx->path) return;
    hxu_path_draw d;
    memset(&d, 0, sizeof d);
    paint(c, color, &d, 1);
    if (!seen(&d)) return;
    scratch *s = scratch_of(ui);
    if (!s) return;
    flatten(c, p, s);
    if (!s->nct || s->oom) return;
    int stencil;
    tess_fill(s, &stencil);
    if (s->oom) return;
    if (stencil) {
        float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
        for (int i = 0; i < s->npt; i++) {
            float x = s->pt[2 * i], y = s->pt[2 * i + 1];
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
        }
        d.fill = s->fill; d.nfill = s->nfill;
        d.x0 = x0 - 1; d.y0 = y0 - 1; d.x1 = x1 + 1; d.y1 = y1 + 1;
        d.evenodd = rule == HXU_EVENODD;
        if (!d.nfill) return;
    }
    d.edge = s->edge; d.nedge = s->nedge;
    d.edge2 = s->edge2; d.nedge2 = s->nedge2;
    ui->gfx->path(ui, &d);
}

void hxu_stroke_path(hxu_canvas *c, const hxu_path *p, hxu_unit width, int cap, int join_, float miter_limit,
                     hxu_color color) {
    hxu *ui = c->ui;
    if (!p || !p->n || width <= 0 || !ui->gfx || !ui->gfx->path) return;
    float w = (float)width * hxu__scale(c), fade = 1;
    if (w < 1) { fade = w; w = 1; }                    /* thinner than a pixel: a pixel, fainter */
    hxu_path_draw d;
    memset(&d, 0, sizeof d);
    paint(c, color, &d, fade);
    if (!seen(&d)) return;
    scratch *s = scratch_of(ui);
    if (!s) return;
    flatten(c, p, s);
    if (!s->nct || s->oom) return;
    tess_stroke(s, w * 0.5f, cap, join_, miter_limit > 0 ? miter_limit : 4);
    if (s->oom || !s->nedge) return;
    d.edge = s->edge; d.nedge = s->nedge;
    d.once = !(d.a >= 0.999f && (!d.grad.kind || d.grad.a2 >= 0.999f));
    ui->gfx->path(ui, &d);
}
