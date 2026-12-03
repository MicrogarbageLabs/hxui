/* ============================================================
 *  shaped.c -- a round desktop clock in a transparent window: no frame, a
 *  soft shadow, and clicks go through everything that isn't the clock.
 *
 *  The hands are dots (hxui draws rounded rectangles, not rotated lines):
 *  the big one is the hour, the middle one the minutes, the small one the
 *  seconds. Drag it anywhere; right-click or Esc closes it.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxui.h"

#include <math.h>
#include <stdio.h>
#include <time.h>

#define PI 3.14159265358979323846

static hxu *ui;
static int last_sec = -1;

/* a dot of diameter d dp, centred at angle a (0 = 12 o'clock, clockwise) and radius r dp from the middle */
static void dot(hxu_canvas *c, hxu_rect face, double a, double r, double d, hxu_color col) {
    double cx = face.x + face.w / 2.0 + sin(a) * HXU_DP(1) * r, cy = face.y + face.h / 2.0 - cos(a) * HXU_DP(1) * r;
    hxu_unit s = (hxu_unit)(d * HXU_DP(1));
    hxu_fill(c, (hxu_rect){ (hxu_unit)(cx - s / 2.0), (hxu_unit)(cy - s / 2.0), s, s }, s / 2, col);
}

static void draw(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    /* a soft shadow: rings fading out, a little below */
    for (int i = 8; i >= 1; i--) {
        hxu_unit g = HXU_DP(i);
        hxu_rect r = { b.x + HXU_DP(12) - g, b.y + HXU_DP(16) - g, b.w - HXU_DP(24) + 2 * g, b.h - HXU_DP(24) + 2 * g };
        hxu_fill(c, r, r.w / 2, HXU_RGBA(0, 0, 0, 10));
    }
    hxu_rect face = { b.x + HXU_DP(12), b.y + HXU_DP(12), b.w - HXU_DP(24), b.h - HXU_DP(24) };
    hxu_fill(c, face, face.w / 2, HXU_RGBA(30, 34, 44, 235));
    hxu_stroke(c, face, face.w / 2, HXU_DP(2), HXU_RGB(90, 160, 255));
    double R = (double)face.w / HXU_DP(1) / 2;
    for (int h = 0; h < 12; h++) dot(c, face, h * PI / 6, R - 14, h % 3 ? 4 : 7, HXU_RGB(170, 175, 190));
    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    double sec = t->tm_sec, min = t->tm_min + sec / 60, hr = t->tm_hour % 12 + min / 60;
    dot(c, face, hr * PI / 6, R * 0.45, 18, HXU_RGB(235, 238, 245));
    dot(c, face, min * PI / 30, R * 0.68, 12, HXU_RGB(90, 160, 255));
    dot(c, face, sec * PI / 30, R * 0.8, 6, HXU_RGB(255, 120, 90));
    last_sec = t->tm_sec;
}

static int on(hxu_surface *s, hxu_event *e) {
    if (e->type == HXU_EV_FRAME) {                     /* redraw when the second changes, not every frame */
        time_t now = time(NULL);
        if (localtime(&now)->tm_sec != last_sec) hxu_invalidate(s);
    } else if (e->type == HXU_EV_POINTER_DOWN && e->phase == HXU_PHASE_TARGET) {
        if (((hxu_pointer *)e->data)->button == HXU_BUTTON_RIGHT) hxu_quit(ui, 0);
        else hxu_window_begin_move(ui);
    } else if (e->type == HXU_EV_KEY_DOWN && ((hxu_key *)e->data)->key == HXU_KEY_ESCAPE) {
        hxu_quit(ui, 0);
    }
    return 0;
}

int main(void) {
    ui = hxu_open(&(hxu_desc){ .title = "clock", .width = HXU_DP(240), .height = HXU_DP(240),
                               .flags = HXU_WIN_TRANSPARENT | HXU_WIN_FIXED_SIZE });
    if (!ui) { fprintf(stderr, "no display\n"); return 1; }
    hxu_surface *root = hxu_root(ui);
    hxu_set_draw(root, draw);
    hxu_set_handler(root, on);
    hxu_set_flags(root, HXU_FRAME | HXU_FOCUSABLE, 0);
    int code = hxu_run(ui);
    hxu_close(ui);
    return code;
}
