/* ============================================================
 *  core.c -- hxui's core on the headless platform: layout, DPI, events,
 *  graying, hit tests, capture, focus, caching, freeing during events,
 *  threads, and the recorder replaying at another DPI and size.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define _DEFAULT_SOURCE
#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "core"
#include "check.h"
#include "hxui.h"
#include "plat_null.h"
#include <math.h>

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static hxu *open_ui(float dpi, float w_dp, float h_dp) {
    hxu *ui = hxu_open(&(hxu_desc){ .width = HXU_DP(w_dp), .height = HXU_DP(h_dp), .dpi = dpi,
                                    .background = HXU_RGB(0, 0, 0) });
    SETUP(ui != NULL, "hxu_open failed");
    return ui;
}

#define EQR(r, X, Y, W, H) ((r).x == HXU_DP(X) && (r).y == HXU_DP(Y) && (r).w == HXU_DP(W) && (r).h == HXU_DP(H))
#define PR(r) HXU_TO_DP((r).x), HXU_TO_DP((r).y), HXU_TO_DP((r).w), HXU_TO_DP((r).h)

/* ---- an event log ---------------------------------------------------------- */
static char evlog[8192];
static void logf_(const char *s) { if (strlen(evlog) + strlen(s) + 2 < sizeof evlog) { strcat(evlog, s); strcat(evlog, ";"); } }

static int logger(hxu_surface *s, hxu_event *e) {
    char b[128];
    const char *ph = e->phase == HXU_PHASE_CAPTURE ? "c" : e->phase == HXU_PHASE_TARGET ? "t" : "b";
    snprintf(b, sizeof b, "%s:%s:%s", hxu_name(s) ? hxu_name(s) : "root", hxu_event_name(hxu_surface_ui(s), e->type), ph);
    logf_(b);
    intptr_t consume = (intptr_t)hxu_user(s);
    return consume && e->phase == HXU_PHASE_TARGET;
}

/* ---- layout ------------------------------------------------------------------- */
static hxu_rect last_resize;
static int resizes;
static int on_resize(hxu_surface *s, hxu_event *e) {
    (void)s;
    if (e->type == HXU_EV_RESIZE) { last_resize = *(hxu_rect *)e->data; resizes++; }
    return 0;
}

HXTEST(layout) {
    hxu *ui = open_ui(96, 400, 300);
    hxu_surface *R = hxu_root(ui);
    hxu_surface *pin = hxu_surface_new(R, &(hxu_surface_desc){ .name = "pin", .anchor = HXU_PIN(0.5, 0.5),
        .l = HXU_DP(-40), .t = HXU_DP(-10), .r = HXU_DP(40), .b = HXU_DP(10) });
    hxu_surface *fill = hxu_surface_new(R, &(hxu_surface_desc){ .name = "fill", .anchor = HXU_STRETCH,
        .l = HXU_DP(8), .t = HXU_DP(8), .r = HXU_DP(-8), .b = HXU_DP(-8), .on = on_resize });
    hxu_surface *bar = hxu_surface_new(R, &(hxu_surface_desc){ .name = "bar", .anchor = HXU_STRETCH_H(1.0),
        .l = 0, .t = HXU_DP(-24), .r = 0, .b = 0 });
    hxu_surface *corner = hxu_surface_new(R, &(hxu_surface_desc){ .name = "corner", .anchor = HXU_PIN(1, 0),
        .l = HXU_DP(-20), .t = 0, .r = 0, .b = HXU_DP(20) });
    hxu_step(ui, 0);
    CHECK(EQR(hxu_layout_rect(pin), 160, 140, 80, 20), "pin %g %g %g %g", PR(hxu_layout_rect(pin)));
    CHECK(EQR(hxu_layout_rect(fill), 8, 8, 384, 284), "fill %g %g %g %g", PR(hxu_layout_rect(fill)));
    CHECK(EQR(hxu_layout_rect(bar), 0, 276, 400, 24), "bar %g %g %g %g", PR(hxu_layout_rect(bar)));
    CHECK(EQR(hxu_layout_rect(corner), 380, 0, 20, 20), "corner %g %g %g %g", PR(hxu_layout_rect(corner)));
    CHECK(resizes == 1 && last_resize.w == HXU_DP(384), "first layout announces the size (%d)", resizes);

    hxu_feed_resize(ui, 600, 500);           /* px at 96 dpi = dp */
    hxu_step(ui, 0);
    CHECK(EQR(hxu_layout_rect(pin), 260, 240, 80, 20), "pin after resize %g %g %g %g", PR(hxu_layout_rect(pin)));
    CHECK(EQR(hxu_layout_rect(fill), 8, 8, 584, 484), "fill after resize");
    CHECK(EQR(hxu_layout_rect(bar), 0, 476, 600, 24), "bar after resize");
    CHECK(EQR(hxu_layout_rect(corner), 580, 0, 20, 20), "corner after resize");
    CHECK(resizes == 2 && last_resize.w == HXU_DP(584) && last_resize.h == HXU_DP(484), "resize event %d", resizes);

    /* scale lock: content laid out at 100 x 50, scaled to fit 584 x 484 -> 5.84, centred */
    hxu_surface *lock = hxu_surface_new(fill, &(hxu_surface_desc){ .name = "lock", .anchor = HXU_STRETCH,
        .design_w = HXU_DP(100), .design_h = HXU_DP(50), .flags = HXU_SCALE_LOCK });
    hxu_surface *dot = hxu_surface_new(lock, &(hxu_surface_desc){ .name = "dot", .anchor = HXU_PIN(0, 0),
        .l = HXU_DP(50), .t = HXU_DP(25), .r = HXU_DP(60), .b = HXU_DP(35) });
    hxu_step(ui, 0);
    CHECK(hxu_bounds(lock).w == HXU_DP(100) && hxu_bounds(lock).h == HXU_DP(50), "design size is the content size");
    /* dot's centre-left at design (50, 30) -> window: fill at 8 + (584 - 584)/2 + 50*5.84 = 300, y 8 + (484 - 292)/2 + 25*5.84 */
    hxu_surface *h = hxu_find(ui, "/fill/lock/dot");
    CHECK(h == dot, "find by path");
    float ppu = hxu_px_per_unit(ui);
    (void)ppu;
    /* hit the middle of dot: design (55, 30) */
    float x = 8 + 55 * 5.84f, y = 8 + (484 - 50 * 5.84f) / 2 + 30 * 5.84f;
    hxu_surface *got = NULL;
    (void)got;
    hxu_set_flags(dot, 0, 0);
    hxu_close(ui);
    (void)x; (void)y;
}

