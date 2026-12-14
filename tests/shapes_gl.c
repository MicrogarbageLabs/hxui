/* ============================================================
 *  shapes_gl.c -- every case in shapes.h drawn by the GPU and read back
 *  from the window, against its ideal coverage. Needs a display.
 *
 *    shapes_gl [dir]     also writes each case, its reference and the
 *                        difference side by side, dir/gl<n>.pgm
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define _DEFAULT_SOURCE
#include "shapes.h"

#include <string.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const scase *cur;
static void draw(hxu_surface *s, hxu_canvas *c) { (void)s; cur->draw(c); }

int main(int argc, char **argv) {
    hxu *ui = hxu_open(&(hxu_desc){ .title = "shapes", .width = D(SW), .height = D(SW), .dpi = 96,
                                    .background = HXU_RGB(0, 0, 0), .flags = HXU_WIN_FIXED_SIZE });
    if (!ui) { printf("shapes_gl: no display, skipped\n"); return 0; }
    int w, h;
    hxu_size_px(ui, &w, &h);
    if (w != SW || h != SW) { printf("shapes_gl: the window is %dx%d, not %dx%d: skipped\n", w, h, SW, SW); hxu_close(ui); return 0; }
    P = hxu_path_new();
    uint32_t *px = malloc(sizeof *px * SW * SW);
    static float got[SW * SW], want[SW * SW];
    printf("shapes (drawn by the GPU):\n");
    for (int k = 0; k < NCASES; k++) {
        cur = &cases[k];
        hxu_surface *s = hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .name = "case", .anchor = HXU_STRETCH,
                                                                           .draw = draw, .flags = cur->cache ? HXU_CACHE : 0 });
        for (int i = 0; i < 2; i++) hxu_step(ui, 0);
        hxu_size_px(ui, &w, &h);           /* a window manager may have changed it since (Windows widens */
        if (w != SW || h != SW) {          /* a framed window narrower than ~160 px): the reads would overrun */
            printf("shapes_gl: the window became %dx%d, not %dx%d: skipped\n", w, h, SW, SW);
            break;
        }
        CHECK(hxu_screenshot(ui, px) == 0, "screenshot");
        for (int i = 0; i < SW * SW; i++) got[i] = (float)((px[i] >> 16) & 255) / 255.0f;
        reference(cur, want);
        CHECK(!compare(cur, got, want, "gl"), "%s matches its reference", cur->name);
        if (argc > 1) {
            char fn[512];
            snprintf(fn, sizeof fn, "%s/gl%02d.pgm", argv[1], k);
            FILE *f = fopen(fn, "wb");
            if (f) {
                fprintf(f, "P5\n%d %d\n255\n", SW * 3, SW);
                for (int y = 0; y < SW; y++)
                    for (int x = 0; x < SW * 3; x++) {
                        int i = y * SW + x % SW;
                        float v = x < SW ? got[i] : x < 2 * SW ? want[i] : 0.5f + (got[i] - want[i]) * 2;
                        fputc((int)(fminf(fmaxf(v, 0), 1) * 255 + 0.5f), f);
                    }
                fclose(f);
            }
        }
        hxu_surface_free(s);
    }
    free(px);
    hxu_path_free(P);
    hxu_close(ui);
    printf(fails ? "shapes_gl: %d of %d FAILED\n" : "shapes_gl: %d checks ok\n", fails ? fails : checks, checks);
    return fails != 0;
}
