/* ============================================================
 *  shapes.h -- the shape cases shared by tests/shapes.c (paths,
 *  tessellated and rasterised in software) and tests/shapes_gl.c (all of
 *  them, drawn by the GPU and read back).
 *
 *  Each case draws in white on black in a 120 x 120 dp window at 96 dpi
 *  (1 dp = 1 px), and has a reference: how much of a point is covered
 *  (0..1, times the colour's value), averaged over 8 x 8 samples a pixel
 *  for the ideal coverage of the pixel.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef SHAPES_H
#define SHAPES_H

#include "hxui.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define SW 120
#define PI_ 3.14159265358979f
#define D(v) HXU_DP(v)

typedef struct {
    const char *name;
    void  (*draw)(hxu_canvas *c);
    float (*ref)(float x, float y);   /* at a point (px); averaged over the pixel unless exact */
    int    path;                      /* drawn as a path: the headless test can check it */
    int    exact;                     /* ref is the expected value at the pixel's centre, not a coverage */
    int    cache;                     /* drawn on a cached surface (a render target) */
    float  area_tol, bad_tol;         /* allowed: total coverage off by this fraction; this many pixels off by > 0.25
                                         (the star: a pixel on a sharp point or a crossing counts as half covered) */
} scase;

/* ---- geometry for the references ---- */
static float seg_dist(float px, float py, float ax, float ay, float bx, float by, float *along) {
    float dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
    float t = l2 > 0 ? ((px - ax) * dx + (py - ay) * dy) / l2 : 0;
    if (along) *along = t;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    float ex = ax + t * dx - px, ey = ay + t * dy - py;
    return sqrtf(ex * ex + ey * ey);
}

static int winding(const float *p, int n, float x, float y) {
    int w = 0;
    for (int i = 0; i < n; i++) {
        float x0 = p[2 * i], y0 = p[2 * i + 1], x1 = p[2 * ((i + 1) % n)], y1 = p[2 * ((i + 1) % n) + 1];
        float side = (x1 - x0) * (y - y0) - (x - x0) * (y1 - y0);
        if (y0 <= y) { if (y1 > y && side > 0) w++; }
        else if (y1 <= y && side < 0) w--;
    }
    return w;
}

static void path_poly(hxu_path *p, const float *pt, int n) {
    hxu_path_move(p, D(pt[0]), D(pt[1]));
    for (int i = 1; i < n; i++) hxu_path_line(p, D(pt[2 * i]), D(pt[2 * i + 1]));
    hxu_path_close(p);
}

static hxu_path *P;   /* made by the test before drawing */

/* ---- circles and rings ---- */
static float r2_(float x, float y) { return (x - 60) * (x - 60) + (y - 60) * (y - 60); }
static void d_circle(hxu_canvas *c) {
    hxu_path_reset(P);
    hxu_path_arc(P, D(60), D(60), D(40), 0, 2 * PI_);
    hxu_path_close(P);
    hxu_fill_path(c, P, HXU_NONZERO, 0xFFFFFFFFu);
}
static float r_circle(float x, float y) { return r2_(x, y) < 1600; }

static void ring(int inner_dir, int rule, hxu_canvas *c) {
    hxu_path_reset(P);
    hxu_path_arc(P, D(60), D(60), D(40), 0, 2 * PI_);
    hxu_path_close(P);
    hxu_path_arc(P, D(60), D(60), D(20), 0, (float)inner_dir * 2 * PI_);
    hxu_path_close(P);
    hxu_fill_path(c, P, rule, 0xFFFFFFFFu);
}
static void d_ring_eo(hxu_canvas *c) { ring(1, HXU_EVENODD, c); }
static void d_ring_nz_rev(hxu_canvas *c) { ring(-1, HXU_NONZERO, c); }
static void d_ring_nz_same(hxu_canvas *c) { ring(1, HXU_NONZERO, c); }
static float r_ring(float x, float y) { float d = r2_(x, y); return d < 1600 && d > 400; }

