/* ============================================================
 *  shapes.c -- paths without a GPU: every path case in shapes.h is
 *  tessellated by hxu_path.c, then rasterised here the way the GPU does it
 *  (sample at pixel centres, the stencil's winding, the soft edge outside
 *  it, the bounds over the inside; a translucent stroke once per pixel),
 *  and compared with the ideal coverage. Headless.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "shapes.h"
#include "../src/plat_null.h"

#include <string.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static float img[SW * SW];      /* alpha, premultiplied white over black */
static int   sten[SW * SW];      /* the winding (even-odd: its parity) */
static int   mark[SW * SW];      /* drawn by the soft edge */

/* each pixel centre a triangle covers, with the coverage there */
typedef void (*hit_fn)(int i, float cov, void *ctx);
static void raster(const hxu_vtx *t, hit_fn fn, void *ctx) {
    float x0 = fminf(t[0].x, fminf(t[1].x, t[2].x)), x1 = fmaxf(t[0].x, fmaxf(t[1].x, t[2].x));
    float y0 = fminf(t[0].y, fminf(t[1].y, t[2].y)), y1 = fmaxf(t[0].y, fmaxf(t[1].y, t[2].y));
    float area = (t[1].x - t[0].x) * (t[2].y - t[0].y) - (t[2].x - t[0].x) * (t[1].y - t[0].y);
    if (fabsf(area) < 1e-9f) return;
    for (int y = (int)floorf(y0) - 1; y <= (int)ceilf(y1); y++)
        for (int x = (int)floorf(x0) - 1; x <= (int)ceilf(x1); x++) {
            if (x < 0 || y < 0 || x >= SW || y >= SW) continue;
            float px = (float)x + 0.5f + 1.3e-4f, py = (float)y + 0.5f + 2.9e-4f;   /* off any shared edge */
            float w0 = ((t[1].x - px) * (t[2].y - py) - (t[2].x - px) * (t[1].y - py)) / area;
            float w1 = ((t[2].x - px) * (t[0].y - py) - (t[0].x - px) * (t[2].y - py)) / area;
            float w2 = 1 - w0 - w1;
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            fn(y * SW + x, w0 * t[0].cov + w1 * t[1].cov + w2 * t[2].cov, ctx);
        }
}

typedef struct { const hxu_path_draw *p; int mode; float sign; int want; } pass;
enum { WIND, EDGE_OUT, EDGE_IN, COVER, ONCE_SOLID, ONCE_EDGE, PLAIN };

static const hxu_path_draw *cur_p;
static void blend_at(int i, float a);
static void blend(int i, float a) { blend_at(i, a); }

/* the colour's value (white on black: one channel) where the gradient puts pixel i */
static float value_at(int i, float *alpha) {
    const hxu_path_draw *p = cur_p;
    float x = (float)(i % SW) + 0.5f, y = (float)(i / SW) + 0.5f, t = 0;
    *alpha = p->a;
    if (!p->grad.kind) return p->r;
    if (p->grad.kind == HXU_LINEAR) {
        float dx = p->grad.x1 - p->grad.x0, dy = p->grad.y1 - p->grad.y0;
        t = ((x - p->grad.x0) * dx + (y - p->grad.y0) * dy) / (dx * dx + dy * dy);
    } else t = sqrtf((x - p->grad.x0) * (x - p->grad.x0) + (y - p->grad.y0) * (y - p->grad.y0)) / p->grad.x1;
    t = fminf(fmaxf(t, 0), 1);
    *alpha = p->a + (p->grad.a2 - p->a) * t;
    return p->r + (p->grad.r2 - p->r) * t;
}
static void blend_at(int i, float k) {       /* k: coverage times the colour's alpha, as hit() works it out */
    float al, v = value_at(i, &al);
    float cov = al > 0 ? k / al : 0;
    img[i] = v * cov + img[i] * (1 - al * cov);
}

static void hit(int i, float cov, void *ctx) {
    pass *s = ctx;
    float a = s->p->a;
    switch (s->mode) {
    case WIND:     if (s->p->evenodd) sten[i] ^= 1; else sten[i] += (int)s->sign; break;
    case EDGE_OUT: if (!sten[i] && !mark[i]) { blend(i, a * (0.5f - cov)); mark[i] = 1; } break;
    case EDGE_IN:
        if (!mark[i] && (s->p->evenodd ? sten[i] != 0 : sten[i] == s->want)) { blend(i, a * (0.5f + cov)); mark[i] = 1; }
        break;
    case COVER:    if (sten[i] && !mark[i]) blend(i, a); sten[i] = 0; mark[i] = 0; break;
    case ONCE_SOLID: if (!sten[i] && cov >= 0.996f) { blend(i, a * cov); sten[i]++; } break;
    case ONCE_EDGE:  if (!sten[i]) { blend(i, a * cov); sten[i]++; } break;
    case PLAIN:    blend(i, a * cov); break;
    }
}

