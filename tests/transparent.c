/* tests/transparent.c -- HXU_WIN_TRANSPARENT on a real X11 desktop with a compositor.
 *
 * A solid magenta window, and a transparent window exactly over it holding an
 * opaque green disc, a half-clear white bar, and nothing else. Then:
 *  - what you see: a grab of the screen (ffmpeg's x11grab) shows magenta through
 *    the clear parts, green on the disc, the blend on the bar, soft disc edges;
 *  - what you click: the X server's input shape for the window (libXext) holds
 *    the disc and the bar, not the disc's square corners, not the clear rest.
 * Two windows flash up for a second. Needs a compositor and the ffmpeg command.
 *
 * On Windows: the same windows; clicks are checked with WindowFromPoint (the
 * layered window lets clear pixels through; not under Wine, which ignores the
 * alpha there); `transparent hold` keeps them up for 3 s and prints where, for
 * an outside screen grab. Under Wine, grab with x11grab, and use a backdrop
 * from another program: Wine shows one program's GL and layered windows
 * stacked wrongly (the opaque parts come out white), though either is right.
 */
#define _POSIX_C_SOURCE 200809L
#include "hxui.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void draw_magenta(hxu_surface *s, hxu_canvas *c);
static void draw_disc(hxu_surface *s, hxu_canvas *c);
static void draw_bar(hxu_surface *s, hxu_canvas *c);

#ifdef _WIN32
static void nap(int ms) { Sleep((DWORD)ms); }
static void draw_magenta(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), 0, HXU_RGB(255, 0, 255)); }
static void draw_disc(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), hxu_bounds(s).w / 2, HXU_RGB(0, 200, 0)); }
static void draw_bar(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), 0, HXU_RGBA(255, 255, 255, 128)); }

int main(int argc, char **argv) {
    int hold = argc > 1 && !strcmp(argv[1], "hold");
    SetProcessDPIAware();
    hxu *back = hxu_open(&(hxu_desc){ .title = "backdrop", .width = HXU_DP(300), .height = HXU_DP(200), .dpi = 96,
                                      .flags = HXU_WIN_UNDECORATED | HXU_WIN_FIXED_SIZE });
    hxu_set_draw(hxu_root(back), draw_magenta);
    hxu *ui = hxu_open(&(hxu_desc){ .title = "transparent", .width = HXU_DP(300), .height = HXU_DP(200), .dpi = 96,
                                    .flags = HXU_WIN_TRANSPARENT | HXU_WIN_FIXED_SIZE });
    CHECK(back && ui, "both open");
    if (!back || !ui) return 1;
    hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .name = "disc", .anchor = HXU_PIN(0, 0),
        .l = HXU_DP(20), .t = HXU_DP(20), .r = HXU_DP(140), .b = HXU_DP(140), .draw = draw_disc });
    hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .name = "bar", .anchor = HXU_PIN(0, 0),
        .l = HXU_DP(170), .t = HXU_DP(60), .r = HXU_DP(280), .b = HXU_DP(100), .draw = draw_bar });
    HWND bw = (HWND)hxu_window_handle(back), tw = (HWND)hxu_window_handle(ui);
    CHECK(bw && tw, "native windows");
    for (int i = 0; i < 15; i++) {
        hxu_step(back, 0);
        hxu_step(ui, 0);
        SetWindowPos(bw, HWND_TOP, 120, 120, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(tw, HWND_TOP, 120, 120, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        nap(25);
    }
    hxu_invalidate(hxu_root(ui));
    for (int i = 0; i < 5; i++) { hxu_step(back, 0); hxu_step(ui, 0); nap(30); }
    RECT br, tr;
    GetWindowRect(bw, &br);
    GetWindowRect(tw, &tr);
    CHECK(br.left == tr.left && br.top == tr.top && tr.right - tr.left == 300 && tr.bottom - tr.top == 200,
          "stacked exactly: %ld,%ld and %ld,%ld, %ldx%ld", br.left, br.top, tr.left, tr.top, tr.right - tr.left, tr.bottom - tr.top);
#define AT(x, y) WindowFromPoint((POINT){ tr.left + (x), tr.top + (y) })
    /* Wine blends layered windows but its WindowFromPoint ignores their alpha: these need real Windows */
    if (GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")) {
        printf("transparent: under Wine, clicks through clear pixels can't be checked; skipped\n");
    } else {
    CHECK(AT(80, 80) == tw, "a click on the disc is the window's");
    CHECK(AT(220, 80) == tw, "and on the half-clear bar");
    CHECK(AT(24, 24) == bw, "a click on the disc's square corner goes to the window below");
    CHECK(AT(5, 190) == bw && AT(150, 150) == bw, "and on the clear background");
    hxu_set_flags(hxu_find(ui, "/disc"), HXU_HIDDEN, 0);
    for (int i = 0; i < 3; i++) { hxu_step(ui, 0); nap(20); }
    CHECK(AT(80, 80) == bw && AT(220, 80) == tw, "hidden, the disc's clicks go through; the bar's don't");
    }
    if (hold) {
        hxu_set_flags(hxu_find(ui, "/disc"), 0, HXU_HIDDEN);
        for (int i = 0; i < 3; i++) { hxu_step(ui, 0); nap(20); }
        printf("at %ld %ld\n", tr.left, tr.top);
        fflush(stdout);
        for (int i = 0; i < 100; i++) { hxu_step(back, 0); hxu_step(ui, 0); nap(30); }
    }
    hxu_close(ui);
    hxu_close(back);
    printf(fails ? "transparent: %d of %d FAILED\n" : "transparent: %d checks ok\n", fails ? fails : checks, checks);
    return fails != 0;
}
#else
typedef struct _XDisplay Display;
typedef unsigned long Window;
typedef struct { short x, y; unsigned short width, height; } XRectangle;
static struct {
    Display *(*XOpenDisplay)(const char *);
    int (*XMoveWindow)(Display *, Window, int, int);
    int (*XRaiseWindow)(Display *, Window);
    int (*XSync)(Display *, int);
    int (*XTranslateCoordinates)(Display *, Window, Window, int, int, int *, int *, Window *);
    Window (*XDefaultRootWindow)(Display *);
    XRectangle *(*XShapeGetRectangles)(Display *, Window, int, int *, int *);
} X;

static void nap(int ms) { struct timespec t = { ms / 1000, (ms % 1000) * 1000000L }; nanosleep(&t, NULL); }

static void draw_magenta(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), 0, HXU_RGB(255, 0, 255)); }
static void draw_disc(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), hxu_bounds(s).w / 2, HXU_RGB(0, 200, 0)); }
static void draw_bar(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), 0, HXU_RGBA(255, 255, 255, 128)); }