/* ---- DPI: the same layout in units, twice the pixels, the same hits ---------- */
static int clicks;
static hxu_unit click_x, click_y;
static int count_down(hxu_surface *s, hxu_event *e) {
    (void)s;
    if (e->type == HXU_EV_POINTER_DOWN && e->phase == HXU_PHASE_TARGET) {
        clicks++;
        click_x = ((hxu_pointer *)e->data)->x; click_y = ((hxu_pointer *)e->data)->y;
    }
    return 0;
}

HXTEST(dpi) {
    hxu *ui = open_ui(96, 400, 300);
    hxu_surface *b = hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .name = "b", .anchor = HXU_PIN(0, 0),
        .l = HXU_DP(100), .t = HXU_DP(100), .r = HXU_DP(200), .b = HXU_DP(150), .on = count_down });
    hxu_step(ui, 0);
    clicks = 0;
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 110, 120, 1, 0);
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 110, 120, 1, 0);
    CHECK(clicks == 1 && click_x == HXU_DP(10) && click_y == HXU_DP(20), "click at 96 dpi: %d (%g, %g)", clicks,
          HXU_TO_DP(click_x), HXU_TO_DP(click_y));
    hxu_feed_dpi(ui, 192);
    hxu_feed_resize(ui, 800, 600);
    hxu_step(ui, 0);
    CHECK(EQR(hxu_layout_rect(b), 100, 100, 100, 50), "units unchanged at 192 dpi");
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 220, 240, 1, 0);
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 220, 240, 1, 0);
    CHECK(clicks == 2 && click_x == HXU_DP(10) && click_y == HXU_DP(20), "click at 192 dpi lands on the same spot (%g, %g)",
          HXU_TO_DP(click_x), HXU_TO_DP(click_y));
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 110, 120, 1, 0);   /* the old pixels now miss */
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 110, 120, 1, 0);
    CHECK(clicks == 2, "old pixel position misses at 192 dpi");
    hxu_close(ui);
}

/* ---- dispatch, custom events, graying, hidden, custom hit --------------------- */
static int round_hit(hxu_surface *s, hxu_unit x, hxu_unit y) {
    hxu_rect b = hxu_bounds(s);
    int64_t dx = x - b.w / 2, dy = y - b.h / 2, r = b.w / 2;
    return dx * dx + dy * dy <= r * r;
}

HXTEST(events) {
    hxu *ui = open_ui(96, 400, 300);
    hxu_surface *R = hxu_root(ui);
    R->on = logger;                     /* (internal, test only) */
    hxu_surface *panel = hxu_surface_new(R, &(hxu_surface_desc){ .name = "panel", .anchor = HXU_STRETCH, .on = logger });
    hxu_surface *btn = hxu_surface_new(panel, &(hxu_surface_desc){ .name = "btn", .anchor = HXU_PIN(0, 0),
        .l = HXU_DP(10), .t = HXU_DP(10), .r = HXU_DP(60), .b = HXU_DP(40), .on = logger });
    hxu_surface_new(panel, &(hxu_surface_desc){ .name = "round", .anchor = HXU_PIN(0, 0),
        .l = HXU_DP(100), .t = HXU_DP(100), .r = HXU_DP(140), .b = HXU_DP(140), .on = logger, .hit = round_hit });
    hxu_step(ui, 0);

    evlog[0] = 0;
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 20, 20, 1, 0);
    CHECK(!strcmp(evlog, "btn:enter:t;root:pointer.down:c;panel:pointer.down:c;btn:pointer.down:t;panel:pointer.down:b;root:pointer.down:b;"),
          "capture, target, bubble: %s", evlog);
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 20, 20, 1, 0);

    btn->user = (void *)1;              /* consume at the target */
    evlog[0] = 0;
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 20, 20, 1, 0);
    CHECK(!strcmp(evlog, "root:pointer.down:c;panel:pointer.down:c;btn:pointer.down:t;"), "consumed: %s", evlog);
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 20, 20, 1, 0);
    btn->user = NULL;

    hxu_evt mine = hxu_event_id(ui, "my.thing");
    CHECK(mine >= HXU_EV_BUILTIN_COUNT && hxu_event_id(ui, "my.thing") == mine, "interned id %u", mine);
    CHECK(hxu_event_id(ui, "pointer.down") == HXU_EV_POINTER_DOWN, "built-in names resolve");
    evlog[0] = 0;
    int payload = 7;
    hxu_emit(btn, mine, &payload, sizeof payload);
    CHECK(!strcmp(evlog, "root:my.thing:c;panel:my.thing:c;btn:my.thing:t;panel:my.thing:b;root:my.thing:b;"), "custom: %s", evlog);

    /* graying the panel grays the button: no input, drawn gray */
    hxu_set_flags(panel, HXU_GRAYED, 0);
    CHECK(hxu_state(btn) & HXU_GRAYED, "gray is inherited");
    evlog[0] = 0;
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 20, 20, 1, 0);
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 20, 20, 1, 0);
    CHECK(!strstr(evlog, "pointer.down"), "a grayed button gets no press: %s", evlog);
    hxu_set_flags(panel, 0, HXU_GRAYED);
    evlog[0] = 0;
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 20, 20, 1, 0);
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 20, 20, 1, 0);
    CHECK(strstr(evlog, "btn:pointer.down:t"), "ungrayed it does: %s", evlog);

    /* hidden: not hit (the press goes to the panel) */
    hxu_set_flags(btn, HXU_HIDDEN, 0);
    evlog[0] = 0;
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 20, 20, 1, 0);
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 20, 20, 1, 0);
    CHECK(strstr(evlog, "panel:pointer.down:t") && !strstr(evlog, "btn:pointer"), "hidden passes through: %s", evlog);
    hxu_set_flags(btn, 0, HXU_HIDDEN);

    /* a round surface: its corner is the panel's */
    evlog[0] = 0;
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 102, 102, 1, 0);
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 102, 102, 1, 0);
    CHECK(strstr(evlog, "panel:pointer.down:t") && !strstr(evlog, "round:pointer"), "round corner misses: %s", evlog);
    evlog[0] = 0;
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 120, 120, 1, 0);
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 120, 120, 1, 0);
    CHECK(strstr(evlog, "round:pointer.down:t"), "round centre hits: %s", evlog);

    /* capture: a drag that leaves the button stays with it */
    evlog[0] = 0;
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 20, 20, 1, 0);
    hxu_feed_pointer(ui, HXU_EV_POINTER_MOVE, 300, 250, 0, 0);
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 300, 250, 1, 0);
    CHECK(strstr(evlog, "btn:pointer.move:t") && strstr(evlog, "btn:pointer.up:t"), "captured drag: %s", evlog);
    evlog[0] = 0;
    hxu_feed_pointer(ui, HXU_EV_POINTER_MOVE, 300, 250, 0, 0);
    CHECK(strstr(evlog, "panel:pointer.move:t"), "released after up: %s", evlog);
    hxu_close(ui);
}