static void tris(const hxu_vtx *v, int n, pass *s) {
    for (int i = 0; i + 2 < n; i += 3) {
        const hxu_vtx *t = &v[i];
        float area = (t[1].x - t[0].x) * (t[2].y - t[0].y) - (t[2].x - t[0].x) * (t[1].y - t[0].y);
        s->sign = area > 0 ? 1.0f : -1.0f;
        raster(t, hit, s);
    }
}

static int paths;
static void on_path(const hxu_path_draw *p, void *ctx) {
    (void)ctx;
    paths++;
    cur_p = p;
    pass s = { p, 0, 0, 0 };
    if (p->nfill) {
        s.mode = WIND; tris(p->fill, p->nfill, &s);
        s.mode = EDGE_OUT; tris(p->edge, p->nedge, &s); tris(p->edge2, p->nedge2, &s);
        s.mode = EDGE_IN; s.want = -1; tris(p->edge, p->nedge, &s);
        s.want = 1; tris(p->edge2, p->nedge2, &s);
        const hxu_vtx cover[6] = { { p->x0, p->y0, 1 }, { p->x1, p->y0, 1 }, { p->x1, p->y1, 1 },
                                   { p->x0, p->y0, 1 }, { p->x1, p->y1, 1 }, { p->x0, p->y1, 1 } };
        s.mode = COVER; tris(cover, 6, &s);
    } else if (p->once) {
        s.mode = ONCE_SOLID; tris(p->edge, p->nedge, &s);
        s.mode = ONCE_EDGE; tris(p->edge, p->nedge, &s);
        memset(sten, 0, sizeof sten);
    } else {
        s.mode = PLAIN; tris(p->edge, p->nedge, &s);
    }
}

static const scase *cur;
static void draw(hxu_surface *s, hxu_canvas *c) { (void)s; cur->draw(c); }

int main(void) {
    P = hxu_path_new();
    static float want[SW * SW];
    printf("shapes (tessellated here, rasterised in software):\n");
    for (int k = 0; k < NCASES; k++) {
        if (!cases[k].path) continue;
        cur = &cases[k];
        hxu *ui = hxu_open(&(hxu_desc){ .title = "shapes", .width = D(SW), .height = D(SW), .dpi = 96 });
        hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .name = "case", .anchor = HXU_STRETCH, .draw = draw,
                                                          .flags = cur->cache ? HXU_CACHE : 0 });
        hxu_null_log *L = hxu_null_log_of(ui);
        L->path_fn = on_path;
        memset(img, 0, sizeof img);
        memset(sten, 0, sizeof sten);
        memset(mark, 0, sizeof mark);
        paths = 0;
        hxu_step(ui, 0);
        int stray = 0;
        for (int i = 0; i < SW * SW; i++) stray += sten[i] != 0 || mark[i] != 0;
        CHECK(paths >= 1, "%s: drawn as a path", cur->name);
        CHECK(stray == 0, "%s: the stencil is left clear (%d px set)", cur->name, stray);
        reference(cur, want);
        CHECK(!compare(cur, img, want, "sw"), "%s matches its reference", cur->name);
        if (getenv("SHAPES_DUMP")) {        /* the case, the reference and where they differ, side by side */
            char fn[512];
            snprintf(fn, sizeof fn, "%s/sw%02d.pgm", getenv("SHAPES_DUMP"), k);
            FILE *f = fopen(fn, "wb");
            if (f) {
                fprintf(f, "P5\n%d %d\n255\n", SW * 3, SW);
                for (int y = 0; y < SW; y++)
                    for (int x = 0; x < SW * 3; x++) {
                        int i = y * SW + x % SW;
                        float v = x < SW ? img[i] : x < 2 * SW ? want[i] : 0.5f + (img[i] - want[i]) * 2;
                        fputc((int)(fminf(fmaxf(v, 0), 1) * 255 + 0.5f), f);
                    }
                fclose(f);
            }
        }
        hxu_close(ui);
    }
    hxu_path_free(P);
    printf(fails ? "shapes: %d of %d FAILED\n" : "shapes: %d checks ok\n", fails ? fails : checks, checks);
    return fails != 0;
}