/* ---- a pentagram, crossing itself ---- */
static float star[10];
static void star_pts(void) {
    for (int i = 0; i < 5; i++) {
        float a = -PI_ / 2 + (float)(i * 2) * 2 * PI_ / 5;
        star[2 * i] = 60 + 50 * cosf(a); star[2 * i + 1] = 62 + 50 * sinf(a);
    }
}
static void d_star_nz(hxu_canvas *c) { star_pts(); hxu_path_reset(P); path_poly(P, star, 5); hxu_fill_path(c, P, HXU_NONZERO, 0xFFFFFFFFu); }
static void d_star_eo(hxu_canvas *c) { star_pts(); hxu_path_reset(P); path_poly(P, star, 5); hxu_fill_path(c, P, HXU_EVENODD, 0xFFFFFFFFu); }
static float r_star_nz(float x, float y) { return winding(star, 5, x, y) != 0; }
static float r_star_eo(float x, float y) { return (winding(star, 5, x, y) & 1) != 0; }

/* ---- concave: an arrow ---- */
static const float arrow[] = { 10, 50, 70, 50, 70, 20, 110, 60, 70, 100, 70, 70, 10, 70 };
static void d_arrow(hxu_canvas *c) { hxu_path_reset(P); path_poly(P, arrow, 7); hxu_fill_path(c, P, HXU_NONZERO, 0xFFFFFFFFu); }
static float r_arrow(float x, float y) { return winding(arrow, 7, x, y) != 0; }

/* ---- curves: a blob of cubics, its reference flattened finely ---- */
static const float blob[] = { 20, 60,  20, 0, 100, 0, 100, 60,  100, 90, 80, 110, 60, 90,  40, 110, 20, 120, 20, 60 };
static float blob_fine[2 * 3 * 400];
static int blob_n;
static void blob_ref(void) {
    if (blob_n) return;
    for (int s = 0; s < 3; s++) {
        const float *b = &blob[s * 6];
        for (int k = 0; k < 400; k++) {
            float t = (float)k / 400, u = 1 - t;
            float b0 = u * u * u, b1 = 3 * u * u * t, b2 = 3 * u * t * t, b3 = t * t * t;
            blob_fine[2 * blob_n] = b0 * b[0] + b1 * b[2] + b2 * b[4] + b3 * b[6];
            blob_fine[2 * blob_n + 1] = b0 * b[1] + b1 * b[3] + b2 * b[5] + b3 * b[7];
            blob_n++;
        }
    }
}
static void d_blob(hxu_canvas *c) {
    blob_ref();
    hxu_path_reset(P);
    hxu_path_move(P, D(blob[0]), D(blob[1]));
    for (int s = 0; s < 3; s++) {
        const float *b = &blob[s * 6];
        hxu_path_cubic(P, D(b[2]), D(b[3]), D(b[4]), D(b[5]), D(b[6]), D(b[7]));
    }
    hxu_path_close(P);
    hxu_fill_path(c, P, HXU_NONZERO, 0xFFFFFFFFu);
}
static float r_blob(float x, float y) { return winding(blob_fine, blob_n, x, y) != 0; }

/* ---- strokes ---- */
static const float zig[] = { 10, 100, 45, 20, 80, 100, 110, 30 };
static float polyline_dist(const float *p, int n, float x, float y) {
    float m = 1e9f;
    for (int i = 0; i + 1 < n; i++) {
        float d = seg_dist(x, y, p[2 * i], p[2 * i + 1], p[2 * i + 2], p[2 * i + 3], NULL);
        if (d < m) m = d;
    }
    return m;
}
static void open_poly(const float *p, int n) {
    hxu_path_reset(P);
    hxu_path_move(P, D(p[0]), D(p[1]));
    for (int i = 1; i < n; i++) hxu_path_line(P, D(p[2 * i]), D(p[2 * i + 1]));
}
static void d_zig_round(hxu_canvas *c) { open_poly(zig, 4); hxu_stroke_path(c, P, D(12), HXU_CAP_ROUND, HXU_JOIN_ROUND, 0, 0xFFFFFFFFu); }
static float r_zig_round(float x, float y) { return polyline_dist(zig, 4, x, y) <= 6; }

