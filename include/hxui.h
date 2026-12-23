/* ============================================================
 *  hxui.h -- a small GUI library: surfaces and events.
 *
 *  Everything on screen is a surface: a rectangle in a tree, placed by
 *  anchors, drawn by your callback, sent events by name. hxui has no
 *  widgets and no fixed event list: a button is a surface whose handler
 *  turns "pointer.down"/"pointer.up" into an event of your own.
 *
 *      hxu *ui = hxu_open(&(hxu_desc){ .title = "demo", .width = HXU_DP(480),
 *                                      .height = HXU_DP(320) });
 *      hxu_surface *b = hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){
 *          .name = "ok", .anchor = HXU_PIN(0.5, 0.5),
 *          .l = HXU_DP(-40), .t = HXU_DP(-16), .r = HXU_DP(40), .b = HXU_DP(16),
 *          .draw = draw_button, .on = button_events });
 *      hxu_run(ui);
 *
 *  Units: hxu_unit is fixed point, 1 dp = 1 << HXU_GRAIN (16 by default).
 *  A dp is 1/96 inch; the platform's DPI turns units into pixels.
 *
 *  Threads: the thread that called hxu_open owns the tree. Other threads
 *  either hxu_post a function to run on it (always safe), or bracket
 *  direct access with hxu_lock / hxu_unlock, which waits until the owner
 *  is between frames (waiting for vsync or for input).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HXUI_H
#define HXUI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HXUI_VERSION 0x000100   /* 0.1.0 */

#ifndef HXU_GRAIN
#define HXU_GRAIN 4             /* units per dp = 2^HXU_GRAIN */
#endif

typedef struct hxu         hxu;          /* one UI: a window (or a screen) and its tree */
typedef struct hxu_surface hxu_surface;
typedef struct hxu_canvas  hxu_canvas;
typedef struct hxu_image   hxu_image;
typedef struct hxu_font    hxu_font;
typedef int32_t  hxu_unit;
typedef uint32_t hxu_color;              /* 0xAARRGGBB, not premultiplied */
typedef uint32_t hxu_evt;

#define HXU_DP(n)        ((hxu_unit)((n) * (1 << HXU_GRAIN)))
#define HXU_TO_DP(u)     ((float)(u) / (1 << HXU_GRAIN))
#define HXU_RGBA(r, g, b, a) ((hxu_color)(((uint32_t)(a) << 24) | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b)))
#define HXU_RGB(r, g, b) HXU_RGBA(r, g, b, 255)

typedef struct { hxu_unit x, y, w, h; } hxu_rect;

/* ---- anchors -------------------------------------------------------------
 * Each edge of a surface sits at a fraction of its parent's size plus an
 * offset: left = parent.w * x0 + l, right = parent.w * x1 + r, the same
 * vertically. Equal fractions pin the surface to a point (its size is
 * r - l by b - t); different ones stretch it with the parent. Fractions
 * are Q16 (65536 = 1.0). */
typedef struct { int32_t x0, y0, x1, y1; } hxu_anchor;
#define HXU_Q16(f)          ((int32_t)((f) * 65536.0))
#define HXU_PIN(fx, fy)     ((hxu_anchor){ HXU_Q16(fx), HXU_Q16(fy), HXU_Q16(fx), HXU_Q16(fy) })
#define HXU_STRETCH         ((hxu_anchor){ 0, 0, 65536, 65536 })
#define HXU_STRETCH_H(fy)   ((hxu_anchor){ 0, HXU_Q16(fy), 65536, HXU_Q16(fy) })
#define HXU_STRETCH_V(fx)   ((hxu_anchor){ HXU_Q16(fx), 0, HXU_Q16(fx), 65536 })

/* ---- surface flags -------------------------------------------------------- */
enum {
    HXU_HIDDEN     = 1u << 0,  /* not drawn, no input; children too */
    HXU_GRAYED     = 1u << 1,  /* drawn desaturated and dimmed, no input; children too */
    HXU_DISABLED   = 1u << 2,  /* no input (drawn normally); children too */
    HXU_CLIP       = 1u << 3,  /* children are clipped to this surface */
    HXU_CACHE      = 1u << 4,  /* draw into a texture, redraw only when changed */
    HXU_SCALE_LOCK = 1u << 5,  /* content laid out at design_w x design_h, scaled uniformly to fit */
    HXU_FOCUSABLE  = 1u << 6,  /* takes key focus when pressed */
    HXU_PASS       = 1u << 7,  /* the pointer passes through (its children still hit) */
    HXU_FRAME      = 1u << 8   /* receives "frame" every frame: animation */
};
#define HXU_INHERITED (HXU_HIDDEN | HXU_GRAYED | HXU_DISABLED)