static unsigned char *grab(int x, int y, int w, int h) {
    char cmd[256];
    snprintf(cmd, sizeof cmd, "ffmpeg -v error -f x11grab -video_size %dx%d -i \"$DISPLAY+%d,%d\" -frames:v 1 "
             "-f rawvideo -pix_fmt rgb24 - 2>/dev/null", w, h, x, y);
    FILE *f = popen(cmd, "r");
    if (!f) return NULL;
    unsigned char *px = malloc((size_t)w * h * 3);
    size_t got = px ? fread(px, 1, (size_t)w * h * 3, f) : 0;
    pclose(f);
    if (got != (size_t)w * h * 3) { free(px); return NULL; }
    return px;
}

static int in_shape(XRectangle *r, int n, int x, int y) {
    for (int i = 0; i < n; i++)
        if (x >= r[i].x && x < r[i].x + r[i].width && y >= r[i].y && y < r[i].y + r[i].height) return 1;
    return 0;
}

int main(void) {
    void *xl = dlopen("libX11.so.6", RTLD_NOW), *xe = dlopen("libXext.so.6", RTLD_NOW);
    if (!xl || !xe) { printf("transparent: no libX11/libXext, skipped\n"); return 0; }
    *(void **)&X.XOpenDisplay = dlsym(xl, "XOpenDisplay");
    *(void **)&X.XMoveWindow = dlsym(xl, "XMoveWindow");
    *(void **)&X.XRaiseWindow = dlsym(xl, "XRaiseWindow");
    *(void **)&X.XSync = dlsym(xl, "XSync");
    *(void **)&X.XTranslateCoordinates = dlsym(xl, "XTranslateCoordinates");
    *(void **)&X.XDefaultRootWindow = dlsym(xl, "XDefaultRootWindow");
    *(void **)&X.XShapeGetRectangles = dlsym(xe, "XShapeGetRectangles");
    Display *dpy = X.XOpenDisplay(NULL);
    if (!dpy) { printf("transparent: no display, skipped\n"); return 0; }

    /* 96 dpi: 1 dp is 1 px, so the numbers below are pixels */
    hxu *back = hxu_open(&(hxu_desc){ .title = "backdrop", .width = HXU_DP(300), .height = HXU_DP(200), .dpi = 96,
                                      .flags = HXU_WIN_UNDECORATED | HXU_WIN_FIXED_SIZE });
    hxu_set_draw(hxu_root(back), draw_magenta);
    hxu *ui = hxu_open(&(hxu_desc){ .title = "transparent", .width = HXU_DP(300), .height = HXU_DP(200), .dpi = 96,
                                    .flags = HXU_WIN_TRANSPARENT | HXU_WIN_FIXED_SIZE });
    CHECK(back && ui, "both open");
    if (!back || !ui) return 1;
    hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .name = "disc", .anchor = HXU_PIN(0, 0),
        .l = HXU_DP(20), .t = HXU_DP(20), .r = HXU_DP(140), .b = HXU_DP(140), .draw = draw_disc });
    hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .name = "bar", .anchor = HXU_PIN(0, 0),
        .l = HXU_DP(170), .t = HXU_DP(60), .r = HXU_DP(280), .b = HXU_DP(100), .draw = draw_bar });

    Window bw = (Window)hxu_window_handle(back), tw = (Window)hxu_window_handle(ui);
    CHECK(bw && tw, "native windows");
    for (int i = 0; i < 20; i++) {                      /* map, settle, and put them where we want */
        hxu_step(back, 0);
        hxu_step(ui, 0);
        X.XMoveWindow(dpy, bw, 120, 120);
        X.XMoveWindow(dpy, tw, 120, 120);
        X.XRaiseWindow(dpy, tw);
        X.XSync(dpy, 0);
        nap(25);
    }
    hxu_invalidate(hxu_root(ui));
    hxu_invalidate(hxu_root(back));
    for (int i = 0; i < 10; i++) { hxu_step(back, 0); hxu_step(ui, 0); nap(30); }
    int bx, by, tx, ty;
    Window child;
    X.XTranslateCoordinates(dpy, bw, X.XDefaultRootWindow(dpy), 0, 0, &bx, &by, &child);
    X.XTranslateCoordinates(dpy, tw, X.XDefaultRootWindow(dpy), 0, 0, &tx, &ty, &child);
    CHECK(bx == tx && by == ty, "stacked exactly: backdrop at %d,%d, transparent at %d,%d", bx, by, tx, ty);

    /* what you see */
    unsigned char *px = grab(tx, ty, 300, 200);
    CHECK(px != NULL, "screen grabbed");
    if (px) {
#define PX(x, y) (px + ((size_t)(y) * 300 + (x)) * 3)
#define NEAR(p, r, g, b, t) (abs((p)[0] - (r)) <= (t) && abs((p)[1] - (g)) <= (t) && abs((p)[2] - (b)) <= (t))
        unsigned char *clear = PX(5, 190), *disc = PX(80, 80), *corner = PX(24, 24), *bar = PX(220, 80), *edge = PX(37, 37);   /* on the disc's rim, at 45 degrees */
        CHECK(NEAR(clear, 255, 0, 255, 3), "clear: the window below shows through: %d %d %d", clear[0], clear[1], clear[2]);
        CHECK(NEAR(disc, 0, 200, 0, 3), "the disc is opaque green: %d %d %d", disc[0], disc[1], disc[2]);
        CHECK(NEAR(corner, 255, 0, 255, 3), "the disc's square corner is clear: %d %d %d", corner[0], corner[1], corner[2]);
        CHECK(NEAR(bar, 255, 128, 255, 4), "the bar is half white over magenta: %d %d %d", bar[0], bar[1], bar[2]);
        CHECK(edge[1] > 20 && edge[1] < 190 && edge[0] > 30, "the disc's edge is soft: %d %d %d", edge[0], edge[1], edge[2]);
        free(px);
    }

    /* what you click */
    int n = 0, order = 0;
    XRectangle *r = X.XShapeGetRectangles(dpy, tw, 2 /* ShapeInput */, &n, &order);
    CHECK(r && n > 0, "an input shape (%d rectangles)", n);
    if (r) {
        CHECK(in_shape(r, n, 80, 80), "a click on the disc is the window's");
        CHECK(in_shape(r, n, 220, 80), "and on the half-clear bar");
        CHECK(!in_shape(r, n, 24, 24), "a click on the disc's square corner goes through");
        CHECK(!in_shape(r, n, 5, 190) && !in_shape(r, n, 150, 150), "and on the clear background");
        CHECK(n < 300, "the shape is compact: %d rectangles for a disc and a bar", n);
    }

    /* the shape follows what's drawn: hide the disc, and its clicks go through */
    hxu_set_flags(hxu_find(ui, "/disc"), HXU_HIDDEN, 0);
    for (int i = 0; i < 3; i++) { hxu_step(ui, 0); nap(20); }
    X.XSync(dpy, 0);
    r = X.XShapeGetRectangles(dpy, tw, 2, &n, &order);
    CHECK(r && !in_shape(r, n, 80, 80) && in_shape(r, n, 220, 80), "hidden, the disc's clicks go through; the bar's don't");

    hxu_close(ui);
    hxu_close(back);
    printf(fails ? "transparent: %d of %d FAILED\n" : "transparent: %d checks ok\n", fails ? fails : checks, checks);
    return fails != 0;
}
#endif