/* right angles, mitered, butt ends: each segment's rectangle, the inner ends grown by half the width */
static const float steps_[] = { 10, 100, 10, 60, 60, 60, 60, 20, 110, 20 };
static void d_steps(hxu_canvas *c) { open_poly(steps_, 5); hxu_stroke_path(c, P, D(10), HXU_CAP_BUTT, HXU_JOIN_MITER, 0, 0xFFFFFFFFu); }
static float r_steps(float x, float y) {
    for (int i = 0; i < 4; i++) {
        float ax = steps_[2 * i], ay = steps_[2 * i + 1], bx = steps_[2 * i + 2], by = steps_[2 * i + 3];
        float len = sqrtf((bx - ax) * (bx - ax) + (by - ay) * (by - ay)), dx = (bx - ax) / len, dy = (by - ay) / len;
        float t = (x - ax) * dx + (y - ay) * dy, s = -(x - ax) * dy + (y - ay) * dx;
        float lo = i > 0 ? -5.0f : 0.0f, hi = len + (i < 3 ? 5.0f : 0.0f);
        if (t >= lo && t <= hi && fabsf(s) <= 5) return 1;
    }
    return 0;
}

/* a closed square, mitered: the frame between two squares */
static void d_frame(hxu_canvas *c) {
    static const float sq[] = { 20, 20, 100, 20, 100, 100, 20, 100 };
    hxu_path_reset(P);
    path_poly(P, sq, 4);
    hxu_stroke_path(c, P, D(6), HXU_CAP_BUTT, HXU_JOIN_MITER, 0, 0xFFFFFFFFu);
}
static float r_frame(float x, float y) {
    int out = x >= 17 && x <= 103 && y >= 17 && y <= 103, in = x > 23 && x < 97 && y > 23 && y < 97;
    return out && !in;
}

/* translucent and crossing itself: the crossing must not be darker */
static const float cross_[] = { 20, 20, 100, 100, 100, 20, 20, 100 };
static void d_cross(hxu_canvas *c) { open_poly(cross_, 4); hxu_stroke_path(c, P, D(10), HXU_CAP_ROUND, HXU_JOIN_ROUND, 0, HXU_RGBA(255, 255, 255, 128)); }
static float r_cross(float x, float y) { return polyline_dist(cross_, 4, x, y) <= 5 ? 128.0f / 255 : 0; }

/* thinner than a pixel: fainter, the same ink */
static const float hair[] = { 10, 15, 110, 105 };
static void d_hair(hxu_canvas *c) { open_poly(hair, 2); hxu_stroke_path(c, P, HXU_DP(0.5), HXU_CAP_BUTT, HXU_JOIN_MITER, 0, 0xFFFFFFFFu); }
static float r_hair(float x, float y) {
    float along, d = seg_dist(x, y, hair[0], hair[1], hair[2], hair[3], &along);
    return d <= 0.25f && along >= 0 && along <= 1;
}

/* turned and scaled: a circle path about the turn's centre, at half size */
static void d_turned_path(hxu_canvas *c) {
    hxu_canvas_turn(c, D(60), D(60), 0.7f, 0.5f);
    d_circle(c);
    hxu_canvas_unturn(c);
}
static float r_turned_path(float x, float y) { return r2_(x, y) < 400; }

/* a gradient across a path */
static void d_radial(hxu_canvas *c) {
    hxu_gradient g = { HXU_RADIAL, D(60), D(60), 0, 0, D(40), 0xFFFFFFFFu, 0xFF000000u };
    hxu_canvas_gradient(c, &g);
    d_circle(c);
    hxu_canvas_gradient(c, NULL);
}
static float r_radial(float x, float y) { float d = sqrtf(r2_(x, y)); return d < 40 ? 1 - d / 40 : 0; }