/* ---- events ----------------------------------------------------------------
 * An event type is a number for a name. The built-in ones have fixed
 * numbers; hxu_event_id interns any other name. */
enum {
    HXU_EV_NONE = 0,
    HXU_EV_POINTER_DOWN,   /* "pointer.down"  hxu_pointer */
    HXU_EV_POINTER_UP,     /* "pointer.up"    hxu_pointer */
    HXU_EV_POINTER_MOVE,   /* "pointer.move"  hxu_pointer (to the captured surface while pressed) */
    HXU_EV_WHEEL,          /* "wheel"         hxu_pointer (wheel_x, wheel_y) */
    HXU_EV_ENTER,          /* "enter"         hxu_pointer, the surface only */
    HXU_EV_LEAVE,          /* "leave"         hxu_pointer, the surface only */
    HXU_EV_KEY_DOWN,       /* "key.down"      hxu_key, to the focus */
    HXU_EV_KEY_UP,         /* "key.up"        hxu_key */
    HXU_EV_TEXT,           /* "text"          hxu_text */
    HXU_EV_FOCUS,          /* "focus"         the surface only */
    HXU_EV_BLUR,           /* "blur"          the surface only */
    HXU_EV_RESIZE,         /* "resize"        hxu_rect (its new local rect), the surface only */
    HXU_EV_FRAME,          /* "frame"         hxu_frame, HXU_FRAME surfaces only */
    HXU_EV_CLOSE,          /* "close"         to the root; unhandled, it quits */
    HXU_EV_DPI,            /* "dpi"           float dpi, to the root */
    HXU_EV_WAKE,           /* "wake"          uint64_t: the hxu_wake_at time reached, to the root */
    HXU_EV_BUILTIN_COUNT
};

enum { HXU_PHASE_CAPTURE = 1, HXU_PHASE_TARGET = 2, HXU_PHASE_BUBBLE = 3 };

typedef struct hxu_event {
    hxu_evt      type;
    int          phase;      /* capture (root down to the parent), target, bubble (back up) */
    hxu_surface *target;     /* where it was sent */
    hxu_surface *current;    /* whose handler is running */
    void        *data;       /* the payload; pointer coordinates are local to `current` */
    size_t       size;
} hxu_event;

enum { HXU_MOD_SHIFT = 1, HXU_MOD_CTRL = 2, HXU_MOD_ALT = 4, HXU_MOD_SUPER = 8, HXU_MOD_CAPS = 16 };
enum { HXU_BUTTON_LEFT = 1, HXU_BUTTON_MIDDLE = 2, HXU_BUTTON_RIGHT = 3 };

typedef struct {
    hxu_unit x, y;           /* local to the surface handling it */
    hxu_unit gx, gy;         /* in root units */
    uint8_t  button;         /* the one that changed (down/up) */
    uint8_t  buttons;        /* held: bit (b - 1) */
    uint16_t mods;
    int32_t  wheel_x, wheel_y;   /* 120 a notch (as on Windows), less for smooth scrolling; + is right / down */
} hxu_pointer;

/* Keys: printable keys are their unshifted Unicode code point ('a', '1'),
 * the rest are below.
 *
 * The keys from HXU_KEY_BACK on are a remote control's and a keyboard's
 * media row. A remote's OK button is HXU_KEY_ENTER. A desktop may keep
 * some for itself (volume, most often), and X11 passes on none that the
 * kernel numbers above 255. HXU_KEY_OTHER is any key with no name here:
 * hxu_key.scancode says which, in the platform's own numbers (evdev
 * codes on KMS, keycodes on X11, scancodes on Windows and SDL). */