/* ---- focus and keys --------------------------------------------------------------- */
HXTEST(focus) {
    hxu *ui = open_ui(96, 400, 300);
    hxu_surface *field = hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .name = "field", .anchor = HXU_PIN(0, 0),
        .l = 0, .t = 0, .r = HXU_DP(100), .b = HXU_DP(30), .flags = HXU_FOCUSABLE, .on = logger });
    hxu_surface *inner = hxu_surface_new(field, &(hxu_surface_desc){ .name = "inner", .anchor = HXU_STRETCH, .on = logger });
    (void)inner;
    hxu_step(ui, 0);
    evlog[0] = 0;
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 50, 15, 1, 0);   /* on the child: the focusable parent takes it */
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 50, 15, 1, 0);
    CHECK(hxu_focused(ui) == field && strstr(evlog, "field:focus:t"), "focus: %s", evlog);
    evlog[0] = 0;
    hxu_feed_key(ui, HXU_EV_KEY_DOWN, 'a', 38, 0, 0);
    hxu_feed_text(ui, "a");
    CHECK(strstr(evlog, "field:key.down:t") && strstr(evlog, "field:text:t"), "keys to the focus: %s", evlog);
    evlog[0] = 0;
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 300, 200, 1, 0);
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 300, 200, 1, 0);
    CHECK(!hxu_focused(ui) && strstr(evlog, "field:blur:t"), "a press elsewhere blurs: %s", evlog);
    hxu_close(ui);
}

/* ---- drawing: gray, alpha, clip, cache ------------------------------------------------ */
static int draws_a, draws_b;
static void draw_a(hxu_surface *s, hxu_canvas *c) { (void)s; draws_a++; hxu_fill(c, hxu_bounds(s), HXU_DP(4), HXU_RGB(255, 0, 0)); }
static void draw_b(hxu_surface *s, hxu_canvas *c) { (void)s; draws_b++; hxu_fill(c, hxu_bounds(s), 0, HXU_RGBA(0, 0, 255, 128)); }

static int count(hxu *ui, int kind, int target) {
    hxu_null_log *L = hxu_null_log_of(ui);
    int n = 0;
    for (int i = 0; i < L->n; i++) if (L->e[i].kind == kind && (target < 0 || L->e[i].target == target)) n++;
    return n;
}

static const hxu_quad *first_quad(hxu *ui, int target) {
    hxu_null_log *L = hxu_null_log_of(ui);
    for (int i = 0; i < L->n; i++) if (L->e[i].kind == HXU_NULL_QUAD && L->e[i].target == target) return &L->e[i].q;
    return NULL;
}

HXTEST(drawing) {
    hxu *ui = open_ui(192, 200, 100);       /* 2 px per dp */
    hxu_surface *a = hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .name = "a", .anchor = HXU_PIN(0, 0),
        .l = HXU_DP(10), .t = HXU_DP(10), .r = HXU_DP(60), .b = HXU_DP(40), .draw = draw_a, .flags = HXU_CLIP });
    hxu_surface *b = hxu_surface_new(a, &(hxu_surface_desc){ .name = "b", .anchor = HXU_PIN(0, 0),
        .l = HXU_DP(-5), .t = HXU_DP(-5), .r = HXU_DP(20), .b = HXU_DP(20), .draw = draw_b });
    hxu_step(ui, 0);
    const hxu_quad *q = first_quad(ui, 0);
    CHECK(q && q->x0 == 20 && q->y0 == 20 && q->x1 == 120 && q->y1 == 80 && q->radius == 8, "a at 2x: %g %g %g %g r%g",
          q ? q->x0 : -1, q ? q->y0 : -1, q ? q->x1 : -1, q ? q->y1 : -1, q ? q->radius : -1);
    CHECK(count(ui, HXU_NULL_SCISSOR, 0) >= 2, "a clips its children");

    /* gray and alpha reach the quads */
    hxu_null_log_clear(ui);
    hxu_set_flags(a, HXU_GRAYED, 0);
    hxu_set_visual(b, &(hxu_visual){ .scale = 1, .alpha = 0.5f, .tint = 0xFFFFFFFF });
    hxu_step(ui, 0);
    hxu_null_log *L = hxu_null_log_of(ui);
    int grays = 0;
    float b_alpha = -1;
    for (int i = 0; i < L->n; i++)
        if (L->e[i].kind == HXU_NULL_QUAD) { grays += L->e[i].q.gray == 1; if (L->e[i].q.b > 0) b_alpha = L->e[i].q.a; }
    CHECK(grays == 2, "both quads gray (%d)", grays);
    CHECK(b_alpha > 0.24f && b_alpha < 0.26f, "b at half of its 128 alpha: %g", b_alpha);
    hxu_set_flags(a, 0, HXU_GRAYED);

    /* nothing changed: nothing drawn, nothing presented */
    int pres = hxu_null_presents(ui);
    hxu_null_log_clear(ui);
    hxu_step(ui, 0);
    CHECK(hxu_null_presents(ui) == pres + 1 && count(ui, HXU_NULL_QUAD, -1) > 0, "a change draws");
    hxu_null_log_clear(ui);
    hxu_step(ui, 0);
    CHECK(hxu_null_presents(ui) == pres + 1 && count(ui, HXU_NULL_QUAD, -1) == 0, "no change, no frame");

    /* cache: drawn once into its texture, composited after */
    hxu_set_flags(a, HXU_CACHE, 0);
    draws_a = draws_b = 0;
    hxu_null_log_clear(ui);
    hxu_step(ui, 0);
    CHECK(draws_a == 1 && draws_b == 1 && count(ui, HXU_NULL_QUAD, 1) == 2 && count(ui, HXU_NULL_QUAD, 0) == 1,
          "cache filled (a%d b%d, in it %d, on screen %d)", draws_a, draws_b, count(ui, HXU_NULL_QUAD, 1), count(ui, HXU_NULL_QUAD, 0));
    const hxu_quad *c = first_quad(ui, 0);
    CHECK(c && c->img && c->x0 == 20 && c->x1 == 120, "composited where a is");
    /* moving a (a visual change) composites again without drawing again */
    hxu_set_visual(a, &(hxu_visual){ .dx = HXU_DP(5), .scale = 1.5f, .alpha = 1, .tint = 0xFFFFFFFF });
    hxu_null_log_clear(ui);
    hxu_step(ui, 0);
    c = first_quad(ui, 0);
    CHECK(draws_a == 1 && draws_b == 1 && c && c->x1 - c->x0 == 150, "scaled cache reused (a%d, width %g)", draws_a,
          c ? c->x1 - c->x0 : -1);
    /* changing a child redraws the cache */
    hxu_invalidate(b);
    hxu_step(ui, 0);
    CHECK(draws_a == 2 && draws_b == 2, "child change redraws the cache (a%d b%d)", draws_a, draws_b);
    hxu_close(ui);
}