/* ---- shader shapes (GPU only) ---- */
static void d_line_round(hxu_canvas *c) { hxu_line(c, D(20), D(30), D(100), D(90), D(12), HXU_CAP_ROUND, 0xFFFFFFFFu); }
static float r_line_round(float x, float y) { return seg_dist(x, y, 20, 30, 100, 90, NULL) <= 6; }
static void d_line_butt(hxu_canvas *c) { hxu_line(c, D(20), D(30), D(100), D(90), D(12), HXU_CAP_BUTT, 0xFFFFFFFFu); }
static float r_line_butt(float x, float y) {
    float along, d = seg_dist(x, y, 20, 30, 100, 90, &along);
    return d <= 6 && along >= 0 && along <= 1;
}
static void d_line_square(hxu_canvas *c) { hxu_line(c, D(20), D(30), D(100), D(90), D(12), HXU_CAP_SQUARE, 0xFFFFFFFFu); }
static float r_line_square(float x, float y) {
    float dx = 80, dy = 60, l = 100, t = ((x - 20) * dx + (y - 30) * dy) / l, s = (-(x - 20) * dy + (y - 30) * dx) / l;
    return t >= -6 && t <= l + 6 && fabsf(s) <= 6;
}
static void d_ellipse(hxu_canvas *c) { hxu_fill_ellipse(c, (hxu_rect){ D(10), D(30), D(100), D(60) }, 0xFFFFFFFFu); }
static float r_ellipse(float x, float y) { float u = (x - 60) / 50, v = (y - 60) / 30; return u * u + v * v < 1; }
static void d_ring_sdf(hxu_canvas *c) { hxu_stroke_ellipse(c, (hxu_rect){ D(20), D(20), D(80), D(80) }, D(8), 0xFFFFFFFFu); }
static float r_ring_sdf(float x, float y) { float d = r2_(x, y); return d < 1600 && d > 32 * 32; }

static float arc_ref(float x, float y, float a0, float sw, int round) {
    float d = sqrtf(r2_(x, y));
    if (fabsf(d - 40) <= 5) {
        float a = atan2f(y - 60, x - 60), lo = sw > 0 ? a0 : a0 + sw, rel = a - lo;
        while (rel < 0) rel += 2 * PI_;
        while (rel >= 2 * PI_) rel -= 2 * PI_;
        if (rel <= fabsf(sw)) return 1;
    }
    if (round) {
        for (int k = 0; k < 2; k++) {
            float e = a0 + (k ? sw : 0), ex = 60 + 40 * cosf(e), ey = 60 + 40 * sinf(e);
            if ((x - ex) * (x - ex) + (y - ey) * (y - ey) <= 25) return 1;
        }
    }
    return 0;
}
static void d_arc_butt(hxu_canvas *c) { hxu_arc(c, D(60), D(60), D(40), -PI_ / 2, 4.0f, D(10), HXU_CAP_BUTT, 0xFFFFFFFFu); }
static float r_arc_butt(float x, float y) { return arc_ref(x, y, -PI_ / 2, 4.0f, 0); }
static void d_arc_round(hxu_canvas *c) { hxu_arc(c, D(60), D(60), D(40), 0.3f, -2.2f, D(10), HXU_CAP_ROUND, 0xFFFFFFFFu); }
static float r_arc_round(float x, float y) { return arc_ref(x, y, 0.3f, -2.2f, 1); }
static void d_arc_wide(hxu_canvas *c) { hxu_arc(c, D(60), D(60), D(40), 1.0f, 5.5f, D(10), HXU_CAP_BUTT, 0xFFFFFFFFu); }
static float r_arc_wide(float x, float y) { return arc_ref(x, y, 1.0f, 5.5f, 0); }

/* a rectangle turned 30 degrees about the window's middle */
static void d_turned_rect(hxu_canvas *c) {
    hxu_canvas_turn(c, D(60), D(60), PI_ / 6, 1);
    hxu_fill(c, (hxu_rect){ D(30), D(40), D(60), D(40) }, 0, 0xFFFFFFFFu);
    hxu_canvas_unturn(c);
}
static float r_turned_rect(float x, float y) {
    float a = -PI_ / 6, u = 60 + (x - 60) * cosf(a) - (y - 60) * sinf(a), v = 60 + (x - 60) * sinf(a) + (y - 60) * cosf(a);
    return u >= 30 && u <= 90 && v >= 40 && v <= 80;
}