enum {
    HXU_KEY_BACKSPACE = 8, HXU_KEY_TAB = 9, HXU_KEY_ENTER = 13, HXU_KEY_ESCAPE = 27,
    HXU_KEY_SPACE = 32, HXU_KEY_DELETE = 127,
    HXU_KEY_LEFT = 0x40000001, HXU_KEY_RIGHT, HXU_KEY_UP, HXU_KEY_DOWN,
    HXU_KEY_HOME, HXU_KEY_END, HXU_KEY_PAGE_UP, HXU_KEY_PAGE_DOWN, HXU_KEY_INSERT,
    HXU_KEY_SHIFT, HXU_KEY_CTRL, HXU_KEY_ALT, HXU_KEY_SUPER,
    HXU_KEY_F1 = 0x40000101,         /* .. HXU_KEY_F1 + 11 */
    HXU_KEY_BACK = 0x40000201, HXU_KEY_MENU, HXU_KEY_HOMEPAGE, HXU_KEY_INFO, HXU_KEY_POWER,
    HXU_KEY_PLAY_PAUSE, HXU_KEY_PLAY, HXU_KEY_PAUSE, HXU_KEY_STOP,
    HXU_KEY_NEXT, HXU_KEY_PREVIOUS, HXU_KEY_REWIND, HXU_KEY_FORWARD,
    HXU_KEY_VOLUME_UP, HXU_KEY_VOLUME_DOWN, HXU_KEY_MUTE,
    HXU_KEY_OTHER = 0x40000301
};
/* A key by name, as replay scripts write them ("enter", "f2", "back", "playpause",
 * "volumeup", "a"): 0 if it's no key's name. And a key's name: NULL for a printable key
 * (it is its own character) and for HXU_KEY_OTHER. */
uint32_t    hxu_key_named(const char *name);
const char *hxu_key_name(uint32_t key);
typedef struct { uint32_t key; uint32_t scancode; uint16_t mods; uint8_t repeat; } hxu_key;
typedef struct { char utf8[8]; } hxu_text;
typedef struct { uint32_t frame; uint32_t dt_us; uint64_t time_us; } hxu_frame;

/* A handler returns nonzero to consume the event (it stops travelling). */
typedef int  (*hxu_handler)(hxu_surface *s, hxu_event *e);
typedef void (*hxu_draw_fn)(hxu_surface *s, hxu_canvas *c);
/* Optional exact hit test, local units; return nonzero if (x, y) is "in". */
typedef int  (*hxu_hit_fn)(hxu_surface *s, hxu_unit x, hxu_unit y);

/* ---- surfaces ------------------------------------------------------------- */
typedef struct {
    const char *name;        /* path component for the recorder; copied */
    hxu_anchor  anchor;
    hxu_unit    l, t, r, b;  /* offsets from the anchor lines */
    hxu_unit    design_w, design_h;   /* HXU_SCALE_LOCK: the size the content is laid out at */
    uint32_t    flags;
    hxu_draw_fn draw;
    hxu_handler on;
    hxu_hit_fn  hit;
    void       *user;
} hxu_surface_desc;

/* How a surface is shown on top of its layout: for animation. Scaling is
 * about the surface's centre. */
typedef struct {
    hxu_unit  dx, dy;        /* moved by */
    float     scale;         /* 1 = as laid out */
    float     alpha;         /* 0..1, multiplies with the parent's */
    hxu_color tint;          /* multiplies colours; 0xFFFFFFFF = none */
} hxu_visual;

hxu_surface *hxu_root(hxu *ui);
hxu_surface *hxu_surface_new(hxu_surface *parent, const hxu_surface_desc *d);
void         hxu_surface_free(hxu_surface *s);           /* with its children */
hxu         *hxu_surface_ui(const hxu_surface *s);
void        *hxu_user(const hxu_surface *s);
const char  *hxu_name(const hxu_surface *s);
hxu_surface *hxu_parent(const hxu_surface *s);
hxu_surface *hxu_child(const hxu_surface *s, const char *name);   /* by name, direct children */
hxu_surface *hxu_find(hxu *ui, const char *path);                /* "/panel/ok" */