/* ---- freeing a surface from its own handler ------------------------------------------- */
static int self_free(hxu_surface *s, hxu_event *e) {
    if (e->type == HXU_EV_POINTER_DOWN && e->phase == HXU_PHASE_TARGET) hxu_surface_free(hxu_parent(s));
    return 0;
}

HXTEST(freeing_in_a_handler) {
    hxu *ui = open_ui(96, 200, 200);
    hxu_surface *box = hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .name = "box", .anchor = HXU_STRETCH, .on = logger });
    hxu_surface_new(box, &(hxu_surface_desc){ .name = "x", .anchor = HXU_STRETCH, .on = self_free, .flags = HXU_FOCUSABLE });
    hxu_step(ui, 0);
    evlog[0] = 0;
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 50, 50, 1, 0);
    CHECK(strstr(evlog, "box:pointer.down:b"), "the event finished bubbling: %s", evlog);
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 50, 50, 1, 0);
    hxu_step(ui, 0);
    CHECK(!hxu_find(ui, "/box") && !hxu_focused(ui), "gone, focus cleared");
    hxu_close(ui);
}

/* ---- threads: posts and the lock --------------------------------------------------------- */
static atomic_int posted;
static void bump(hxu *ui, void *arg) { (void)ui; (void)arg; atomic_fetch_add(&posted, 1); }
static hxu *TU;
static hxu_surface *TS;
static atomic_int locked_ok;
static atomic_int posters_done;

static void *poster(void *arg) {
    (void)arg;
    for (int i = 0; i < 2000; i++) while (hxu_post(TU, bump, NULL)) ;
    for (int i = 0; i < 50; i++) {
        hxu_lock(TU);
        hxu_set_flags(TS, (i & 1) ? HXU_GRAYED : 0, (i & 1) ? 0 : HXU_GRAYED);
        hxu_unlock(TU);
        atomic_fetch_add(&locked_ok, 1);
    }
    atomic_fetch_add(&posters_done, 1);
    return NULL;
}

HXTEST(threads) {
    TU = open_ui(96, 200, 200);
    TS = hxu_surface_new(hxu_root(TU), &(hxu_surface_desc){ .name = "t", .anchor = HXU_STRETCH, .draw = draw_a });
    pthread_t th[3];
    for (int i = 0; i < 3; i++) pthread_create(&th[i], NULL, poster, NULL);
    /* until the posters finish, or 20 s: a count of steps is no measure, as a loaded
       machine can run any number of them while the posters aren't scheduled */
    uint64_t until = hxu_time_us(TU) + 20000000;
    while (atomic_load(&posters_done) < 3 && hxu_time_us(TU) < until) hxu_step(TU, 1);
    int gave_up = atomic_load(&posters_done) < 3;
    if (gave_up) hxu_unlock(TU);            /* or a poster waiting in hxu_lock never returns to be joined */
    for (int i = 0; i < 3; i++) pthread_join(th[i], NULL);
    if (gave_up) hxu_lock(TU);
    CHECK(!gave_up, "the posters finished in 20 s");
    hxu_step(TU, 0);
    CHECK(atomic_load(&posted) == 6000, "posts run on the UI thread: %d", atomic_load(&posted));
    CHECK(atomic_load(&locked_ok) == 150, "locked access between frames: %d", atomic_load(&locked_ok));
    hxu_close(TU);
}

/* ---- the recorder: record at 96 dpi, replay at 144 dpi in another size ------------------ */
static char rec[16384];
static void rec_line(void *ctx, const char *line) { (void)ctx; strcat(rec, line); strcat(rec, "\n"); }

static char trace[8192];
static int tracer(hxu_surface *s, hxu_event *e) {
    if (e->phase != HXU_PHASE_TARGET) return 0;
    char b[160];
    if (e->type <= HXU_EV_WHEEL && e->type >= HXU_EV_POINTER_DOWN) {
        hxu_pointer *p = e->data;
        if (e->type == HXU_EV_POINTER_MOVE && !p->buttons) return 0;   /* hover: not recorded */
        hxu_rect r = hxu_bounds(s);
        /* positions as a fraction of the surface, to 1%: what should survive any size and DPI */
        snprintf(b, sizeof b, "%s %s %d %d %d|", hxu_name(s), hxu_event_name(hxu_surface_ui(s), e->type),
                 (int)(100.0 * p->x / r.w + 0.5), (int)(100.0 * p->y / r.h + 0.5), p->button);
    } else if (e->type == HXU_EV_KEY_DOWN || e->type == HXU_EV_KEY_UP) {
        snprintf(b, sizeof b, "%s %s %u|", hxu_name(s), hxu_event_name(hxu_surface_ui(s), e->type), ((hxu_key *)e->data)->key);
    } else if (e->type == HXU_EV_TEXT) {
        snprintf(b, sizeof b, "%s text %s|", hxu_name(s), ((hxu_text *)e->data)->utf8);
    } else return 0;
    if (strlen(trace) + strlen(b) < sizeof trace) strcat(trace, b);
    return 0;
}

static hxu *rec_ui(float dpi, float w, float h) {
    hxu *ui = open_ui(dpi, w, h);
    hxu_surface *R = hxu_root(ui);
    hxu_surface *side = hxu_surface_new(R, &(hxu_surface_desc){ .name = "side", .anchor = { 0, 0, HXU_Q16(0.3), 65536 },
        .on = tracer });
    hxu_surface_new(side, &(hxu_surface_desc){ .name = "ok", .anchor = HXU_PIN(0.5, 1),
        .l = HXU_DP(-30), .t = HXU_DP(-40), .r = HXU_DP(30), .b = HXU_DP(-10), .on = tracer });
    hxu_surface_new(R, &(hxu_surface_desc){ .name = "canvas", .anchor = { HXU_Q16(0.3), 0, 65536, 65536 },
        .l = HXU_DP(10), .t = HXU_DP(10), .r = HXU_DP(-10), .b = HXU_DP(-10), .on = tracer, .flags = HXU_FOCUSABLE });
    hxu_step(ui, 0);
    return ui;
}