static void d_linear(hxu_canvas *c) {
    hxu_gradient g = { HXU_LINEAR, D(10), 0, D(110), 0, 0, 0xFF000000u, 0xFFFFFFFFu };
    hxu_canvas_gradient(c, &g);
    hxu_fill(c, (hxu_rect){ D(10), D(10), D(100), D(100) }, 0, 0xFFFFFFFFu);
    hxu_canvas_gradient(c, NULL);
}
static float r_linear(float x, float y) { return x >= 10 && x <= 110 && y >= 10 && y <= 110 ? (x - 10) / 100 : 0; }

/* the shadow's own formula: smoothstep of the distance to the rectangle over the blur */
static void d_shadow(hxu_canvas *c) { hxu_shadow(c, (hxu_rect){ D(30), D(30), D(60), D(60) }, 0, D(20), 0xFFFFFFFFu); }
static float r_shadow(float x, float y) {
    x += 0.5f; y += 0.5f;
    float qx = fabsf(x - 60) - 30, qy = fabsf(y - 60) - 30;
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0, d = sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0);
    float a = fminf(fmaxf(0.5f - d / 20, 0), 1);
    return a * a * (3 - 2 * a);
}

static const scase cases[] = {
    { "circle path (convex, no stencil)", d_circle, r_circle, 1, 0, 0, 0.01f, 0 },
    { "ring, even-odd", d_ring_eo, r_ring, 1, 0, 0, 0.01f, 0 },
    { "ring, non-zero, hole reversed", d_ring_nz_rev, r_ring, 1, 0, 0, 0.01f, 0 },
    { "ring, non-zero, hole the same way (filled)", d_ring_nz_same, r_circle, 1, 0, 0, 0.01f, 0 },
    { "star, non-zero", d_star_nz, r_star_nz, 1, 0, 0, 0.01f, 8 },
    { "star, even-odd (hollow middle)", d_star_eo, r_star_eo, 1, 0, 0, 0.015f, 8 },
    { "arrow (concave)", d_arrow, r_arrow, 1, 0, 0, 0.01f, 0 },
    { "cubic blob", d_blob, r_blob, 1, 0, 0, 0.01f, 0 },
    { "stroke, round joins and caps", d_zig_round, r_zig_round, 1, 0, 0, 0.01f, 0 },
    { "stroke, miter joins, butt caps", d_steps, r_steps, 1, 0, 0, 0.01f, 0 },
    { "stroke, closed square", d_frame, r_frame, 1, 0, 0, 0.01f, 0 },
    { "translucent stroke over itself", d_cross, r_cross, 1, 0, 0, 0.02f, 0 },
    { "hairline (half a pixel)", d_hair, r_hair, 1, 0, 0, 0.06f, 0 },
    { "path, turned and scaled", d_turned_path, r_turned_path, 1, 0, 0, 0.015f, 0 },
    { "radial gradient on a path", d_radial, r_radial, 1, 0, 0, 0.02f, 0 },
    { "circle path in a cached surface", d_circle, r_circle, 1, 0, 1, 0.01f, 0 },
    { "star in a cached surface (stencil in a target)", d_star_eo, r_star_eo, 1, 0, 1, 0.015f, 8 },
    { "line, round caps", d_line_round, r_line_round, 0, 0, 0, 0.01f, 0 },
    { "line, butt caps", d_line_butt, r_line_butt, 0, 0, 0, 0.01f, 0 },
    { "line, square caps", d_line_square, r_line_square, 0, 0, 0, 0.01f, 0 },
    { "ellipse", d_ellipse, r_ellipse, 0, 0, 0, 0.01f, 0 },
    { "circle outline", d_ring_sdf, r_ring_sdf, 0, 0, 0, 0.01f, 0 },
    { "arc, butt caps", d_arc_butt, r_arc_butt, 0, 0, 0, 0.01f, 0 },
    { "arc, round caps, anticlockwise", d_arc_round, r_arc_round, 0, 0, 0, 0.01f, 0 },
    { "arc, more than half", d_arc_wide, r_arc_wide, 0, 0, 0, 0.01f, 0 },
    { "rectangle turned 30 degrees", d_turned_rect, r_turned_rect, 0, 0, 0, 0.01f, 0 },
    { "linear gradient", d_linear, r_linear, 0, 0, 0, 0.01f, 0 },
    { "shadow", d_shadow, r_shadow, 0, 1, 0, 0.01f, 0 },
};
#define NCASES ((int)(sizeof cases / sizeof cases[0]))