void     hxu_set_handler(hxu_surface *s, hxu_handler on);   /* e.g. on the root */
void     hxu_set_draw(hxu_surface *s, hxu_draw_fn draw);
void     hxu_set_user(hxu_surface *s, void *user);
/* root units (hxu_pointer.gx/gy) to s's local units, through every transform */
void     hxu_to_local(const hxu_surface *s, hxu_unit gx, hxu_unit gy, hxu_unit *x, hxu_unit *y);
void     hxu_set_anchor(hxu_surface *s, hxu_anchor a, hxu_unit l, hxu_unit t, hxu_unit r, hxu_unit b);
void     hxu_set_flags(hxu_surface *s, uint32_t set, uint32_t clear);
uint32_t hxu_flags(const hxu_surface *s);
uint32_t hxu_state(const hxu_surface *s);        /* flags with the HXU_INHERITED ones of all ancestors */
void     hxu_set_visual(hxu_surface *s, const hxu_visual *v);
hxu_visual hxu_get_visual(const hxu_surface *s);
hxu_rect hxu_bounds(const hxu_surface *s);       /* local: {0, 0, w, h} */
hxu_rect hxu_layout_rect(const hxu_surface *s);  /* in the parent's units, as laid out */
void     hxu_raise(hxu_surface *s);              /* last child: drawn on top, hit first */
void     hxu_lower(hxu_surface *s);
void     hxu_invalidate(hxu_surface *s);         /* draw it again */

void hxu_focus(hxu_surface *s);                  /* NULL: none */
hxu_surface *hxu_focused(hxu *ui);
void hxu_capture(hxu_surface *s);                /* pointer events go here until release; NULL: none */

/* Send an event now: capture, target, bubble. Returns nonzero if consumed. */
int     hxu_emit(hxu_surface *target, hxu_evt type, void *data, size_t size);
hxu_evt hxu_event_id(hxu *ui, const char *name);           /* 0 if the table is full */
const char *hxu_event_name(hxu *ui, hxu_evt type);

/* ---- the UI ---------------------------------------------------------------- */
enum {
    HXU_WIN_UNDECORATED = 1,  /* no system frame: draw your own, see hxu_window_begin_move */
    HXU_WIN_FULLSCREEN  = 2,
    HXU_WIN_FIXED_SIZE  = 4,
    /* The desktop shows through wherever the window isn't opaque: its shape is what
     * you draw, edges anti-aliased, and the background colour's alpha counts (0 =
     * clear). Clicks go through wherever it is fully transparent. No system frame. */
    HXU_WIN_TRANSPARENT = 8
};

typedef struct {
    const char *title;
    hxu_unit    width, height;   /* the window, in units (HXU_DP) */
    uint32_t    flags;           /* HXU_WIN_* */
    hxu_color   background;      /* the root's clear colour */
    float       dpi;             /* 0 = the system's (HXU_DPI in the environment overrides) */
    uint32_t    max_events;      /* interned event names, default 256 */
    uint32_t    queue;           /* hxu_post slots, a power of two, default 256 */
    uint32_t    glyph_atlas;     /* side of the glyph texture (1 byte a pixel), a power of two, default 512 */
} hxu_desc;

hxu  *hxu_open(const hxu_desc *d);     /* NULL if there is no display */
void  hxu_close(hxu *ui);
int   hxu_run(hxu *ui);                /* until hxu_quit; returns its code */
int   hxu_step(hxu *ui, int wait);     /* one frame; wait: block until there is something to do. 0 = quitting */
void  hxu_quit(hxu *ui, int code);
float hxu_dpi(const hxu *ui);
float hxu_px_per_unit(const hxu *ui);
uint32_t hxu_frame_count(const hxu *ui);
uint64_t hxu_time_us(const hxu *ui);

/* Draw the current frame now and read it back: w_px * h_px pixels,
 * 0xAARRGGBB, top row first. -1 if the renderer can't. */
int  hxu_screenshot(hxu *ui, uint32_t *argb);
void hxu_size_px(const hxu *ui, int *w, int *h);

/* Turn the display itself off (on 0) or on again: where the program has the whole screen
 * (DRM/KMS) the signal stops, so a television shows "no signal" and goes to its own standby.
 * The program runs on, and input still arrives; nothing is shown until it's turned on again,
 * and the next frame then is drawn whole. 0, or -1 where there's no such thing (a window on
 * someone else's desktop): draw black instead. */
int  hxu_screen_power(hxu *ui, int on);

void hxu_window_title(hxu *ui, const char *title);
void hxu_window_begin_move(hxu *ui);
/* The native window: an X11 Window or a Windows HWND, for things hxui doesn't do. 0 if none. */
uintptr_t hxu_window_handle(hxu *ui);                /* from a pointer.down on your title bar */
enum { HXU_EDGE_LEFT = 1, HXU_EDGE_RIGHT = 2, HXU_EDGE_TOP = 4, HXU_EDGE_BOTTOM = 8 };
void hxu_window_begin_resize(hxu *ui, int edges);

