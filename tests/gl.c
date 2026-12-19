/* ============================================================
 *  gl.c -- the real renderer, read back: opens a window (X11 + GLES2),
 *  draws a known scene and checks pixels. Needs a display (passes with a
 *  note without one). Each test opens its own window, under hxci's "gpu"
 *  lock; scene_at_96dpi writes its screenshot, scene.ppm, into its output
 *  directory.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define _DEFAULT_SOURCE
#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "gl"
#include "check.h"
#include "hxui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

HXUI_TESTS_NO_LEAK_CHECK

static uint32_t *px;
static int W, H;
static uint32_t at(int x, int y) { return px[y * W + x]; }
#define R_(c) ((int)(((c) >> 16) & 255))
#define G_(c) ((int)(((c) >> 8) & 255))
#define B_(c) ((int)((c) & 255))
static int near(uint32_t c, int r, int g, int b, int tol) {
    return abs(R_(c) - r) <= tol && abs(G_(c) - g) <= tol && abs(B_(c) - b) <= tol;
}
#define RGBP(c) R_(c), G_(c), B_(c)

static void draw_red(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), 0, HXU_RGB(255, 0, 0)); }
static void draw_round(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), HXU_DP(20), HXU_RGB(0, 200, 0)); }
static void draw_ring(hxu_surface *s, hxu_canvas *c) { hxu_stroke(c, hxu_bounds(s), HXU_DP(10), HXU_DP(4), HXU_RGB(255, 255, 255)); }
static void draw_blue(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), 0, HXU_RGB(0, 0, 255)); }
static void draw_half(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), 0, HXU_RGBA(255, 255, 255, 128)); }
static hxu_image *img;
static hxu_font *font;
static void draw_text(hxu_surface *s, hxu_canvas *c) {
    (void)s;
    if (font) hxu_draw_text(c, font, HXU_DP(24), HXU_DP(10), HXU_DP(30), "HXUI text", -1, HXU_RGB(255, 60, 60));
}
static void draw_img(hxu_surface *s, hxu_canvas *c) { hxu_draw_image(c, img, hxu_bounds(s), 0); }
static hxu_image *yuv1, *yuv2;
static void draw_yuv1(hxu_surface *s, hxu_canvas *c) { hxu_draw_image(c, yuv1, hxu_bounds(s), 0); }
static void draw_yuv2(hxu_surface *s, hxu_canvas *c) { hxu_draw_image(c, yuv2, hxu_bounds(s), 0); }

static void scene(hxu *ui) {
    hxu_surface *R = hxu_root(ui);
#define S(nm, x0, y0, x1, y1, fn, fl) hxu_surface_new(R, &(hxu_surface_desc){ .name = nm, .anchor = HXU_PIN(0, 0), \
        .l = HXU_DP(x0), .t = HXU_DP(y0), .r = HXU_DP(x1), .b = HXU_DP(y1), .draw = fn, .flags = fl })
    S("red", 10, 10, 60, 40, draw_red, 0);
    S("round", 80, 10, 160, 90, draw_round, 0);
    S("ring", 180, 10, 240, 70, draw_ring, 0);
    hxu_surface *clip = S("clip", 10, 100, 60, 150, NULL, HXU_CLIP);
    hxu_surface_new(clip, &(hxu_surface_desc){ .name = "big", .anchor = HXU_PIN(0, 0),
        .l = HXU_DP(-20), .t = HXU_DP(-20), .r = HXU_DP(100), .b = HXU_DP(100), .draw = draw_blue });
    hxu_surface *gray = S("gray", 80, 100, 130, 150, draw_red, HXU_GRAYED);
    (void)gray;
    S("half", 150, 100, 200, 150, draw_half, 0);
    uint32_t pix[4] = { 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu };
    img = hxu_image_new(ui, 2, 2, pix);
    S("img", 210, 100, 250, 140, draw_img, 0);
    S("text", 0, 160, 130, 200, draw_text, 0);
    S("gtext", 130, 160, 260, 200, draw_text, HXU_GRAYED);
#undef S
}

static void write_ppm(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) { unsigned char b[3] = { (unsigned char)R_(px[i]), (unsigned char)G_(px[i]), (unsigned char)B_(px[i]) }; fwrite(b, 1, 3, f); }
    fclose(f);
}

/* the scene in a window at this DPI, drawn and read back into px; NULL (with a note) without a display.
   check: the screenshot is one of the test's checks (the scene tests), or only a precondition */