/* the recording and what it traced, kept in the test's output directory for the replay */
static void save(const char *dir, const char *name, const char *text) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    SETUP(f != NULL, "can't open %s", path);
    fputs(text, f);
    fclose(f);
}
static void load(const char *dir, const char *name, char *buf, size_t size) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    SETUP(f != NULL, "can't open %s", path);
    size_t n = fread(buf, 1, size - 1, f);
    buf[n] = 0;
    fclose(f);
}

HXTEST(recorder_records, .outputs = 1) {
    hxu *ui = rec_ui(96, 500, 300);
    rec[0] = 0; trace[0] = 0;
    hxu_record_start(ui, rec_line, NULL);
    hxu_surface *ok = hxu_find(ui, "/side/ok"), *cv = hxu_find(ui, "/canvas");
    hxu_rect okr = hxu_layout_rect(ok), cvr = hxu_layout_rect(cv);
    (void)okr; (void)cvr;
    /* press "ok" at its centre: side is 150 wide, ok is 60 x 30 at (45, 260) dp */
    hxu_step(ui, 0);
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 75, 275, 1, 0);
    hxu_step(ui, 0);
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 75, 275, 1, 0);
    hxu_step(ui, 0);
    /* a drag across the canvas (160..490 x 10..290 dp), hover first (not recorded) */
    hxu_feed_pointer(ui, HXU_EV_POINTER_MOVE, 200, 50, 0, 0);
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 193, 38, 1, 0);
    for (int i = 1; i <= 5; i++) { hxu_step(ui, 0); hxu_feed_pointer(ui, HXU_EV_POINTER_MOVE, 193 + 33.0f * i, 38 + 28.0f * i, 0, 0); }
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 358, 178, 1, 0);
    hxu_step(ui, 0);
    hxu_feed_key(ui, HXU_EV_KEY_DOWN, 'x', 53, 0, 0);
    hxu_feed_text(ui, "x");
    hxu_feed_wheel(ui, 300, 100, 0, 2, 0);
    hxu_step(ui, 0);
    hxu_record_stop(ui);
    save(hxtests_dir(), "script.txt", rec);
    save(hxtests_dir(), "trace.txt", trace);
    hxu_close(ui);
    CHECK(strstr(rec, "1 down /side/ok 0.5") && strstr(rec, "8 up /canvas 0.6") && strstr(rec, "9 text 78") &&
          !strstr(rec, "drag /canvas 0.12"), "recorded against the surfaces, no hover:\n%s", rec);
}

/* the same script at 144 dpi in a bigger window: the layout differs in pixels and units */
HXTEST(recorder_replays_at_144dpi, .deps = { "recorder_records" }) {
    static char first[8192];
    load(hxtests_dep_dir("recorder_records"), "script.txt", rec, sizeof rec);
    load(hxtests_dep_dir("recorder_records"), "trace.txt", first, sizeof first);
    hxu *ui2 = rec_ui(144, 900, 400);
    trace[0] = 0;
    int bad = hxu_replay(ui2, rec);
    CHECK(bad == 0, "script parses (%d bad)", bad);
    for (int i = 0; i < 100 && hxu_replaying(ui2); i++) hxu_step(ui2, 0);
    CHECK(!hxu_replaying(ui2) && hxu_replay_missed(ui2) == 0, "replay finished, nothing missed");
    CHECK(!strcmp(first, trace), "the same events on the same surfaces at the same places\nrecorded: %s\nreplayed: %s", first, trace);
    hxu_close(ui2);
}

/* a synthesised glide: down, eased moves, up, with the pointer captured */
HXTEST(recorder_glides) {
    hxu *ui3 = rec_ui(96, 500, 300);
    trace[0] = 0;
    hxu_replay(ui3, "# test\n0 glide /canvas 0.1 0.1 0.9 0.9 10 1\n");
    for (int i = 0; i < 40 && hxu_replaying(ui3); i++) hxu_step(ui3, 0);
    CHECK(strstr(trace, "canvas pointer.down 10 10 1|") == trace, "glide starts down at the start: %.60s", trace);
    CHECK(strstr(trace, "canvas pointer.up 90 90 1|") != NULL, "glide ends up at the end: %s", trace);
    int moves = 0;
    for (const char *p = trace; (p = strstr(p, "pointer.move")); p++) moves++;
    CHECK(moves == 10, "a move a frame: %d", moves);
    hxu_close(ui3);
}


/* ---- hand-written replays: tutorials ---------------------------------------- */
static char said[512];
static int ended, hovers, nmoves;
static float mvx[256], mvy[256];
static int on_tut_root(hxu_surface *s, hxu_event *e) {
    hxu *ui = hxu_surface_ui(s);
    if (e->type == hxu_event_id(ui, "replay.say")) {
        if (strlen(said) + strlen(e->data) + 3 < sizeof said) { strcat(said, "["); strcat(said, e->data); strcat(said, "]"); }
        return 1;
    }
    if (e->type == hxu_event_id(ui, "replay.end")) { ended++; return 1; }
    if (e->type == HXU_EV_POINTER_MOVE && e->phase == HXU_PHASE_CAPTURE && nmoves < 256) {
        hxu_pointer *p = e->data;
        mvx[nmoves] = HXU_TO_DP(p->gx); mvy[nmoves] = HXU_TO_DP(p->gy); nmoves++;
    }
    return 0;
}
static int hover_tracer(hxu_surface *s, hxu_event *e) {
    if (e->phase == HXU_PHASE_TARGET && e->type == HXU_EV_POINTER_MOVE && !((hxu_pointer *)e->data)->buttons) hovers++;
    return tracer(s, e);
}
static int count_of(const char *hay, const char *needle) {
    int n = 0;
    for (const char *p = hay; (p = strstr(p, needle)); p++) n++;
    return n;
}
/* how far the moves stray from the straight line between the first and last, as a share of its length */
static float stray(void) {
    float x0 = mvx[0], y0 = mvy[0], x1 = mvx[nmoves - 1], y1 = mvy[nmoves - 1];
    float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy), worst = 0;
    for (int i = 0; i < nmoves; i++) {
        float d = fabsf((mvx[i] - x0) * dy - (mvy[i] - y0) * dx) / len;
        if (d > worst) worst = d;
    }
    return worst / len;
}

/* the canvas's "cell": a fifth of it in from the left, a quarter from the top, 20% x 10% */
static int spot_fn(hxu_surface *s, const char *name, hxu_rect *r, void *ctx) {
    (void)ctx;
    if (strcmp(name, "cell")) return -1;
    hxu_rect b = hxu_bounds(s);
    *r = (hxu_rect){ b.w / 5, b.h / 5, b.w / 5, b.h / 10 };
    return 0;
}