/* ---- waking at a time ---------------------------------------------------------
 * hxu_step's blocking wait ends at time_us (hxu_time_us time), and the root
 * gets "wake" with that time. One time is kept: the earliest asked for,
 * cleared once it's reached. Timers (a caret's blink, a key held down) are
 * built on top: ask for the next deadline again from the "wake" handler.
 * Owner thread (or inside hxu_lock). */
void hxu_wake_at(hxu *ui, uint64_t time_us);

/* ---- the mouse cursor ---------------------------------------------------------
 * The pointer's shape over the window, until set again. There is no
 * per-surface cursor: set it from your own enter/leave handlers. */
enum {
    HXU_CURSOR_ARROW, HXU_CURSOR_TEXT, HXU_CURSOR_HAND,
    HXU_CURSOR_RESIZE_H,      /* left-right */
    HXU_CURSOR_RESIZE_V,      /* up-down */
    HXU_CURSOR_RESIZE_NWSE,   /* top-left to bottom-right */
    HXU_CURSOR_RESIZE_NESW,   /* top-right to bottom-left */
    HXU_CURSOR_MOVE, HXU_CURSOR_WAIT, HXU_CURSOR_CROSSHAIR, HXU_CURSOR_NOT_ALLOWED,
    HXU_CURSOR_NONE,          /* hidden */
    HXU_CURSOR_COUNT
};
void hxu_set_cursor(hxu *ui, int shape);

/* ---- the clipboard ------------------------------------------------------------
 * UTF-8 as it is: line endings aren't changed. Without a system clipboard
 * (the headless and KMS platforms) it's a buffer kept by the UI. On X11 the
 * text is offered while this program owns the clipboard, and goes when it
 * quits. Owner thread. */
int   hxu_clipboard_set(hxu *ui, const char *utf8, int bytes);   /* bytes < 0: to the NUL. 0 ok, -1 failed */
/* A copy, NUL-terminated, length in *bytes (may be NULL); free it with
 * hxu_free. NULL if the clipboard holds no text. */
char *hxu_clipboard_get(hxu *ui, size_t *bytes);
void  hxu_free(void *p);

/* ---- threads ------------------------------------------------------------- */
int  hxu_post(hxu *ui, void (*fn)(hxu *ui, void *arg), void *arg);   /* any thread; -1 if full */
void hxu_lock(hxu *ui);                                            /* any other thread */
void hxu_unlock(hxu *ui);

/* ---- input -----------------------------------------------------------------
 * The platform feeds input here; so can a bare-metal host (USB HID) or a
 * test. Pixel coordinates are the window's. */
void hxu_feed_pointer(hxu *ui, hxu_evt type, float x_px, float y_px, int button, uint16_t mods);
void hxu_feed_wheel(hxu *ui, float x_px, float y_px, int32_t dx, int32_t dy, uint16_t mods);   /* 120 a notch */
void hxu_feed_key(hxu *ui, hxu_evt type, uint32_t key, uint32_t scancode, uint16_t mods, int repeat);
void hxu_feed_text(hxu *ui, const char *utf8);
void hxu_feed_resize(hxu *ui, int w_px, int h_px);
void hxu_feed_dpi(hxu *ui, float dpi);

/* ---- drawing (in the surface's local units) -------------------------------- */
void hxu_fill(hxu_canvas *c, hxu_rect r, hxu_unit radius, hxu_color color);
void hxu_stroke(hxu_canvas *c, hxu_rect r, hxu_unit radius, hxu_unit width, hxu_color color);
void hxu_draw_image(hxu_canvas *c, hxu_image *img, hxu_rect r, hxu_color tint);
/* the part sx, sy, sw, sh (image pixels) of img, in r: sprite sheets, cropping */
void hxu_draw_image_part(hxu_canvas *c, hxu_image *img, hxu_rect r, int sx, int sy, int sw, int sh, hxu_color tint);
hxu_surface *hxu_canvas_surface(const hxu_canvas *c);

/* ---- shapes, paths and gradients -------------------------------------------
 * All drawn by the GPU, anti-aliased. Lines, ellipses, arcs and shadows are
 * one quad each, worked out per pixel in the shader; paths are flattened
 * and turned into triangles on the CPU (scaled to the screen, so curves
 * stay smooth at any size) and filled through the stencil buffer. Angles
 * are radians, clockwise from 3 o'clock (y points down). */
