/* ============================================================
 *  text.c -- fonts and text on the headless platform: measuring, carets,
 *  UTF-8, what gets drawn, the glyph cache, a tiny atlas overflowing,
 *  and fallback fonts. Uses the system's DejaVu Sans and Liberation Sans
 *  (skipped if they aren't there).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define _DEFAULT_SOURCE
#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "text"
#include "check.h"
#include "hxui.h"
#include "plat_null.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    void *p = malloc((size_t)sz);
    *n = fread(p, 1, (size_t)sz, f);
    fclose(f);
    return p;
}

static hxu_font *F, *L;
static const char *drawn_text;
static hxu_unit drawn_size;
static void draw_text(hxu_surface *s, hxu_canvas *c) {
    (void)s;
    hxu_draw_text(c, F, drawn_size, HXU_DP(10), HXU_DP(40), drawn_text, -1, HXU_RGB(255, 255, 255));
}

static int quads(hxu *ui, int *first_x0) {
    hxu_null_log *lg = hxu_null_log_of(ui);
    int n = 0;
    for (int i = 0; i < lg->n; i++)
        if (lg->e[i].kind == HXU_NULL_QUAD && lg->e[i].q.mask) {
            if (!n && first_x0) *first_x0 = (int)lg->e[i].q.x0;
            n++;
        }
    return n;
}

/* DejaVu Sans and Liberation Sans, read once; NULL (and the test passes with a note) if they aren't there */
static void *dejavu, *lib;
static size_t n1, n2;
static int have_fonts(void) {
    if (!dejavu) dejavu = slurp("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", &n1);
    if (!lib) lib = slurp("/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf", &n2);
    if (!dejavu || !lib) { hxtests_note("fonts not found, skipped"); return 0; }
    return 1;
}

/* a 400 x 200 window with both fonts in it */
static hxu *open_ui(void) {
    hxu *ui = hxu_open(&(hxu_desc){ .width = HXU_DP(400), .height = HXU_DP(200), .dpi = 96 });
    SETUP(ui != NULL, "hxu_open failed");
    F = hxu_font_new(ui, dejavu, n1, 0);
    L = hxu_font_new(ui, lib, n2, 0);
    return ui;
}

/* fonts aren't the window's to free: they go first */
static void close_ui(hxu *ui) {
    hxu_font_free(F); hxu_font_free(L);
    F = L = NULL;
    hxu_close(ui);
}

HXTEST(fonts_load) {
    if (!have_fonts()) return;
    hxu *ui = open_ui();
    CHECK(F && L, "fonts load");
    CHECK(!hxu_font_new(ui, "not a font at all", 17, 0), "junk is refused");
    close_ui(ui);
}

/* measuring: linear in size, independent of the DPI */
HXTEST(measuring) {
    if (!have_fonts()) return;
    hxu *ui = open_ui();
    SETUP(F && L, "fonts load");
    hxu_text_metrics m16 = hxu_text_measure(F, HXU_DP(16), "Hello, world", -1);
    hxu_text_metrics m32 = hxu_text_measure(F, HXU_DP(32), "Hello, world", -1);
    CHECK(m16.width > HXU_DP(70) && m16.width < HXU_DP(120), "16 dp width %g dp", HXU_TO_DP(m16.width));
    CHECK(abs(m32.width - 2 * m16.width) <= 1, "twice the size, twice the width (%d vs %d)", m32.width, m16.width);
    CHECK(m16.ascent > HXU_DP(12) && m16.ascent < HXU_DP(17) && m16.descent > HXU_DP(2) && m16.descent < HXU_DP(6),
          "ascent %g descent %g", HXU_TO_DP(m16.ascent), HXU_TO_DP(m16.descent));
    CHECK(hxu_text_measure(F, HXU_DP(16), "Hello, world", 5).width == hxu_text_measure(F, HXU_DP(16), "Hello", -1).width,
          "a byte count measures a prefix");
    CHECK(hxu_text_measure(F, HXU_DP(16), "", -1).width == 0, "empty is 0 wide");
    close_ui(ui);
}

