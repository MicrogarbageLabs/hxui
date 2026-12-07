/* ============================================================
 *  vector.c -- the GPU's shapes, animated: shadows under cards, a spinner
 *  and a progress ring (arcs), a dial with a turning needle, a chart
 *  (a stroked path over a gradient-filled one), a star and a ring with a
 *  hole (stencil fills), lines with each cap, and turned text.
 *
 *    vector                  the window; Esc quits
 *    vector --shot out.ppm   draw one frame, save it, exit
 *    vector --bench [n]      draw n frames (300) as fast as it can, every
 *                            shape again each frame, and say what it cost
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define _DEFAULT_SOURCE
#include "hxui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PI 3.14159265f
#define D(v) HXU_DP(v)
#define BG    HXU_RGB(22, 24, 30)
#define CARD  HXU_RGB(40, 44, 56)
#define ACCENT HXU_RGB(90, 160, 255)
#define WARM  HXU_RGB(255, 170, 70)

static hxu *ui;
static hxu_font *font;
static hxu_path *path;
static float t;                       /* seconds */

static void card(hxu_canvas *c, hxu_rect r) {
    hxu_rect s = { r.x, r.y + D(6), r.w, r.h };
    hxu_shadow(c, s, D(14), D(22), HXU_RGBA(0, 0, 0, 150));
    hxu_fill(c, r, D(14), CARD);
}

static void label(hxu_canvas *c, hxu_unit x, hxu_unit y, const char *s) {
    if (font) hxu_draw_text(c, font, D(13), x, y, s, -1, HXU_RGB(170, 176, 190));
}

/* a spinner and a progress ring */
static void draw_arcs(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    card(c, b);
    label(c, D(16), D(26), "arcs");
    hxu_unit cx = b.w / 4, cy = b.h / 2 + D(10);
    hxu_arc(c, cx, cy, D(30), 0, 2 * PI, D(6), HXU_CAP_BUTT, HXU_RGBA(255, 255, 255, 30));
    hxu_arc(c, cx, cy, D(30), t * 5, 1.6f + sinf(t * 2.5f) * 1.1f, D(6), HXU_CAP_ROUND, ACCENT);
    float p = fmodf(t * 0.15f, 1.0f);
    hxu_unit px = 3 * b.w / 4;
    hxu_arc(c, px, cy, D(30), 0, 2 * PI, D(10), HXU_CAP_BUTT, HXU_RGBA(255, 255, 255, 30));
    hxu_gradient g = { HXU_LINEAR, px - D(30), 0, px + D(30), 0, 0, WARM, HXU_RGB(255, 80, 120) };
    hxu_canvas_gradient(c, &g);
    hxu_arc(c, px, cy, D(30), -PI / 2, p * 2 * PI, D(10), HXU_CAP_ROUND, 0xFFFFFFFFu);
    hxu_canvas_gradient(c, NULL);
    if (font) {
        char txt[16];
        snprintf(txt, sizeof txt, "%d%%", (int)(p * 100));
        hxu_text_metrics m = hxu_text_measure(font, D(16), txt, -1);
        hxu_draw_text(c, font, D(16), px - m.width / 2, cy + D(6), txt, -1, HXU_RGB(235, 238, 245));
    }
}

/* a dial: a radial glow, tick lines, a needle turned with the canvas */
static void draw_dial(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    card(c, b);
    label(c, D(16), D(26), "dial");
    hxu_unit cx = b.w / 2, cy = b.h / 2 + D(12), r = D(52);
    hxu_gradient g = { HXU_RADIAL, cx, cy, 0, 0, r, HXU_RGB(70, 78, 100), CARD };
    hxu_canvas_gradient(c, &g);
    hxu_fill_ellipse(c, (hxu_rect){ cx - r, cy - r, 2 * r, 2 * r }, 0xFFFFFFFFu);
    hxu_canvas_gradient(c, NULL);
    for (int i = 0; i <= 10; i++) {
        float a = PI * 0.75f + (float)i / 10 * PI * 1.5f, ca = cosf(a), sa = sinf(a);
        hxu_unit l = i % 5 ? D(6) : D(11);
        hxu_line(c, cx + (hxu_unit)(ca * (float)(r - D(4))), cy + (hxu_unit)(sa * (float)(r - D(4))),
                 cx + (hxu_unit)(ca * (float)(r - D(4) - l)), cy + (hxu_unit)(sa * (float)(r - D(4) - l)),
                 D(2), HXU_CAP_ROUND, HXU_RGB(200, 205, 220));
    }
    float v = 0.5f + 0.45f * sinf(t * 0.9f);
    hxu_canvas_turn(c, cx, cy, PI * 0.75f + v * PI * 1.5f, 1);
    hxu_line(c, cx - D(8), cy, cx + r - D(14), cy, D(4), HXU_CAP_ROUND, WARM);
    hxu_canvas_unturn(c);
    hxu_fill_ellipse(c, (hxu_rect){ cx - D(7), cy - D(7), D(14), D(14) }, HXU_RGB(235, 238, 245));
}