enum { HXU_CAP_BUTT, HXU_CAP_ROUND, HXU_CAP_SQUARE };
enum { HXU_JOIN_MITER, HXU_JOIN_ROUND, HXU_JOIN_BEVEL };

void hxu_line(hxu_canvas *c, hxu_unit x0, hxu_unit y0, hxu_unit x1, hxu_unit y1, hxu_unit width, int cap, hxu_color color);
/* the ellipse in r (a circle when r is square); stroked: its outline, inside r */
void hxu_fill_ellipse(hxu_canvas *c, hxu_rect r, hxu_color color);
void hxu_stroke_ellipse(hxu_canvas *c, hxu_rect r, hxu_unit width, hxu_color color);
/* part of the circle about (cx, cy), radius r (the middle of the line):
 * from angle a0, `sweep` on (negative: anticlockwise). Progress rings, dials. */
void hxu_arc(hxu_canvas *c, hxu_unit cx, hxu_unit cy, hxu_unit r, float a0, float sweep,
             hxu_unit width, int cap, hxu_color color);
/* a soft shadow of the rounded rectangle r: fading over `blur`, half of it
 * outside r. Draw it before the shape, offset as the light falls. */
void hxu_shadow(hxu_canvas *c, hxu_rect r, hxu_unit radius, hxu_unit blur, hxu_color color);

/* Gradients: while one is set, every shape, path and text on the canvas
 * takes its colour from it, multiplied by the colour each is drawn with
 * (white: the gradient as it is). Images are left alone. NULL stops; the
 * canvas only keeps the pointer. Points are local units. */
enum { HXU_LINEAR = 1, HXU_RADIAL = 2 };
typedef struct {
    int       kind;          /* HXU_LINEAR: `from` at (x0, y0) to `to` at (x1, y1); HXU_RADIAL: centre (x0, y0), radius r */
    hxu_unit  x0, y0, x1, y1, r;
    hxu_color from, to;
} hxu_gradient;
void hxu_canvas_gradient(hxu_canvas *c, const hxu_gradient *g);

/* Turn what's drawn next by `angle` about (x, y) and scale it by `scale`
 * (1 = as it is), on top of any turn already set; hxu_canvas_unturn goes
 * back to none. Everything turns, text and images included. Clipping
 * stays the surface's rectangle. For spinners, dials and animation. */
void hxu_canvas_turn(hxu_canvas *c, hxu_unit x, hxu_unit y, float angle, float scale);
void hxu_canvas_unturn(hxu_canvas *c);

/* Paths: outlines of lines and curves, filled or stroked. Build one once
 * and draw it every frame, or reset and rebuild it. */
typedef struct hxu_path hxu_path;
enum { HXU_NONZERO, HXU_EVENODD };     /* which parts of overlapping outlines are inside */
hxu_path *hxu_path_new(void);
void      hxu_path_free(hxu_path *p);
void      hxu_path_reset(hxu_path *p);
void      hxu_path_move(hxu_path *p, hxu_unit x, hxu_unit y);               /* starts an outline */
void      hxu_path_line(hxu_path *p, hxu_unit x, hxu_unit y);
void      hxu_path_quad(hxu_path *p, hxu_unit cx, hxu_unit cy, hxu_unit x, hxu_unit y);
void      hxu_path_cubic(hxu_path *p, hxu_unit c1x, hxu_unit c1y, hxu_unit c2x, hxu_unit c2y, hxu_unit x, hxu_unit y);
/* an arc of the circle about (cx, cy): a line to its start, unless the outline is new */
void      hxu_path_arc(hxu_path *p, hxu_unit cx, hxu_unit cy, hxu_unit r, float a0, float sweep);
void      hxu_path_close(hxu_path *p);                                      /* back to the outline's start */
void      hxu_path_rect(hxu_path *p, hxu_rect r, hxu_unit radius);          /* a closed outline of its own */
void      hxu_path_ellipse(hxu_path *p, hxu_rect r);
void hxu_fill_path(hxu_canvas *c, const hxu_path *p, int rule, hxu_color color);
/* miter joins longer than miter_limit x width are beveled (0: 4) */
void hxu_stroke_path(hxu_canvas *c, const hxu_path *p, hxu_unit width, int cap, int join, float miter_limit,
                     hxu_color color);