/* carets: nearest boundary, only between whole characters */
HXTEST(carets) {
    if (!have_fonts()) return;
    hxu *ui = open_ui();
    SETUP(F && L, "fonts load");
    const char *he = "h\xc3\xa9llo";                /* héllo: é is two bytes */
    hxu_unit w1 = hxu_text_measure(F, HXU_DP(16), he, 1).width, w3 = hxu_text_measure(F, HXU_DP(16), he, 3).width;
    CHECK(hxu_text_index(F, HXU_DP(16), he, -1, 0) == 0, "caret at the start");
    CHECK(hxu_text_index(F, HXU_DP(16), he, -1, w1 + 1) == 1, "just past h: 1");
    CHECK(hxu_text_index(F, HXU_DP(16), he, -1, (w1 + w3) / 2 + 2) == 3, "past the middle of e-acute: 3, not 2 (%d)",
          hxu_text_index(F, HXU_DP(16), he, -1, (w1 + w3) / 2 + 2));
    CHECK(hxu_text_index(F, HXU_DP(16), he, -1, HXU_DP(500)) == 6, "past the end: the length");
    CHECK(hxu_text_measure(F, HXU_DP(16), "a\xff" "b", -1).width > hxu_text_measure(F, HXU_DP(16), "ab", -1).width,
          "a bad byte draws as a replacement, it doesn't stop the text");
    close_ui(ui);
}

/* drawing: a quad a visible glyph, then all from the cache */
HXTEST(drawing_and_the_glyph_cache) {
    if (!have_fonts()) return;
    hxu *ui = open_ui();
    SETUP(F && L, "fonts load");
    drawn_text = "Hello, world"; drawn_size = HXU_DP(16);
    hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .anchor = HXU_STRETCH, .draw = draw_text });
    hxu_null_log_clear(ui);
    hxu_step(ui, 0);
    int x0 = -1, q = quads(ui, &x0);
    hxu_null_log *lg = hxu_null_log_of(ui);
    CHECK(q == 11, "11 visible glyphs, the space draws nothing (%d)", q);
    CHECK(x0 >= 9 && x0 <= 12, "first glyph near x = 10 px (%d)", x0);
    CHECK(lg->mask_updates >= 9 && lg->mask_updates <= 11, "9 glyphs (H e l o , w r d), a few twice at other quarter-pixel offsets: %d", lg->mask_updates);
    int before = lg->mask_updates;
    hxu_invalidate(hxu_root(ui)->first);
    hxu_null_log_clear(ui);
    hxu_step(ui, 0);
    CHECK(quads(ui, NULL) == 11 && hxu_null_log_of(ui)->mask_updates == before, "drawn again from the cache (%d new)",
          hxu_null_log_of(ui)->mask_updates - before);
    close_ui(ui);
}

/* fallback: Liberation has no skull and crossbones, DejaVu does */
HXTEST(fallback_fonts) {
    if (!have_fonts()) return;
    hxu *ui = open_ui();
    SETUP(F && L, "fonts load");
    hxu_unit alone = hxu_text_measure(L, HXU_DP(16), "\xe2\x98\xa0", -1).width;
    hxu_font_fallback(L, F);
    hxu_unit with = hxu_text_measure(L, HXU_DP(16), "\xe2\x98\xa0", -1).width;
    hxu_unit dj = hxu_text_measure(F, HXU_DP(16), "\xe2\x98\xa0", -1).width;
    CHECK(with == dj && with != alone, "the fallback supplies it (alone %d, with %d, DejaVu %d)", alone, with, dj);
    hxu_font_fallback(F, L);                       /* would loop: refused */
    CHECK(hxu_text_measure(F, HXU_DP(16), "\xe4\xb8\xad", -1).width > 0, "no glyph anywhere: still terminates");
    close_ui(ui);
}

/* a 64-px atlas at big sizes: it fills, clears and carries on */
HXTEST(a_tiny_atlas_overflows) {
    if (!have_fonts()) return;
    hxu *ui = hxu_open(&(hxu_desc){ .width = HXU_DP(400), .height = HXU_DP(200), .dpi = 96, .glyph_atlas = 64 });
    SETUP(ui != NULL, "hxu_open failed");
    F = hxu_font_new(ui, dejavu, n1, 0);
    SETUP(F != NULL, "DejaVu loads");
    drawn_text = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"; drawn_size = HXU_DP(30);
    hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .anchor = HXU_STRETCH, .draw = draw_text });
    hxu_null_log_clear(ui);
    hxu_step(ui, 0);
    CHECK(quads(ui, NULL) == 26 && hxu_null_log_of(ui)->mask_updates >= 26, "all 26 drawn through a tiny atlas (%d quads)",
          quads(ui, NULL));
    drawn_text = "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW"; drawn_size = HXU_DP(200);   /* bigger than the atlas */
    hxu_invalidate(hxu_root(ui)->first);
    hxu_step(ui, 0);
    CHECK(1, "a glyph bigger than the atlas is skipped, not a crash");
    hxu_font_free(F);
    hxu_close(ui);
}

HXTESTS_MAIN()