static hxu *run(float dpi, int check) {
    hxu *ui = hxu_open(&(hxu_desc){ .title = "hxui gl test", .width = HXU_DP(260), .height = HXU_DP(200),
                                    .background = HXU_RGB(16, 16, 16), .dpi = dpi, .flags = HXU_WIN_FIXED_SIZE });
    if (!ui) { hxtests_note("no display, skipped"); return NULL; }
    static void *ttf; static size_t ttf_n;
    if (!ttf) {
        const char *path = getenv("HXU_FONT") ? getenv("HXU_FONT") : "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf";
        FILE *f = fopen(path, "rb");   /* the text checks measure DejaVu Sans; without it they skip */
        if (f) { fseek(f, 0, SEEK_END); ttf_n = (size_t)ftell(f); fseek(f, 0, SEEK_SET); ttf = malloc(ttf_n); ttf_n = fread(ttf, 1, ttf_n, f); fclose(f); }
    }
    font = ttf ? hxu_font_new(ui, ttf, ttf_n, 0) : NULL;
    scene(ui);
    for (int i = 0; i < 3; i++) hxu_step(ui, 0);
    hxu_size_px(ui, &W, &H);
    px = realloc(px, sizeof(uint32_t) * (size_t)W * (size_t)H);
    if (check) CHECK(hxu_screenshot(ui, px) == 0, "screenshot");
    else SETUP(hxu_screenshot(ui, px) == 0, "screenshot");
    return ui;
}

static void finish(hxu *ui) {
    hxu_image_free(img);
    hxu_font_free(font);
    hxu_close(ui);
    img = NULL; font = NULL;
}

/* every surface of the scene cached */
static void cache_all(hxu *ui) {
    const char *names[] = { "/red", "/round", "/ring", "/clip", "/gray", "/half", "/img", "/text", "/gtext" };
    for (int i = 0; i < 9; i++) hxu_set_flags(hxu_find(ui, names[i]), HXU_CACHE, 0);
    hxu_step(ui, 0);
}