HXTEST(tutorial_steps) {
    /* timing relative to the step before, hover moves, a click where the pointer is,
       typing a character at a time, a shortcut, captions */
    hxu *ui = rec_ui(96, 500, 300);
    hxu_set_handler(hxu_root(ui), on_tut_root);
    hxu_set_handler(hxu_find(ui, "/canvas"), hover_tracer);
    trace[0] = said[0] = 0; ended = hovers = 0;
    int bad = hxu_replay(ui, "# hxui 2\n0 move /canvas 0.5 0.5 10 0\n+0 say \"Hello \\\"you\\\"\"\n+5 click\n"
                             "+5 type \"ab c\\n\" 30\n+0 press ctrl+s\n+10 say \"\"\n");
    CHECK(bad == 0, "the tutorial steps parse (%d bad)", bad);
    int steps = 0, crowded = 0, texts = 0;
    while (hxu_replaying(ui) && steps < 200) {
        hxu_step(ui, 0);
        steps++;
        int t = count_of(trace, " text ");
        if (t > texts + 1) crowded++;
        texts = t;
    }
    CHECK(!hxu_replaying(ui) && ended == 1 && hxu_replay_missed(ui) == 0, "finished once, nothing missed (ended %d)", ended);
    CHECK(hovers == 11, "a hover move a frame, without a press: %d", hovers);
    CHECK(strstr(trace, "canvas pointer.down 50 50 1|canvas pointer.up 50 50 1|") != NULL, "clicked where the move ended: %s", trace);
    CHECK(strstr(trace, "canvas text a|canvas text b|canvas text  |canvas text c|canvas key.down 13|canvas key.up 13|"
                        "canvas key.down 115|canvas key.up 115|") != NULL, "typed, Enter, then ctrl+s: %s", trace);
    CHECK(!crowded, "one character at a time (%d steps had more)", crowded);
    CHECK(steps >= 40 && steps <= 60, "the steps follow each other: %d frames", steps);
    CHECK(!strcmp(said, "[Hello \"you\"][]"), "captions, then cleared: %s", said);
    hxu_close(ui);
}

/* a drag from one surface to another, and the bend */
HXTEST(tutorial_drags_and_bends) {
    hxu *ui;
    float bent[2];
    for (int k = 0; k < 2; k++) {
        ui = rec_ui(96, 500, 300);
        hxu_set_handler(hxu_root(ui), on_tut_root);
        trace[0] = 0; nmoves = 0;
        hxu_replay(ui, k ? "0 move /side 0.5 0.2 1 0\n+0 dragto /canvas 0.8 0.8 20 1 0.3\n"
                         : "0 move /side 0.5 0.2 1 0\n+0 dragto /canvas 0.8 0.8 20 1 0\n");
        for (int i = 0; i < 60 && hxu_replaying(ui); i++) hxu_step(ui, 0);
        CHECK(strstr(trace, "side pointer.down 50 20 1|") && strstr(trace, "side pointer.up"), "dragged from side: %.80s", trace);
        nmoves -= 2;                                           /* the opening move */
        memmove(mvx, mvx + 2, sizeof(float) * (size_t)nmoves); memmove(mvy, mvy + 2, sizeof(float) * (size_t)nmoves);
        bent[k] = stray();
        hxu_close(ui);
    }
    CHECK(bent[0] < 0.01f && bent[1] > 0.12f && bent[1] < 0.18f, "bend 0 is straight, 0.3 bows by ~0.15: %.3f %.3f", bent[0], bent[1]);
}

/* tutorial mode: the replay keeps the pointer, a real press or key stops it and does nothing else,
   and the pointer is drawn over everything */
HXTEST(tutorial_mode_stops_on_input) {
    hxu *ui = rec_ui(96, 500, 300);
    hxu_set_handler(hxu_root(ui), on_tut_root);
    trace[0] = said[0] = 0; ended = 0;
    hxu_replay_ex(ui, "0 move /canvas 0.2 0.2 5 0\n+0 say \"look\"\n+0 dragto /canvas 0.9 0.9 200\n",
                  HXU_REPLAY_CURSOR | HXU_REPLAY_STOP_ON_INPUT);
    for (int i = 0; i < 10; i++) hxu_step(ui, 0);
    hxu_null_log_clear(ui);
    hxu_step(ui, 0);
    hxu_null_log *lg = hxu_null_log_of(ui);
    int paths = 0;
    for (int i = 0; i < lg->n; i++) paths += lg->e[i].kind == HXU_NULL_PATH;
    CHECK(paths >= 2, "the pointer is drawn while it moves: %d paths", paths);
    hxu_feed_pointer(ui, HXU_EV_POINTER_MOVE, 20, 20, 0, 0);
    hxu_step(ui, 0);
    CHECK(hxu_replaying(ui), "a real move doesn't stop it");
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 300, 200, 1, 0);
    CHECK(!hxu_replaying(ui) && ended == 1, "a real press stops it (ended %d)", ended);
    CHECK(strstr(trace, "canvas pointer.up") != NULL, "what the replay held is let go: %s", trace);
    size_t at = strlen(trace);
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 300, 200, 1, 0);
    hxu_step(ui, 0);
    CHECK(strlen(trace) == at, "the press that stopped it went nowhere: %s", trace + at);
    CHECK(!strcmp(said, "[look][]"), "its caption is cleared: %s", said);
    hxu_null_log_clear(ui);
    hxu_step(ui, 0);
    hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, 300, 200, 1, 0);
    CHECK(strlen(trace) > at, "afterwards, presses go through again");
    hxu_feed_pointer(ui, HXU_EV_POINTER_UP, 300, 200, 1, 0);

    /* a key stops it too, and the character it would type is dropped */
    said[0] = 0; ended = 0;
    hxu_replay_ex(ui, "0 dragto /canvas 0.5 0.5 200\n", HXU_REPLAY_STOP_ON_INPUT);
    hxu_step(ui, 0); hxu_step(ui, 0);
    at = strlen(trace);
    hxu_feed_key(ui, HXU_EV_KEY_DOWN, 'q', 0, 0, 0);
    hxu_feed_text(ui, "q");
    hxu_feed_key(ui, HXU_EV_KEY_UP, 'q', 0, 0, 0);
    CHECK(!hxu_replaying(ui) && ended == 1 && !strstr(trace + at, "text q") && !strstr(trace + at, "key.down 113"),
          "a key stops it and types nothing: %s", trace + at);
    hxu_feed_key(ui, HXU_EV_KEY_DOWN, 'w', 0, 0, 0);
    hxu_feed_text(ui, "w");
    CHECK(strstr(trace + at, "text w") != NULL, "the next key types: %s", trace + at);
    hxu_close(ui);
}

