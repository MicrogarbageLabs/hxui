/* ============================================================
 *  shapes_gl.c -- every case in shapes.h drawn by the GPU and read back
 *  from the window, against its ideal coverage. Needs a display (passes
 *  with a note without one). One test a case, each in its own window, under
 *  hxci's "gpu" lock; each writes the case, its reference and their
 *  difference side by side into its output directory (gl<n>.pgm), which
 *  hxci keeps when it fails.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define _DEFAULT_SOURCE
#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "shapes_gl"
#include "check.h"
#include "shapes.h"

#include <string.h>

HXUI_TESTS_NO_LEAK_CHECK

static const scase *cur;
static void draw(hxu_surface *s, hxu_canvas *c) { (void)s; cur->draw(c); }

static void run_case(int k) {
    hxu *ui = hxu_open(&(hxu_desc){ .title = "shapes", .width = D(SW), .height = D(SW), .dpi = 96,
                                    .background = HXU_RGB(0, 0, 0), .flags = HXU_WIN_FIXED_SIZE });
    if (!ui) { hxtests_note("no display, skipped"); return; }
    int w, h;
    hxu_size_px(ui, &w, &h);
    if (w != SW || h != SW) { hxtests_note("the window is %dx%d, not %dx%d: skipped", w, h, SW, SW); hxu_close(ui); return; }
    P = hxu_path_new();
    uint32_t *px = malloc(sizeof *px * SW * SW);
    static float got[SW * SW], want[SW * SW];
    cur = &cases[k];
    hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .name = "case", .anchor = HXU_STRETCH,
                                                      .draw = draw, .flags = cur->cache ? HXU_CACHE : 0 });
    for (int i = 0; i < 2; i++) hxu_step(ui, 0);
    hxu_size_px(ui, &w, &h);           /* a window manager may have changed it since (Windows widens */
    if (w != SW || h != SW) {          /* a framed window narrower than ~160 px): the reads would overrun */
        hxtests_note("the window became %dx%d, not %dx%d: skipped", w, h, SW, SW);
    } else {
        CHECK(hxu_screenshot(ui, px) == 0, "screenshot");
        for (int i = 0; i < SW * SW; i++) got[i] = (float)((px[i] >> 16) & 255) / 255.0f;
        reference(cur, want);
        CHECK(!compare(cur, got, want, "gl"), "%s matches its reference", cur->name);
        char fn[1024];
        snprintf(fn, sizeof fn, "%s/gl%02d.pgm", hxtests_dir(), k);
        write_side_by_side(fn, got, want);
    }
    free(px);
    hxu_path_free(P);
    hxu_close(ui);
}

#define SHAPE_TEST(k, name) HXTEST(name, .lock = "gpu") { run_case(k); }
SHAPE_CASES(SHAPE_TEST)

HXTESTS_MAIN()