HXTEST(scene_at_96dpi, .lock = "gpu") {
    hxu *ui = run(96, 1);
    if (!ui) return;
    CHECK(W == 260 && H == 200, "window %dx%d", W, H);
    CHECK(near(at(2, 2), 16, 16, 16, 0), "background %d %d %d", RGBP(at(2, 2)));
    CHECK(near(at(35, 25), 255, 0, 0, 0), "red fill %d %d %d", RGBP(at(35, 25)));
    CHECK(near(at(10, 10), 255, 0, 0, 0) && near(at(59, 39), 255, 0, 0, 0), "red's corner pixels are in");
    CHECK(near(at(9, 25), 16, 16, 16, 0) && near(at(60, 25), 16, 16, 16, 0), "and nothing past its edges: %d %d %d / %d %d %d",
          RGBP(at(9, 25)), RGBP(at(60, 25)));
    CHECK(near(at(120, 50), 0, 200, 0, 0), "round fill");
    CHECK(near(at(81, 11), 16, 16, 16, 0), "round corner is cut: %d %d %d", RGBP(at(81, 11)));
    /* the 20-px corner arc has its centre at (100, 30) */
    uint32_t e = at(85, 16);   /* centre 19.8 px from the arc centre: about 69% covered */
    CHECK(G_(e) > 30 && G_(e) < 190, "anti-aliased arc: %d %d %d", RGBP(e));
    CHECK(near(at(210, 12), 255, 255, 255, 2) && near(at(210, 40), 16, 16, 16, 0), "stroke drawn, inside empty: %d %d %d / %d %d %d",
          RGBP(at(210, 12)), RGBP(at(210, 40)));
    CHECK(near(at(35, 125), 0, 0, 255, 0) && near(at(70, 125), 16, 16, 16, 0) && near(at(35, 95), 16, 16, 16, 0),
          "clip keeps the child inside: %d %d %d / %d %d %d", RGBP(at(35, 125)), RGBP(at(70, 125)));
    uint32_t g = at(105, 125);
    CHECK(abs(R_(g) - G_(g)) < 3 && abs(G_(g) - B_(g)) < 3 && R_(g) > 30 && R_(g) < 200, "grayed red is gray: %d %d %d", RGBP(g));
    CHECK(near(at(175, 125), 136, 136, 136, 2), "half white over 16: %d %d %d", RGBP(at(175, 125)));
    CHECK(near(at(212, 102), 255, 0, 0, 8) && near(at(248, 102), 0, 255, 0, 8) && near(at(212, 138), 0, 0, 255, 8),
          "image corners: %d %d %d / %d %d %d / %d %d %d", RGBP(at(212, 102)), RGBP(at(248, 102)), RGBP(at(212, 138)));

    /* text: the H's left stem (column 13, up from the baseline row 189) is solid text colour with
       an anti-aliased column beside it; nothing below the baseline; the grayed copy is gray */
    if (font) {
        int solid = 0, red_max = 0;
        for (int y = 176; y < 188; y++) { uint32_t c = at(13, y); solid += near(c, 255, 60, 60, 12); }
        CHECK(R_(at(12, 184)) > 40 && R_(at(12, 184)) < 240, "the stem's edge is anti-aliased: %d", R_(at(12, 184)));
        for (int x = 0; x < 130; x++) for (int y = 160; y < 200; y++) if (R_(at(x, y)) > red_max) red_max = R_(at(x, y));
        CHECK(solid >= 10, "the H stem is solid text colour (%d of 12 rows)", solid);
        CHECK(near(at(60, 197), 16, 16, 16, 0), "nothing below the baseline where no letter descends: %d %d %d", RGBP(at(60, 197)));
        int grays = 0, colored = 0;
        for (int x = 130; x < 260; x++) for (int y = 160; y < 200; y++) {
            uint32_t c = at(x, y);
            if (R_(c) > 40) { if (abs(R_(c) - G_(c)) < 4 && abs(G_(c) - B_(c)) < 4) grays++; else colored++; }
        }
        CHECK(grays > 100 && colored == 0, "grayed text is all gray (%d gray px, %d coloured)", grays, colored);
    } else hxtests_note("no DejaVu Sans, text checks skipped");
    char path[1024];
    snprintf(path, sizeof path, "%s/scene.ppm", hxtests_dir());
    write_ppm(path);
    finish(ui);
}

/* the same scene with every surface cached: the same pixels */
HXTEST(cached_matches_uncached, .lock = "gpu") {
    hxu *ui = run(96, 0);
    if (!ui) return;
    uint32_t *plain = malloc(sizeof(uint32_t) * (size_t)W * (size_t)H);
    memcpy(plain, px, sizeof(uint32_t) * (size_t)W * (size_t)H);
    cache_all(ui);
    hxu_screenshot(ui, px);
    int diff = 0, maxd = 0;
    for (int i = 0; i < W * H; i++) {
        int d = abs(R_(px[i]) - R_(plain[i])) + abs(G_(px[i]) - G_(plain[i])) + abs(B_(px[i]) - B_(plain[i]));
        if (d > 3) diff++;
        if (d > maxd) maxd = d;
    }
    CHECK(diff == 0, "cached matches uncached: %d pixels differ (max %d)", diff, maxd);
    free(plain);
    finish(ui);
}

/* hxu_image_update: one pixel, from rows with padding, into the (cached) image */
HXTEST(image_update, .lock = "gpu") {
    hxu *ui = run(96, 0);
    if (!ui) return;
    cache_all(ui);
    {
        uint8_t rows[2 * 12] = { 0 };
        rows[12 + 4 + 0] = 255; rows[12 + 4 + 2] = 255; rows[12 + 4 + 3] = 255;   /* (1, 1) magenta */
        CHECK(hxu_image_update(img, 1, 0, 1, 2, rows + 4, 12) == 0, "image update accepted");
        CHECK(hxu_image_update(img, 1, 1, 2, 1, rows, 0) != 0, "an update past the edge is refused");
        hxu_invalidate(hxu_find(ui, "/img"));
        hxu_step(ui, 0);
        hxu_screenshot(ui, px);
        CHECK(near(at(248, 138), 255, 0, 255, 8) && near(at(248, 102), 16, 16, 16, 8) && near(at(212, 102), 255, 0, 0, 8),
              "updated pixels show (one now transparent), the rest stay: %d %d %d / %d %d %d", RGBP(at(248, 138)), RGBP(at(248, 102)));
    }
    finish(ui);
}