hxu_image *hxu_image_new(hxu *ui, int w, int h, const uint32_t *argb);   /* 0xAARRGGBB rows; NULL = transparent */
void       hxu_image_free(hxu_image *img);
/* New pixels for part of an image, straight to the GPU with no conversion:
 * bytes R, G, B, A, premultiplied (opaque pixels need nothing), `stride`
 * bytes a row (0 = w * 4). For video frames and anything else that changes
 * every frame. The caller marks the surfaces that show it dirty. */
int        hxu_image_update(hxu_image *img, int x, int y, int w, int h, const void *rgba, int stride);
void       hxu_image_size(const hxu_image *img, int *w, int *h);

/* YUV 4:2:0 images (I420: a Y plane, then U and V at half the width and height,
 * rounded up), for video: the planes go to the GPU as they are and the shader
 * turns them into RGB, so the CPU converts nothing. Drawn like any image. */
enum { HXU_YUV_BT601 = 0, HXU_YUV_BT709 = 1,   /* the matrix: SD video, HD video */
       HXU_YUV_FULL_RANGE = 2 };               /* Y and UV use 0..255 (JPEG), not 16..235/240 */
hxu_image *hxu_image_new_yuv(hxu *ui, int w, int h, int colorspace);   /* starts black */
int        hxu_image_update_yuv(hxu_image *img, const uint8_t *y, int y_stride,
                                const uint8_t *u, int u_stride, const uint8_t *v, int v_stride);

/* Pictures that stay on the GPU (zero-copy video): a hardware decoder's
 * output, shown in a YUV image with nothing copied. A picture is two
 * planes, Y and then U and V interleaved at half the width and height
 * (NV12, or P010 for 10-bit), each a Linux DMA-BUF. The image holds the
 * picture until the next one replaces it or the image is freed, then calls
 * release (on the owner thread) so the decoder can use its memory again.
 * hxu_gpu_pictures says which kinds the window can take: 0 on Windows for
 * now, or when EGL can't import DMA-BUFs. */
enum { HXU_GPU_DMABUF = 1 };
typedef struct hxu_gpu_picture {
    int   type;                     /* HXU_GPU_DMABUF */
    int   width, height;            /* the picture shown; the planes may be padded beyond it */
    int   colorspace;               /* HXU_YUV_* */
    int   nplanes;                  /* 2 */
    struct {
        int      fd;                /* DMA-BUF; the picture's owner closes it in release */
        uint32_t fourcc;            /* DRM format: R8 then GR88, or R16 then GR1616 */
        uint32_t offset, pitch;
        uint64_t modifier;          /* DRM format modifier (tiling); ~0 = unknown */
    } plane[2];
    void (*release)(struct hxu_gpu_picture *p);
    void *opaque;                   /* the owner's */
} hxu_gpu_picture;

int hxu_gpu_pictures(hxu *ui);      /* HXU_GPU_* bits */
/* Owner thread. Shows p in img (from hxu_image_new_yuv) from now on; img
 * takes p, and releases it even on failure (-1, the old picture stays). A
 * later hxu_image_update_yuv goes back to planes from memory. */
int hxu_image_update_gpu(hxu_image *img, hxu_gpu_picture *p);

/* ---- text ---------------------------------------------------------------------
 * TrueType / OpenType (glyf outlines) through stb_truetype. Sizes are em
 * sizes in units (HXU_DP(14) is a 14 dp font), so text follows the DPI
 * like everything else. Glyphs are drawn on demand into one coverage
 * texture, at quarter-pixel positions; text takes the surface's alpha,
 * tint and gray like any other drawing. UTF-8 in; bytes < 0 = to the NUL. */
typedef struct { hxu_unit width, ascent, descent, line_gap; } hxu_text_metrics;

/* The font's bytes must outlive it (no copy). index: the face in a .ttc, else 0. */
hxu_font *hxu_font_new(hxu *ui, const void *ttf, size_t size, int index);
void      hxu_font_free(hxu_font *f);
void      hxu_font_fallback(hxu_font *f, hxu_font *next);   /* characters f lacks come from next */