/* REALTIME: frames are 60ths of a second of the clock */
HXTEST(tutorial_realtime) {
    hxu *ui = rec_ui(96, 500, 300);
    uint64_t t0 = hxu_time_us(ui);
    hxu_replay_ex(ui, "0 wait\n+9 wait\n", HXU_REPLAY_REALTIME);
    while (hxu_replaying(ui) && hxu_time_us(ui) - t0 < 1000000) hxu_step(ui, 0);   /* the null platform doesn't sleep */
    uint64_t took = hxu_time_us(ui) - t0;
    CHECK(!hxu_replaying(ui) && took >= 140000 && took < 400000, "9 frames took 150 ms of the clock: %d ms", (int)(took / 1000));
    hxu_close(ui);
}

/* a spot the app names inside a surface */
HXTEST(tutorial_named_spots) {
    hxu *ui = rec_ui(96, 500, 300);
    hxu_replay_spots(ui, spot_fn, NULL);
    trace[0] = 0;
    hxu_replay(ui, "0 move /canvas#cell 0.5 0.5 1 0\n+0 click\n+0 move /canvas#nowhere 0.5 0.5 1 0\n");
    for (int i = 0; i < 30 && hxu_replaying(ui); i++) hxu_step(ui, 0);
    CHECK(strstr(trace, "canvas pointer.down 30 25 1|") != NULL && hxu_replay_missed(ui) == 1,
          "a click in the middle of a named spot, an unknown one missed (%d): %s", hxu_replay_missed(ui), trace);
    hxu_close(ui);
}

/* a remote control's keys: named, and pressed from a script */
HXTEST(remote_keys) {
    static const struct { const char *n; uint32_t k; } all[] = {
        { "back", HXU_KEY_BACK }, { "menu", HXU_KEY_MENU }, { "homepage", HXU_KEY_HOMEPAGE }, { "info", HXU_KEY_INFO },
        { "power", HXU_KEY_POWER }, { "playpause", HXU_KEY_PLAY_PAUSE }, { "play", HXU_KEY_PLAY }, { "pause", HXU_KEY_PAUSE },
        { "stop", HXU_KEY_STOP }, { "next", HXU_KEY_NEXT }, { "previous", HXU_KEY_PREVIOUS }, { "rewind", HXU_KEY_REWIND },
        { "forward", HXU_KEY_FORWARD }, { "volumeup", HXU_KEY_VOLUME_UP }, { "volumedown", HXU_KEY_VOLUME_DOWN },
        { "mute", HXU_KEY_MUTE }, { "enter", HXU_KEY_ENTER }, { "esc", HXU_KEY_ESCAPE }, { "pageup", HXU_KEY_PAGE_UP },
        { "f1", HXU_KEY_F1 }, { "f12", HXU_KEY_F1 + 11 }, { "space", ' ' }, { "plus", '+' },
    };
    int wrong = 0;
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        const char *n = hxu_key_name(all[i].k);
        if (hxu_key_named(all[i].n) != all[i].k || !n || strcmp(n, all[i].n)) wrong++;
        for (size_t j = 0; j < i; j++) wrong += all[j].k == all[i].k;        /* each its own number */
    }
    CHECK(wrong == 0, "every key by its name and back (%d wrong)", wrong);
    CHECK(hxu_key_named("return") == HXU_KEY_ENTER && hxu_key_named("A") == 'a' && hxu_key_named("7") == '7',
          "second names, and a character is its own key");
    CHECK(!hxu_key_named("") && !hxu_key_named("f13") && !hxu_key_named("f0") && !hxu_key_named("nope") && !hxu_key_named("ab"),
          "what isn't a key's name");
    CHECK(!hxu_key_name('a') && !hxu_key_name(HXU_KEY_OTHER) && !hxu_key_name(0), "a printable key and an unnamed one have no name");

    hxu *ui = rec_ui(96, 500, 300);
    trace[0] = 0;
    int bad = hxu_replay(ui, "0 move /canvas 0.5 0.5 1 0\n+0 click\n+0 press back\n+0 press playpause\n+0 press ctrl+volumeup\n");
    CHECK(bad == 0, "the remote's keys parse in a script (%d bad)", bad);
    for (int i = 0; i < 60 && hxu_replaying(ui); i++) hxu_step(ui, 0);
    char want[160];
    snprintf(want, sizeof want, "canvas key.down %u|canvas key.up %u|canvas key.down %u|canvas key.up %u|canvas key.down %u|",
             (unsigned)HXU_KEY_BACK, (unsigned)HXU_KEY_BACK, (unsigned)HXU_KEY_PLAY_PAUSE, (unsigned)HXU_KEY_PLAY_PAUSE,
             (unsigned)HXU_KEY_VOLUME_UP);
    CHECK(strstr(trace, want) != NULL, "pressed in order: %s", trace);
    CHECK(hxu_replay(ui, "0 press ctrl\n0 press shift+alt\n") == 2, "a modifier alone is no key to press");
    hxu_close(ui);
}

/* lines that don't parse are counted */
HXTEST(tutorial_bad_lines) {
    hxu *ui = rec_ui(96, 500, 300);
    CHECK(hxu_replay(ui, "0 type nope\n0 press ctrl+\n0 click 1 9\n0 say \"open\n+x wait\n0 press f13\n0 wait\n") == 6,
          "bad tutorial lines are counted");
    hxu_close(ui);
}

/* ---- waking at a time, the clipboard without a system one, cursors ------------ */
static uint64_t woke[8];
static int nwoke, rearm;
static int on_wake(hxu_surface *s, hxu_event *e) {
    if (e->type != HXU_EV_WAKE || nwoke >= 8) return 0;
    woke[nwoke++] = *(uint64_t *)e->data;
    if (rearm) { rearm--; hxu_wake_at(hxu_surface_ui(s), hxu_time_us(hxu_surface_ui(s)) + 2000); }
    return 1;
}