/* YUV 4:2:0, converted in the shader. A 4x4 image, its quarters BT.601 limited-range
   red, green, blue and white (chroma 2x2, one sample a quarter); then a BT.709 full-range
   one: Y 128, U 128, V 200 is R 128 + 1.5748 * 72, G 128 - 0.4681 * 72, B 128 */
HXTEST(yuv_images, .lock = "gpu") {
    hxu *ui = run(96, 0);
    if (!ui) return;
    cache_all(ui);
    {
        static const uint8_t Y[16] = { 81, 81, 145, 145,  81, 81, 145, 145,  41, 41, 235, 235,  41, 41, 235, 235 };
        static const uint8_t U[4] = { 90, 54, 240, 128 }, V[4] = { 240, 34, 110, 128 };
        yuv1 = hxu_image_new_yuv(ui, 4, 4, HXU_YUV_BT601);
        CHECK(yuv1 && hxu_image_update_yuv(yuv1, Y, 0, U, 0, V, 0) == 0, "a 601 YUV image");
        CHECK(hxu_image_update(yuv1, 0, 0, 1, 1, Y, 0) != 0, "RGBA updates are refused on it");
        uint8_t y2[4] = { 128, 128, 128, 128 }, u2 = 128, v2 = 200;
        yuv2 = hxu_image_new_yuv(ui, 2, 2, HXU_YUV_BT709 | HXU_YUV_FULL_RANGE);
        CHECK(yuv2 && hxu_image_update_yuv(yuv2, y2, 2, &u2, 1, &v2, 1) == 0, "a 709 full-range YUV image");
        hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .name = "yuv1", .anchor = HXU_PIN(0, 0),
            .l = HXU_DP(10), .t = HXU_DP(10), .r = HXU_DP(50), .b = HXU_DP(50), .draw = draw_yuv1 });
        hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .name = "yuv2", .anchor = HXU_PIN(0, 0),
            .l = HXU_DP(70), .t = HXU_DP(10), .r = HXU_DP(90), .b = HXU_DP(30), .draw = draw_yuv2 });
        hxu_step(ui, 0);
        hxu_screenshot(ui, px);
        CHECK(near(at(13, 13), 255, 0, 0, 6), "601 red: %d %d %d", RGBP(at(13, 13)));
        CHECK(near(at(47, 13), 0, 255, 0, 6), "601 green: %d %d %d", RGBP(at(47, 13)));
        CHECK(near(at(13, 47), 0, 0, 255, 6), "601 blue: %d %d %d", RGBP(at(13, 47)));
        CHECK(near(at(47, 47), 255, 255, 255, 3), "601 white: %d %d %d", RGBP(at(47, 47)));
        CHECK(near(at(80, 20), 241, 94, 128, 3), "709 full range: %d %d %d", RGBP(at(80, 20)));
        hxu_set_flags(hxu_find(ui, "/yuv1"), HXU_GRAYED, 0);
        hxu_step(ui, 0);
        hxu_screenshot(ui, px);
        uint32_t gy = at(13, 13);
        CHECK(abs(R_(gy) - G_(gy)) < 3 && abs(G_(gy) - B_(gy)) < 3, "grayed YUV is gray: %d %d %d", RGBP(gy));
        hxu_image_free(yuv1);
        hxu_image_free(yuv2);
    }
    finish(ui);
}

/* 192 dpi: twice the pixels, the same picture */
HXTEST(scene_at_192dpi, .lock = "gpu") {
    hxu *ui = run(192, 1);
    if (!ui) return;
    CHECK(W == 520 && H == 400, "192 dpi window %dx%d", W, H);
    CHECK(near(at(70, 50), 255, 0, 0, 0) && near(at(19, 50), 16, 16, 16, 0) && near(at(20, 50), 255, 0, 0, 0),
          "red at twice the scale: %d %d %d", RGBP(at(19, 50)));
    if (font) {
        int best = 0;
        for (int x = 20; x < 34; x++) {
            int solid = 0;
            for (int y = 352; y < 376; y++) solid += near(at(x, y), 255, 60, 60, 12);
            if (solid > best) best = solid;
        }
        CHECK(best >= 22, "text at 192 dpi: the H stem is twice as tall (%d of 24 rows)", best);
    }
    finish(ui);
}

HXTESTS_MAIN()