/* a chart: the line stroked, the area under it filled with a fading gradient */
static void draw_chart(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    card(c, b);
    label(c, D(16), D(26), "paths");
    hxu_unit x0 = D(16), x1 = b.w - D(16), y0 = D(40), y1 = b.h - D(16);
    enum { N = 48 };
    hxu_unit xs[N], ys[N];
    for (int i = 0; i < N; i++) {
        float u = (float)i / (N - 1);
        float v = 0.5f + 0.3f * sinf(u * 9 + t * 1.3f) + 0.15f * sinf(u * 23 - t * 2.1f);
        xs[i] = x0 + (hxu_unit)((float)(x1 - x0) * u);
        ys[i] = y1 - (hxu_unit)((float)(y1 - y0) * v);
    }
    hxu_path_reset(path);
    hxu_path_move(path, xs[0], y1);
    for (int i = 0; i < N; i++) hxu_path_line(path, xs[i], ys[i]);
    hxu_path_line(path, xs[N - 1], y1);
    hxu_path_close(path);
    hxu_gradient g = { HXU_LINEAR, 0, y0, 0, y1, 0, HXU_RGBA(90, 160, 255, 140), HXU_RGBA(90, 160, 255, 0) };
    hxu_canvas_gradient(c, &g);
    hxu_fill_path(c, path, HXU_NONZERO, 0xFFFFFFFFu);
    hxu_canvas_gradient(c, NULL);
    hxu_path_reset(path);
    hxu_path_move(path, xs[0], ys[0]);
    for (int i = 1; i < N; i++) hxu_path_line(path, xs[i], ys[i]);
    hxu_stroke_path(c, path, D(2.5), HXU_CAP_ROUND, HXU_JOIN_ROUND, 0, ACCENT);
}

/* stencil fills: a turning star, a ring with a hole, a curved blob; and the caps */
static void draw_fills(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    card(c, b);
    label(c, D(16), D(26), "fills and lines");
    hxu_unit cx = b.w / 6, cy = b.h / 2 + D(6);
    hxu_path_reset(path);
    for (int i = 0; i < 5; i++) {
        float a = -PI / 2 + (float)(i * 2) * 2 * PI / 5;
        hxu_unit x = cx + (hxu_unit)(cosf(a) * (float)D(34)), y = cy + (hxu_unit)(sinf(a) * (float)D(34));
        if (i) hxu_path_line(path, x, y); else hxu_path_move(path, x, y);
    }
    hxu_path_close(path);
    hxu_canvas_turn(c, cx, cy, t * 0.6f, 1);
    hxu_fill_path(c, path, HXU_EVENODD, WARM);
    hxu_canvas_unturn(c);

    hxu_unit rx = b.w / 2;
    hxu_path_reset(path);
    hxu_path_ellipse(path, (hxu_rect){ rx - D(34), cy - D(34), D(68), D(68) });
    hxu_path_rect(path, (hxu_rect){ rx - D(14), cy - D(14), D(28), D(28) }, D(6));
    hxu_fill_path(c, path, HXU_EVENODD, ACCENT);

    hxu_unit lx = 5 * b.w / 6 - D(34);
    static const int caps[3] = { HXU_CAP_BUTT, HXU_CAP_ROUND, HXU_CAP_SQUARE };
    for (int i = 0; i < 3; i++) {
        hxu_unit y = cy - D(24) + D(24) * i;
        hxu_line(c, lx, y, lx + D(68), y, D(12), caps[i], HXU_RGB(235, 238, 245));
        hxu_line(c, lx, y, lx + D(68), y, D(1), HXU_CAP_BUTT, HXU_RGB(255, 80, 120));
    }
}

/* text turned with the canvas */
static void draw_turned(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    card(c, b);
    if (!font) return;
    hxu_unit cx = b.w / 2, cy = b.h / 2;
    const char *txt = "hxui";
    hxu_text_metrics m = hxu_text_measure(font, D(28), txt, -1);
    hxu_canvas_turn(c, cx, cy, sinf(t) * 0.5f, 1 + 0.15f * sinf(t * 1.7f));
    hxu_gradient g = { HXU_LINEAR, cx - m.width / 2, 0, cx + m.width / 2, 0, 0, ACCENT, WARM };
    hxu_canvas_gradient(c, &g);
    hxu_draw_text(c, font, D(28), cx - m.width / 2, cy + D(10), txt, -1, 0xFFFFFFFFu);
    hxu_canvas_gradient(c, NULL);
    hxu_canvas_unturn(c);
}

static void draw_root(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), 0, BG); }