hxu_text_metrics hxu_text_measure(hxu_font *f, hxu_unit size, const char *utf8, int bytes);
/* The byte offset of the caret position nearest x (0 .. length). */
int      hxu_text_index(hxu_font *f, hxu_unit size, const char *utf8, int bytes, hxu_unit x);
/* Draw at (x, baseline) in local units; returns the advance. */
hxu_unit hxu_draw_text(hxu_canvas *c, hxu_font *f, hxu_unit size, hxu_unit x, hxu_unit baseline,
                       const char *utf8, int bytes, hxu_color color);

/* ---- the recorder ------------------------------------------------------------
 * Records presses, releases, drags, wheel, keys and text as lines of text,
 * each against the surface it went to (by path) at a fraction of its size,
 * by frame number. A replay finds the same surfaces in whatever layout,
 * size and DPI it runs at. Hover is not recorded.
 *
 *   # hxui 2
 *   12 down /panel/ok 0.5 0.5 1
 *   14 up /panel/ok 0.5 0.5 1
 *   20 drag /slider/knob 0.6 0.5
 *   30 key down 97 0 0
 *   30 text 61
 *   40 glide /canvas 0.1 0.1 0.9 0.8 30 1 0.5 0.0    (synthesised: from, to,
 *        frames, button, optional curve control point; eased in and out)
 *
 * Scripts written by hand (a tutorial, a demo) have more steps. A step's
 * time can be +N: N frames after the step before has finished. A frame is
 * a 60th of a second.
 *
 *   +0  say "Drag a class onto the canvas"   a caption: "replay.say" to the root
 *   +30 move /palette/class 0.5 0.5 40 0.1   the pointer from where it is to
 *        there, over 40 frames (default 30), bowed by 0.1 of the distance
 *        (default 0.12; 0 straight, negative the other way); eased
 *   +10 dragto /canvas 0.4 0.3 45 1 0.1      pressed, moved there, released:
 *        frames, button, bend
 *   +10 click 1 2                            where the pointer is: button
 *        (default 1), count (2: a double-click)
 *   +10 type "Customer\n" 8                  one character at a time, unevenly,
 *        about 8 a second (default 10); \n is Enter, \t Tab
 *   +10 press ctrl+s                         a key: a character, enter, tab,
 *        esc, backspace, delete, space, left, right, up, down, home, end,
 *        pageup, pagedown, insert, f1..f12, after ctrl+ shift+ alt+ super+
 *   +60 wait                                 nothing: a pause before the end
 *
 * A path can name a spot inside a surface, for things the app draws
 * itself (a list row, a node on a canvas): /palette#class 0.5 0.5 is the
 * middle of whatever the app says "class" is, from hxu_replay_spots.
 */
typedef void (*hxu_write_fn)(void *ctx, const char *line);   /* one line, no newline */
void hxu_record_start(hxu *ui, hxu_write_fn write, void *ctx);
void hxu_record_stop(hxu *ui);
/* Replay a script (copied). Its events run from the next frame on, as
 * input does. Returns the number of lines that didn't parse. */
int  hxu_replay(hxu *ui, const char *script);
/* How a replay runs. REALTIME: a frame in the script is a 60th of a second
 * of the clock, not one hxu_step. CURSOR: hxui draws the replayed pointer
 * over everything, with a ring when it presses. STOP_ON_INPUT: the replay
 * has the pointer (real movement is dropped), and a real press, key or
 * wheel stops it (that press does nothing else). TUTORIAL: all three.
 * While it runs the root gets "replay.say" (const char *, "" to clear) for
 * captions, and "replay.end" when it has finished or been stopped. */
enum { HXU_REPLAY_REALTIME = 1, HXU_REPLAY_CURSOR = 2, HXU_REPLAY_STOP_ON_INPUT = 4, HXU_REPLAY_TUTORIAL = 7 };
int  hxu_replay_ex(hxu *ui, const char *script, unsigned flags);
/* Where a named spot of a surface is now, in its local units: 0 if found.
 * It may scroll to bring the spot into view. */
typedef int (*hxu_spot_fn)(hxu_surface *s, const char *name, hxu_rect *r, void *ctx);
void hxu_replay_spots(hxu *ui, hxu_spot_fn fn, void *ctx);
void hxu_replay_stop(hxu *ui);            /* lets go of anything held; "replay.end" */
int  hxu_replaying(const hxu *ui);
int  hxu_replay_missed(const hxu *ui);   /* events whose surface wasn't found */

#ifdef __cplusplus
}
#endif
#endif /* HXUI_H */