HXTEST(wake_time) {
    hxu *ui = open_ui(96, 100, 100);
    hxu_set_handler(hxu_root(ui), on_wake);
    hxu_null_log *L = hxu_null_log_of(ui);
    hxu_step(ui, 1);                                   /* the first frame draws: no wait */
    L->waits = 0;
    hxu_step(ui, 1);
    CHECK(L->waits == 1 && L->wait_ms == -1, "idle waits forever: %d waits, %d ms", L->waits, L->wait_ms);

    uint64_t t = hxu_time_us(ui) + 30000;
    hxu_wake_at(ui, t + 50000);
    hxu_wake_at(ui, t);                                /* the earlier one wins */
    hxu_wake_at(ui, t + 90000);
    L->waits = 0;
    hxu_step(ui, 1);
    CHECK(L->waits == 1 && L->wait_ms > 0 && L->wait_ms <= 30, "the wait ends at the wake time: %d ms", L->wait_ms);
    CHECK(nwoke == 0, "not woken early");
    while (nwoke == 0 && hxu_time_us(ui) < t + 1000000) hxu_step(ui, 1);   /* the null wait returns at once */
    CHECK(nwoke == 1 && woke[0] == t && hxu_time_us(ui) >= t, "woken once at the time asked: %d", nwoke);
    L->waits = 0;
    hxu_step(ui, 1);
    CHECK(nwoke == 1 && L->wait_ms == -1, "cleared once reached: %d, %d ms", nwoke, L->wait_ms);

    rearm = 2;                                         /* a timer: the handler asks again */
    hxu_wake_at(ui, hxu_time_us(ui) + 1000);
    uint64_t until = hxu_time_us(ui) + 1000000;
    while (nwoke < 4 && hxu_time_us(ui) < until) hxu_step(ui, 1);
    CHECK(nwoke == 4 && woke[3] > woke[2] && woke[2] > woke[1], "a repeating timer from the handler: %d", nwoke);

    hxu_wake_at(ui, 1);                                /* already past: no wait at all */
    L->waits = 0;
    hxu_step(ui, 1);
    CHECK(L->waits == 0 && nwoke == 5, "a past time: no wait, woken now: %d waits, %d", L->waits, nwoke);
    CHECK(!strcmp(hxu_event_name(ui, HXU_EV_WAKE), "wake") && hxu_event_id(ui, "wake") == HXU_EV_WAKE, "\"wake\" is built in");
    hxu_close(ui);
}

HXTEST(clipboard) {
    hxu *ui = open_ui(96, 100, 100);
    size_t n = 99;
    CHECK(hxu_clipboard_get(ui, &n) == NULL && n == 0, "empty at first");
    CHECK(!hxu_clipboard_set(ui, "line one\r\nline two\n", -1), "set");
    char *c = hxu_clipboard_get(ui, &n);
    CHECK(c && n == 19 && !strcmp(c, "line one\r\nline two\n"), "line endings as they were: %zu \"%s\"", n, c ? c : "");
    hxu_free(c);
    CHECK(!hxu_clipboard_set(ui, "h\xC3\xA9llo\0hidden", 6), "set by length");
    c = hxu_clipboard_get(ui, NULL);
    CHECK(c && !strcmp(c, "h\xC3\xA9llo"), "by length, NUL-terminated: \"%s\"", c ? c : "");
    hxu_free(c);
    char big[100000];
    for (size_t i = 0; i < sizeof big; i++) big[i] = (char)('a' + i % 26);
    CHECK(!hxu_clipboard_set(ui, big, (int)sizeof big), "set a big one");
    c = hxu_clipboard_get(ui, &n);
    CHECK(c && n == sizeof big && !memcmp(c, big, sizeof big) && !c[n], "a big one back: %zu", n);
    hxu_free(c);
    CHECK(!hxu_clipboard_set(ui, "", 0), "set empty");
    c = hxu_clipboard_get(ui, &n);
    CHECK(c && n == 0 && !c[0], "empty text is still text");
    hxu_free(c);
    for (int s = -1; s <= HXU_CURSOR_COUNT; s++) hxu_set_cursor(ui, s);   /* no cursor here: nothing breaks */
    hxu_close(ui);                                     /* frees the buffer (the leak checker would say) */
}


/* ---- wheel units: 120 a notch; recordings from before (# hxui 1) were whole notches ---- */
static int wheel_seen[4][2], nwheel;
static int on_wheel(hxu_surface *s, hxu_event *e) {
    (void)s;
    if (e->type != HXU_EV_WHEEL || nwheel >= 4) return 0;
    hxu_pointer *p = e->data;
    wheel_seen[nwheel][0] = p->wheel_x; wheel_seen[nwheel][1] = p->wheel_y; nwheel++;
    return 1;
}
static char wrec[512];
static void wrec_line(void *ctx, const char *line) { (void)ctx; strncat(wrec, line, sizeof wrec - strlen(wrec) - 2); strcat(wrec, "\n"); }

HXTEST(wheel_units) {
    hxu *ui = open_ui(96, 100, 100);
    hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .name = "w", .anchor = HXU_STRETCH, .on = on_wheel });
    hxu_step(ui, 0);
    wrec[0] = 0;
    hxu_record_start(ui, wrec_line, NULL);
    hxu_feed_wheel(ui, 50, 50, 30, -120, 0);
    hxu_step(ui, 0);
    hxu_record_stop(ui);
    CHECK(nwheel == 1 && wheel_seen[0][0] == 30 && wheel_seen[0][1] == -120, "fed as given: %d %d", wheel_seen[0][0], wheel_seen[0][1]);
    CHECK(strstr(wrec, "# hxui 2\n") && strstr(wrec, " 30 -120 "), "recorded as version 2, in 120ths:\n%s", wrec);
    nwheel = 0;
    CHECK(hxu_replay(ui, "# hxui 1\n1 wheel /w 0.5 0.5 0 2 0\n") == 0, "a version 1 script parses");
    for (int i = 0; i < 5; i++) hxu_step(ui, 0);
    CHECK(nwheel == 1 && wheel_seen[0][1] == 240, "version 1 notches become 120ths: %d", wheel_seen[0][1]);
    nwheel = 0;
    CHECK(hxu_replay(ui, "# hxui 2\n1 wheel /w 0.5 0.5 -7 15 0\n") == 0, "a version 2 script parses");
    for (int i = 0; i < 5; i++) hxu_step(ui, 0);
    CHECK(nwheel == 1 && wheel_seen[0][0] == -7 && wheel_seen[0][1] == 15, "version 2 as it is: %d %d", wheel_seen[0][0], wheel_seen[0][1]);
    nwheel = 0;
    hxu_replay(ui, "1 wheel /w 0.5 0.5 0 1 0\n");    /* no header: as before, notches */
    for (int i = 0; i < 5; i++) hxu_step(ui, 0);
    CHECK(nwheel == 1 && wheel_seen[0][1] == 120, "no header: notches: %d", wheel_seen[0][1]);
    hxu_close(ui);
}

HXTESTS_MAIN()