static hxu_surface *cards[5];
static int ncards, fixed_time;

static void redraw(void) { for (int i = 0; i < ncards; i++) hxu_invalidate(cards[i]); }

static int on_root(hxu_surface *s, hxu_event *e) {
    (void)s;
    if (e->type == HXU_EV_FRAME && !fixed_time) {
        t = (float)((hxu_frame *)e->data)->time_us / 1e6f;
        redraw();
    }
    if (e->type == HXU_EV_KEY_DOWN && ((hxu_key *)e->data)->key == HXU_KEY_ESCAPE) { hxu_quit(ui, 0); return 1; }
    return 0;
}

static void *load(const char *path_, size_t *n) {
    FILE *f = fopen(path_, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    void *p = malloc(*n);
    if (p && fread(p, 1, *n, f) != *n) { free(p); p = NULL; }
    fclose(f);
    return p;
}

/* CPU time (on Windows, clock() is wall time), and wall time */
static double cpu_s(void) { return (double)clock() / CLOCKS_PER_SEC; }
static double wall_s(void) { return (double)hxu_time_us(ui) * 1e-6; }

int main(int argc, char **argv) {
    ui = hxu_open(&(hxu_desc){ .title = "hxui vector", .width = D(640), .height = D(420), .background = BG });
    if (!ui) { fprintf(stderr, "vector: no display\n"); return 1; }
    size_t n = 0;
    const char *fp = getenv("HXU_FONT");
#ifdef _WIN32
    void *ttf = load(fp ? fp : "C:\\Windows\\Fonts\\segoeui.ttf", &n);
#else
    void *ttf = load(fp ? fp : "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", &n);
#endif
    font = ttf ? hxu_font_new(ui, ttf, n, 0) : NULL;
    path = hxu_path_new();
    hxu_surface *R = hxu_root(ui);
    hxu_set_draw(R, draw_root);
    hxu_set_handler(R, on_root);
    hxu_set_flags(R, HXU_FRAME, 0);
#define CARD_AT(nm, x0, y0, x1, y1, fn) cards[ncards++] = hxu_surface_new(R, &(hxu_surface_desc){ .name = nm, \
        .anchor = { HXU_Q16(x0), HXU_Q16(y0), HXU_Q16(x1), HXU_Q16(y1) }, \
        .l = D(10), .t = D(10), .r = D(-10), .b = D(-10), .draw = fn })
    CARD_AT("arcs", 0, 0, 0.5, 0.45, draw_arcs);
    CARD_AT("dial", 0.5, 0, 0.75, 0.45, draw_dial);
    CARD_AT("turned", 0.75, 0, 1, 0.45, draw_turned);
    CARD_AT("chart", 0, 0.45, 0.45, 1, draw_chart);
    CARD_AT("fills", 0.45, 0.45, 1, 1, draw_fills);
#undef CARD_AT
    int rc = 0;
    if (argc > 2 && !strcmp(argv[1], "--shot")) {
        fixed_time = 1;
        t = 1.3f;
        redraw();
        for (int i = 0; i < 3; i++) hxu_step(ui, 0);
        int w, h;
        hxu_size_px(ui, &w, &h);
        uint32_t *px = malloc(sizeof *px * (size_t)w * (size_t)h);
        FILE *f = fopen(argv[2], "wb");
        if (px && f && !hxu_screenshot(ui, px)) {
            fprintf(f, "P6\n%d %d\n255\n", w, h);
            for (int i = 0; i < w * h; i++) { unsigned char b[3] = { (unsigned char)(px[i] >> 16), (unsigned char)(px[i] >> 8), (unsigned char)px[i] }; fwrite(b, 1, 3, f); }
        } else rc = 1;
        if (f) fclose(f);
        free(px);
    } else if (argc > 1 && !strcmp(argv[1], "--bench")) {
        int frames = argc > 2 ? atoi(argv[2]) : 300;
        fixed_time = 1;
        for (int i = 0; i < 5; i++) { redraw(); hxu_step(ui, 0); }
        double c0 = cpu_s(), w0 = wall_s();
        for (int i = 0; i < frames; i++) { t = (float)i / 60; redraw(); hxu_step(ui, 0); }
        double c1 = cpu_s(), w1 = wall_s();
        int w, h;
        hxu_size_px(ui, &w, &h);
#ifdef _WIN32
        const char *what = "wall time";      /* clock() there */
#else
        const char *what = "CPU";
#endif
        printf("vector: %d frames at %dx%d, everything redrawn: %.2f ms %s a frame, %.1f fps (vsync may cap it)\n",
               frames, w, h, (c1 - c0) * 1000 / frames, what, frames / (w1 - w0));
    } else {
        rc = hxu_run(ui);
    }
    hxu_path_free(path);
    hxu_font_free(font);
    free(ttf);
    hxu_close(ui);
    return rc;
}