/* every case as a test name, in the order of cases[]: X(index, name). tests/shapes.c makes an HXTEST of
   each path case (the first 17), tests/shapes_gl.c of them all. */
#define SHAPE_PATH_CASES(X) \
    X(0, circle_path) \
    X(1, ring_evenodd) \
    X(2, ring_nonzero_hole_reversed) \
    X(3, ring_nonzero_hole_same_way) \
    X(4, star_nonzero) \
    X(5, star_evenodd) \
    X(6, arrow_concave) \
    X(7, cubic_blob) \
    X(8, stroke_round_joins_and_caps) \
    X(9, stroke_miter_joins_butt_caps) \
    X(10, stroke_closed_square) \
    X(11, translucent_stroke_over_itself) \
    X(12, hairline) \
    X(13, path_turned_and_scaled) \
    X(14, radial_gradient_on_a_path) \
    X(15, circle_path_cached) \
    X(16, star_cached)
#define SHAPE_SHADER_CASES(X) \
    X(17, line_round_caps) \
    X(18, line_butt_caps) \
    X(19, line_square_caps) \
    X(20, ellipse) \
    X(21, circle_outline) \
    X(22, arc_butt_caps) \
    X(23, arc_round_caps_anticlockwise) \
    X(24, arc_more_than_half) \
    X(25, rectangle_turned_30_degrees) \
    X(26, linear_gradient) \
    X(27, shadow)
#define SHAPE_CASES(X) SHAPE_PATH_CASES(X) SHAPE_SHADER_CASES(X)
#define SHAPE_COUNT_(k, name) + 1
_Static_assert(sizeof cases / sizeof cases[0] == 0 SHAPE_CASES(SHAPE_COUNT_), "a name for every case in cases[]");

/* the reference picture: coverage 0..1 a pixel */
static void reference(const scase *k, float *out) {
    for (int y = 0; y < SW; y++)
        for (int x = 0; x < SW; x++) {
            float v = 0;
            if (k->exact) v = k->ref((float)x, (float)y);
            else {
                for (int j = 0; j < 8; j++)
                    for (int i = 0; i < 8; i++) v += k->ref((float)x + ((float)i + 0.5f) / 8, (float)y + ((float)j + 0.5f) / 8);
                v /= 64;
            }
            out[y * SW + x] = v;
        }
}

/* how far a picture is from the reference; 0 when within the case's tolerances */
static int compare(const scase *k, const float *got, const float *want, const char *who) {
    double sg = 0, sw = 0;
    int bad = 0;
    float worst = 0;
    for (int i = 0; i < SW * SW; i++) {
        sg += got[i]; sw += want[i];
        float d = fabsf(got[i] - want[i]);
        if (d > worst) worst = d;
        if (d > 0.25f) bad++;
    }
    double area = sw > 0 ? fabs(sg - sw) / sw : sg;
    int ok = area <= k->area_tol && bad <= k->bad_tol && worst < 0.5f;
    printf("  %-48s %s ink %+.2f%%, worst %3.0f/255, %d px off by > 25%%%s\n", k->name, who,
           sw > 0 ? 100 * (sg - sw) / sw : 0.0, worst * 255, bad, ok ? "" : "   <-- FAIL");
    return !ok;
}

/* the case, its reference and where they differ (mid-gray: no difference), side by side, as a PGM */
static void write_side_by_side(const char *path, const float *got, const float *want) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P5\n%d %d\n255\n", SW * 3, SW);
    for (int y = 0; y < SW; y++)
        for (int x = 0; x < SW * 3; x++) {
            int i = y * SW + x % SW;
            float v = x < SW ? got[i] : x < 2 * SW ? want[i] : 0.5f + (got[i] - want[i]) * 2;
            fputc((int)(fminf(fmaxf(v, 0), 1) * 255 + 0.5f), f);
        }
    fclose(f);
}

#endif
