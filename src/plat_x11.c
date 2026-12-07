/* ============================================================
 *  plat_x11.c -- X11 with EGL and OpenGL ES 2.0.
 *
 *  libX11, libEGL and libGLESv2 are opened at run time (dlopen), with the
 *  few types and calls needed declared below, so building needs no X or
 *  GL headers. Custom window frames use the window manager's own move and
 *  resize (_NET_WM_MOVERESIZE), so snapping and the rest still work.
 *
 *  Transparent windows (HXU_WIN_TRANSPARENT) use a 32-bit ARGB visual, which
 *  the compositor blends; after each frame the alpha becomes the window's
 *  input shape (libXext), so clicks on clear pixels go to what's below.
 *
 *  DPI: HXU_DPI in the environment, else hxu_desc.dpi, else Xft.dpi, else 96.
 *  Text input is XLookupString's (Latin-1); an input method comes later.
 *
 *  Link: -ldl -lpthread (part of libc on glibc 2.34 and later).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define _POSIX_C_SOURCE 200809L
#include "hxu_internal.h"
#include "hxu_dmabuf.h"
#include "hxu_gl.h"

#include <dlfcn.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>

/* ---- Xlib, as much as is used ------------------------------------------------- */
typedef struct _XDisplay Display;
typedef unsigned long XID, Window, Atom, KeySym, Time, VisualID;
typedef int Bool;
typedef struct Visual Visual;

typedef struct { int type; unsigned long serial; Bool send_event; Display *display; Window window; } XAnyEvent;
typedef struct {
    int type; unsigned long serial; Bool send_event; Display *display; Window window;
    Window root, subwindow; Time time; int x, y, x_root, y_root; unsigned int state, keycode; Bool same_screen;
} XKeyEvent;
typedef struct {
    int type; unsigned long serial; Bool send_event; Display *display; Window window;
    Window root, subwindow; Time time; int x, y, x_root, y_root; unsigned int state, button; Bool same_screen;
} XButtonEvent;
typedef struct {
    int type; unsigned long serial; Bool send_event; Display *display; Window window;
    Window root, subwindow; Time time; int x, y, x_root, y_root; unsigned int state; char is_hint; Bool same_screen;
} XMotionEvent;
typedef struct {
    int type; unsigned long serial; Bool send_event; Display *display; Window event, window;
    int x, y, width, height, border_width; Window above; Bool override_redirect;
} XConfigureEvent;
typedef struct {
    int type; unsigned long serial; Bool send_event; Display *display; Window window;
    Atom message_type; int format; union { char b[20]; short s[10]; long l[5]; } data;
} XClientMessageEvent;
typedef union {
    int type;
    XAnyEvent xany;
    XKeyEvent xkey;
    XButtonEvent xbutton;
    XMotionEvent xmotion;
    XConfigureEvent xconfigure;
    XClientMessageEvent xclient;
    long pad[24];
} XEvent;
typedef struct {
    long flags; int x, y, width, height, min_width, min_height, max_width, max_height, width_inc, height_inc;
    struct { int x, y; } min_aspect, max_aspect;
    int base_width, base_height, win_gravity;
} XSizeHints;

enum { KeyPress = 2, KeyRelease = 3, ButtonPress = 4, ButtonRelease = 5, MotionNotify = 6,
       FocusOut = 10, Expose = 12, ConfigureNotify = 22, ClientMessage = 33 };
#define KeyPressMask        (1L << 0)
#define KeyReleaseMask      (1L << 1)
#define ButtonPressMask     (1L << 2)
#define ButtonReleaseMask   (1L << 3)
#define PointerMotionMask   (1L << 6)
#define ExposureMask        (1L << 15)
#define StructureNotifyMask (1L << 17)
#define SubstructureNotifyMask   (1L << 19)
#define SubstructureRedirectMask (1L << 20)
#define FocusChangeMask     (1L << 21)
typedef unsigned long Colormap;
typedef struct {
    Visual *visual; VisualID visualid; int screen; int depth; int class_;
    unsigned long red_mask, green_mask, blue_mask; int colormap_size; int bits_per_rgb;
} XVisualInfo;
typedef struct {
    unsigned long background_pixmap, background_pixel, border_pixmap, border_pixel;
    int bit_gravity, win_gravity, backing_store;
    unsigned long backing_planes, backing_pixel;
    Bool save_under; long event_mask, do_not_propagate_mask; Bool override_redirect;
    Colormap colormap; unsigned long cursor;
} XSetWindowAttributes;
typedef struct { short x, y; unsigned short width, height; } XRectangle;
#define TrueColor    4
#define InputOutput  1
#define AllocNone    0
#define CWBackPixel  (1L << 1)
#define CWBorderPixel (1L << 3)
#define CWColormap   (1L << 13)
#define ShapeSet     0
#define ShapeInput   2
#define Unsorted     0
#define PMinSize (1L << 4)
#define PMaxSize (1L << 5)
#define XA_ATOM  4
#define PropModeReplace 0

#define X_FUNCS(F) \
    F(Display *, XOpenDisplay, (const char *)) \
    F(int, XCloseDisplay, (Display *)) \
    F(int, XDefaultScreen, (Display *)) \
    F(Window, XRootWindow, (Display *, int)) \
    F(Visual *, XDefaultVisual, (Display *, int)) \
    F(VisualID, XVisualIDFromVisual, (Visual *)) \
    F(Window, XCreateSimpleWindow, (Display *, Window, int, int, unsigned, unsigned, unsigned, unsigned long, unsigned long)) \
    F(Window, XCreateWindow, (Display *, Window, int, int, unsigned, unsigned, unsigned, int, unsigned, Visual *, unsigned long, XSetWindowAttributes *)) \
    F(int, XMatchVisualInfo, (Display *, int, int, int, XVisualInfo *)) \
    F(Colormap, XCreateColormap, (Display *, Window, Visual *, int)) \
    F(int, XFreeColormap, (Display *, Colormap)) \
    F(int, XSelectInput, (Display *, Window, long)) \
    F(int, XMapWindow, (Display *, Window)) \
    F(int, XDestroyWindow, (Display *, Window)) \
    F(int, XStoreName, (Display *, Window, const char *)) \
    F(Atom, XInternAtom, (Display *, const char *, Bool)) \
    F(int, XSetWMProtocols, (Display *, Window, Atom *, int)) \
    F(int, XPending, (Display *)) \
    F(int, XNextEvent, (Display *, XEvent *)) \
    F(int, XLookupString, (XKeyEvent *, char *, int, KeySym *, void *)) \
    F(KeySym, XLookupKeysym, (XKeyEvent *, int)) \
    F(int, XConnectionNumber, (Display *)) \
    F(int, XFlush, (Display *)) \
    F(int, XSendEvent, (Display *, Window, Bool, long, XEvent *)) \
    F(int, XUngrabPointer, (Display *, Time)) \
    F(int, XChangeProperty, (Display *, Window, Atom, Atom, int, int, const unsigned char *, int)) \
    F(char *, XResourceManagerString, (Display *)) \
    F(Bool, XkbSetDetectableAutoRepeat, (Display *, Bool, Bool *)) \
    F(void, XSetWMNormalHints, (Display *, Window, XSizeHints *))

/* ---- EGL ------------------------------------------------------------------------- */
typedef void *EGLDisplay, *EGLConfig, *EGLSurface, *EGLContext;
typedef int EGLint;
typedef unsigned int EGLBoolean, EGLenum;
#define EGL_ALPHA_SIZE        0x3021
#define EGL_BLUE_SIZE         0x3022
#define EGL_GREEN_SIZE        0x3023
#define EGL_RED_SIZE          0x3024
#define EGL_STENCIL_SIZE      0x3026
#define EGL_SURFACE_TYPE      0x3033
#define EGL_NATIVE_VISUAL_ID  0x302E
#define EGL_NONE              0x3038
#define EGL_RENDERABLE_TYPE   0x3040
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define EGL_OPENGL_ES_API     0x30A0
#define EGL_OPENGL_API        0x30A2
#define EGL_OPENGL_BIT        0x0008
#define EGL_WINDOW_BIT        0x0004
#define EGL_OPENGL_ES2_BIT    0x0004
#define EGL_PLATFORM_X11_KHR  0x31D5

#define EGL_FUNCS(F) \
    F(EGLDisplay, eglGetDisplay, (void *)) \
    F(EGLBoolean, eglInitialize, (EGLDisplay, EGLint *, EGLint *)) \
    F(EGLBoolean, eglBindAPI, (EGLenum)) \
    F(EGLBoolean, eglChooseConfig, (EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *)) \
    F(EGLBoolean, eglGetConfigAttrib, (EGLDisplay, EGLConfig, EGLint, EGLint *)) \
    F(EGLSurface, eglCreateWindowSurface, (EGLDisplay, EGLConfig, unsigned long, const EGLint *)) \
    F(EGLContext, eglCreateContext, (EGLDisplay, EGLConfig, EGLContext, const EGLint *)) \
    F(EGLBoolean, eglMakeCurrent, (EGLDisplay, EGLSurface, EGLSurface, EGLContext)) \
    F(EGLBoolean, eglSwapInterval, (EGLDisplay, EGLint)) \
    F(EGLBoolean, eglSwapBuffers, (EGLDisplay, EGLSurface)) \
    F(EGLBoolean, eglDestroySurface, (EGLDisplay, EGLSurface)) \
    F(EGLBoolean, eglDestroyContext, (EGLDisplay, EGLContext)) \
    F(EGLBoolean, eglTerminate, (EGLDisplay)) \
    F(EGLint, eglGetError, (void)) \
    F(void *, eglGetProcAddress, (const char *)) \
    F(const char *, eglQueryString, (EGLDisplay, EGLint)) \
    F(EGLContext, eglGetCurrentContext, (void))

static struct {
    void *x, *egl, *gles;
#define F(ret, name, args) ret (*name) args;
    X_FUNCS(F)
    EGL_FUNCS(F)
#undef F
    EGLDisplay (*eglGetPlatformDisplay)(EGLenum, void *, const intptr_t *);
    /* libXext's shape extension, for transparent windows' input; optional */
    void *xext;
    int (*XShapeQueryExtension)(Display *, int *, int *);
    void (*XShapeCombineRectangles)(Display *, Window, int, int, int, XRectangle *, int, int, int);
} L;

static int load(void) {
    if (L.x) return 0;
    void *x = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    void *e = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
    void *g = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!x || !e || !g) {
        fprintf(stderr, "hxui x11: can't open %s\n", !x ? "libX11.so.6" : !e ? "libEGL.so.1" : "libGLESv2.so.2");
        if (x) dlclose(x);
        if (e) dlclose(e);
        if (g) dlclose(g);
        return -1;
    }
#define F(ret, name, args) \
    if (!(*(void **)&L.name = dlsym(#name[0] == 'X' ? x : e, #name))) { fprintf(stderr, "hxui x11: no " #name "\n"); return -1; }
    X_FUNCS(F)
    EGL_FUNCS(F)
#undef F
    *(void **)&L.eglGetPlatformDisplay = dlsym(e, "eglGetPlatformDisplay");
    if ((L.xext = dlopen("libXext.so.6", RTLD_NOW | RTLD_LOCAL))) {
        *(void **)&L.XShapeQueryExtension = dlsym(L.xext, "XShapeQueryExtension");
        *(void **)&L.XShapeCombineRectangles = dlsym(L.xext, "XShapeCombineRectangles");
    }
    L.x = x; L.egl = e; L.gles = g;
    return 0;
}

static int desktop_gl;     /* HXU_GL=desktop: OpenGL, not ES -- the path Windows takes, for testing it here */

static void *getproc(const char *name) {
    if (desktop_gl) return L.eglGetProcAddress(name);
    void *p = dlsym(L.gles, name);
    return p ? p : L.eglGetProcAddress(name);
}

/* ---- the platform ------------------------------------------------------------- */
typedef struct {
    Display        *dpy;
    Window          win, root;
    Atom            wm_delete, wm_protocols, net_moveresize;
    EGLDisplay      edpy;
    EGLSurface      esurf;
    EGLContext      ectx;
    hxu_dmabuf      dmabuf;                 /* GPU pictures in */
    int             wake[2];
    pthread_mutex_t mtx;
    int             last_x_root, last_y_root, last_button;
    /* transparent windows */
    int             transparent, shape;     /* shape: the input shape follows the alpha */
    VisualID        vid;                    /* the visual EGL must match */
    Colormap        cmap;
    uint32_t       *px;                     /* the frame read back */
    size_t          npx;
    XRectangle     *rects, *last;           /* the input shape, and the one last sent */
    int             nrects, nlast, caprects;
} xd;

#define XD(ui) ((xd *)(ui)->pd)

static float xft_dpi(Display *d) {
    const char *r = L.XResourceManagerString(d);
    const char *p = r ? strstr(r, "Xft.dpi:") : NULL;
    if (!p) return 0;
    p += 8;
    while (*p == ' ' || *p == '\t') p++;
    return (float)atof(p);
}

static int egl_up(hxu *ui) {
    xd *x = XD(ui);
    x->edpy = L.eglGetPlatformDisplay ? L.eglGetPlatformDisplay(EGL_PLATFORM_X11_KHR, x->dpy, NULL) : NULL;
    if (!x->edpy) x->edpy = L.eglGetDisplay(x->dpy);
    EGLint maj, min;
    if (!x->edpy || !L.eglInitialize(x->edpy, &maj, &min)) { fprintf(stderr, "hxui x11: no EGL display\n"); return -1; }
    const char *api = getenv("HXU_GL");
    desktop_gl = api && !strcmp(api, "desktop");
    L.eglBindAPI(desktop_gl ? EGL_OPENGL_API : EGL_OPENGL_ES_API);
    EGLConfig cfgs[64], pick = NULL;
    EGLint n = 0;
    for (int st = 8; st >= 0 && n < 1; st -= 8) {        /* a stencil for paths, if there is one */
        const EGLint want[] = { EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, x->transparent ? 8 : 0,
                                EGL_STENCIL_SIZE, st, EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                                EGL_RENDERABLE_TYPE, desktop_gl ? EGL_OPENGL_BIT : EGL_OPENGL_ES2_BIT, EGL_NONE };
        if (!L.eglChooseConfig(x->edpy, want, cfgs, 64, &n)) n = 0;
    }
    if (n < 1) { fprintf(stderr, "hxui x11: no EGL config\n"); return -1; }
    /* the one that matches the window's visual */
    VisualID vid = x->vid;
    for (EGLint i = 0; i < n && !pick; i++) {
        EGLint v = 0;
        if (L.eglGetConfigAttrib(x->edpy, cfgs[i], EGL_NATIVE_VISUAL_ID, &v) && (VisualID)v == vid) pick = cfgs[i];
    }
    if (!pick) pick = cfgs[0];
    x->esurf = L.eglCreateWindowSurface(x->edpy, pick, x->win, NULL);
    const EGLint ctx[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    x->ectx = L.eglCreateContext(x->edpy, pick, NULL, desktop_gl ? ctx + 2 : ctx);   /* desktop: a compatibility context */
    if (!x->esurf || !x->ectx || !L.eglMakeCurrent(x->edpy, x->esurf, x->esurf, x->ectx)) {
        fprintf(stderr, "hxui x11: EGL surface/context failed (0x%x)\n", L.eglGetError());
        return -1;
    }
    L.eglSwapInterval(x->edpy, 1);
    return 0;
}

static int p_open(hxu *ui, const hxu_desc *d) {
    if (load()) return -1;
    xd *x = calloc(1, sizeof *x);
    if (!x) return -1;
    ui->pd = x;
    x->wake[0] = x->wake[1] = -1;
    pthread_mutex_init(&x->mtx, NULL);
    if (!(x->dpy = L.XOpenDisplay(NULL))) { fprintf(stderr, "hxui x11: no display\n"); return -1; }
    int scr = L.XDefaultScreen(x->dpy);
    x->root = L.XRootWindow(x->dpy, scr);

    const char *env = getenv("HXU_DPI");
    float dpi = env && atof(env) > 0 ? (float)atof(env) : d->dpi > 0 ? d->dpi : xft_dpi(x->dpy);
    ui->dpi = dpi > 0 ? dpi : 96;
    float ppu = ui->dpi / 96.0f / (float)(1 << HXU_GRAIN);
    ui->w_px = (int)((float)(d->width ? d->width : HXU_DP(640)) * ppu + 0.5f);
    ui->h_px = (int)((float)(d->height ? d->height : HXU_DP(480)) * ppu + 0.5f);

    hxu_color bg = d->background;
    uint32_t flags = d->flags;
    x->vid = L.XVisualIDFromVisual(L.XDefaultVisual(x->dpy, scr));
    if (flags & HXU_WIN_TRANSPARENT) {
        XVisualInfo vi;
        if (L.XMatchVisualInfo(x->dpy, scr, 32, TrueColor, &vi)) {     /* ARGB: the compositor blends it */
            XSetWindowAttributes wa;
            memset(&wa, 0, sizeof wa);
            x->cmap = wa.colormap = L.XCreateColormap(x->dpy, x->root, vi.visual, AllocNone);
            x->win = L.XCreateWindow(x->dpy, x->root, 0, 0, (unsigned)ui->w_px, (unsigned)ui->h_px, 0, 32, InputOutput,
                                     vi.visual, CWColormap | CWBorderPixel | CWBackPixel, &wa);
            x->vid = vi.visualid;
            x->transparent = 1;
            int ev, er;
            x->shape = L.XShapeCombineRectangles && L.XShapeQueryExtension && L.XShapeQueryExtension(x->dpy, &ev, &er);
            if (!x->shape) fprintf(stderr, "hxui x11: no shape extension: clicks won't go through clear pixels\n");
        } else {
            fprintf(stderr, "hxui x11: no 32-bit visual: the window won't be transparent\n");
        }
        flags |= HXU_WIN_UNDECORATED;
    }
    if (!x->win)
        x->win = L.XCreateSimpleWindow(x->dpy, x->root, 0, 0, (unsigned)ui->w_px, (unsigned)ui->h_px, 0, 0, bg & 0xFFFFFF);
    L.XSelectInput(x->dpy, x->win, KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask |
                                   PointerMotionMask | ExposureMask | StructureNotifyMask | FocusChangeMask);
    L.XStoreName(x->dpy, x->win, d->title ? d->title : "hxui");
    x->wm_delete = L.XInternAtom(x->dpy, "WM_DELETE_WINDOW", 0);
    x->wm_protocols = L.XInternAtom(x->dpy, "WM_PROTOCOLS", 0);
    x->net_moveresize = L.XInternAtom(x->dpy, "_NET_WM_MOVERESIZE", 0);
    L.XSetWMProtocols(x->dpy, x->win, &x->wm_delete, 1);
    if (flags & HXU_WIN_UNDECORATED) {
        long hints[5] = { 2, 0, 0, 0, 0 };          /* MWM_HINTS_DECORATIONS, none */
        Atom a = L.XInternAtom(x->dpy, "_MOTIF_WM_HINTS", 0);
        L.XChangeProperty(x->dpy, x->win, a, a, 32, PropModeReplace, (unsigned char *)hints, 5);
    }
    if (d->flags & HXU_WIN_FULLSCREEN) {
        Atom st = L.XInternAtom(x->dpy, "_NET_WM_STATE", 0), fs = L.XInternAtom(x->dpy, "_NET_WM_STATE_FULLSCREEN", 0);
        L.XChangeProperty(x->dpy, x->win, st, XA_ATOM, 32, PropModeReplace, (unsigned char *)&fs, 1);
    }
    if (d->flags & HXU_WIN_FIXED_SIZE) {
        XSizeHints h;
        memset(&h, 0, sizeof h);
        h.flags = PMinSize | PMaxSize;
        h.min_width = h.max_width = ui->w_px;
        h.min_height = h.max_height = ui->h_px;
        L.XSetWMNormalHints(x->dpy, x->win, &h);
    }
    L.XkbSetDetectableAutoRepeat(x->dpy, 1, NULL);   /* repeats as presses without releases */
    L.XMapWindow(x->dpy, x->win);
    L.XFlush(x->dpy);

    if (pipe(x->wake)) return -1;
    fcntl(x->wake[0], F_SETFL, O_NONBLOCK);
    fcntl(x->wake[1], F_SETFL, O_NONBLOCK);

    if (egl_up(ui)) return -1;
    if (hxu_gles2_init(ui, getproc)) return -1;
    ui->gfx = &hxu_gles2;
    if (getenv("HXU_VERBOSE")) fprintf(stderr, "hxui x11: %s, %.0f dpi\n", hxu_gles2_renderer(ui), ui->dpi);
    return 0;
}

/* several windows in one program: each frame, make this one's context the current one */
static void current(xd *x) {
    if (x->ectx && L.eglGetCurrentContext() != x->ectx) L.eglMakeCurrent(x->edpy, x->esurf, x->esurf, x->ectx);
}

static void p_close(hxu *ui) {
    xd *x = XD(ui);
    if (!x) return;
    current(x);
    if (ui->gd) hxu_gles2_done(ui);
    if (x->edpy) {
        L.eglMakeCurrent(x->edpy, NULL, NULL, NULL);
        if (x->ectx) L.eglDestroyContext(x->edpy, x->ectx);
        if (x->esurf) L.eglDestroySurface(x->edpy, x->esurf);
        L.eglTerminate(x->edpy);
    }
    if (x->dpy) {
        if (x->win) L.XDestroyWindow(x->dpy, x->win);
        if (x->cmap) L.XFreeColormap(x->dpy, x->cmap);
        L.XCloseDisplay(x->dpy);
    }
    free(x->px);
    free(x->rects);
    free(x->last);
    if (x->wake[0] >= 0) { close(x->wake[0]); close(x->wake[1]); }
    pthread_mutex_destroy(&x->mtx);
    free(x);
    ui->pd = NULL;
}

/* ---- input ------------------------------------------------------------------- */
static uint16_t mods_of(unsigned state) {
    uint16_t m = 0;
    if (state & 1) m |= HXU_MOD_SHIFT;
    if (state & 2) m |= HXU_MOD_CAPS;
    if (state & 4) m |= HXU_MOD_CTRL;
    if (state & 8) m |= HXU_MOD_ALT;
    if (state & 64) m |= HXU_MOD_SUPER;
    return m;
}

static uint32_t key_of(KeySym k) {
    if (k >= 0x20 && k <= 0x7E) return (k >= 'A' && k <= 'Z') ? (uint32_t)(k + 32) : (uint32_t)k;
    if (k >= 0xA0 && k <= 0xFF) return (uint32_t)k;            /* Latin-1 keysyms are their code points */
    if (k >= 0xFFBE && k <= 0xFFC9) return HXU_KEY_F1 + (uint32_t)(k - 0xFFBE);
    switch (k) {
    case 0xFF08: return HXU_KEY_BACKSPACE;
    case 0xFF09: return HXU_KEY_TAB;
    case 0xFF0D: case 0xFF8D: return HXU_KEY_ENTER;
    case 0xFF1B: return HXU_KEY_ESCAPE;
    case 0xFFFF: return HXU_KEY_DELETE;
    case 0xFF50: return HXU_KEY_HOME;
    case 0xFF51: return HXU_KEY_LEFT;
    case 0xFF52: return HXU_KEY_UP;
    case 0xFF53: return HXU_KEY_RIGHT;
    case 0xFF54: return HXU_KEY_DOWN;
    case 0xFF55: return HXU_KEY_PAGE_UP;
    case 0xFF56: return HXU_KEY_PAGE_DOWN;
    case 0xFF57: return HXU_KEY_END;
    case 0xFF63: return HXU_KEY_INSERT;
    case 0xFFE1: case 0xFFE2: return HXU_KEY_SHIFT;
    case 0xFFE3: case 0xFFE4: return HXU_KEY_CTRL;
    case 0xFFE9: case 0xFFEA: return HXU_KEY_ALT;
    case 0xFFEB: case 0xFFEC: return HXU_KEY_SUPER;
    }
    return 0;
}

static void latin1_to_utf8(const char *in, int n, char *out) {
    int o = 0;
    for (int i = 0; i < n && o < 6; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c < 0x20 || c == 0x7F) continue;           /* controls come as keys */
        if (c < 0x80) out[o++] = (char)c;
        else { out[o++] = (char)(0xC0 | (c >> 6)); out[o++] = (char)(0x80 | (c & 0x3F)); }
    }
    out[o] = 0;
}

static void p_pump(hxu *ui) {
    xd *x = XD(ui);
    char drain[64];
    current(x);
    while (read(x->wake[0], drain, sizeof drain) > 0) ;
    while (L.XPending(x->dpy)) {
        XEvent e;
        L.XNextEvent(x->dpy, &e);
        switch (e.type) {
        case ConfigureNotify:
            hxu_feed_resize(ui, e.xconfigure.width, e.xconfigure.height);
            break;
        case Expose:
            ui->dirty = 1;
            break;
        case ClientMessage:
            if (e.xclient.message_type == x->wm_protocols && (Atom)e.xclient.data.l[0] == x->wm_delete)
                hxu__request_close(ui);
            break;
        case MotionNotify:
            hxu_feed_pointer(ui, HXU_EV_POINTER_MOVE, (float)e.xmotion.x, (float)e.xmotion.y, 0, mods_of(e.xmotion.state));
            break;
        case ButtonPress:
        case ButtonRelease: {
            XButtonEvent *b = &e.xbutton;
            float bx = (float)b->x, by = (float)b->y;
            uint16_t m = mods_of(b->state);
            if (b->button >= 4 && b->button <= 7) {
                if (e.type == ButtonPress)
                    hxu_feed_wheel(ui, bx, by, b->button == 6 ? -1 : b->button == 7 ? 1 : 0,
                                   b->button == 4 ? -1 : b->button == 5 ? 1 : 0, m);
                break;
            }
            if (e.type == ButtonPress) { x->last_x_root = b->x_root; x->last_y_root = b->y_root; x->last_button = (int)b->button; }
            hxu_feed_pointer(ui, e.type == ButtonPress ? HXU_EV_POINTER_DOWN : HXU_EV_POINTER_UP, bx, by, (int)b->button, m);
            break;
        }
        case KeyPress:
        case KeyRelease: {
            static unsigned last_down;
            XKeyEvent *k = &e.xkey;
            uint32_t key = key_of(L.XLookupKeysym(k, 0));
            int repeat = e.type == KeyPress && last_down == k->keycode;
            last_down = e.type == KeyPress ? k->keycode : 0;
            if (key) hxu_feed_key(ui, e.type == KeyPress ? HXU_EV_KEY_DOWN : HXU_EV_KEY_UP, key, k->keycode, mods_of(k->state), repeat);
            if (e.type == KeyPress && !(k->state & (4 | 8))) {
                char buf[16], utf[8];
                KeySym ks;
                int n = L.XLookupString(k, buf, sizeof buf, &ks, NULL);
                latin1_to_utf8(buf, n, utf);
                if (utf[0]) hxu_feed_text(ui, utf);
            }
            break;
        }
        case FocusOut:                     /* a release we'll never see */
            if (ui->buttons) { ui->buttons = 0; ui->capture = NULL; }
            break;
        }
    }
}

static void p_wait(hxu *ui, int ms) {
    xd *x = XD(ui);
    if (L.XPending(x->dpy)) return;
    struct pollfd f[2] = { { L.XConnectionNumber(x->dpy), POLLIN, 0 }, { x->wake[0], POLLIN, 0 } };
    poll(f, 2, ms);
}

static void p_wake(hxu *ui) {
    xd *x = XD(ui);
    char c = 1;
    if (x && x->wake[1] >= 0 && write(x->wake[1], &c, 1) < 0) { /* full: already awake */ }
}

static int add_rect(xd *x, int x0, int y, int w) {
    if (x->nrects == x->caprects) {
        int cap = x->caprects ? x->caprects * 2 : 256;
        XRectangle *r = realloc(x->rects, sizeof *r * (size_t)cap);
        if (!r) return -1;
        x->rects = r; x->caprects = cap;
    }
    x->rects[x->nrects++] = (XRectangle){ (short)x0, (short)y, (unsigned short)w, 1 };
    return 0;
}

/* The input shape from the frame's alpha: runs of pixels that aren't clear, row by
   row, and a row the same as the one above grows the rectangles above instead.
   Sent only when it changed. */
static void reshape(hxu *ui, xd *x) {
    int w = ui->w_px, h = ui->h_px;
    size_t n = (size_t)w * (size_t)h;
    if (n > x->npx) { free(x->px); x->px = malloc(n * sizeof *x->px); x->npx = x->px ? n : 0; }
    if (!x->px || !ui->gfx->read || ui->gfx->read(ui, x->px)) return;
    x->nrects = 0;
    int prev = 0, prev_n = 0;                    /* the previous row's rects: from prev, prev_n of them */
    for (int y = 0; y < h; y++) {
        const uint32_t *row = x->px + (size_t)y * (size_t)w;
        int start = x->nrects;
        for (int i = 0; i < w;) {
            while (i < w && !(row[i] >> 24)) i++;
            int a = i;
            while (i < w && (row[i] >> 24)) i++;
            if (i > a && add_rect(x, a, y, i - a)) return;
        }
        int cnt = x->nrects - start, same = cnt == prev_n && cnt > 0;
        for (int k = 0; same && k < cnt; k++)
            same = x->rects[start + k].x == x->rects[prev + k].x && x->rects[start + k].width == x->rects[prev + k].width;
        if (same) {                              /* grow the band above */
            for (int k = 0; k < cnt; k++) x->rects[prev + k].height++;
            x->nrects = start;
        } else {
            prev = start; prev_n = cnt;
        }
    }
    if (x->nrects == x->nlast && (!x->nrects || !memcmp(x->rects, x->last, sizeof *x->rects * (size_t)x->nrects))) return;
    L.XShapeCombineRectangles(x->dpy, x->win, ShapeInput, 0, 0, x->rects, x->nrects, ShapeSet, Unsorted);
    XRectangle *keep = realloc(x->last, sizeof *keep * (size_t)(x->nrects ? x->nrects : 1));
    if (keep) { memcpy(keep, x->rects, sizeof *keep * (size_t)x->nrects); x->last = keep; x->nlast = x->nrects; }
}

static void p_present(hxu *ui) {
    xd *x = XD(ui);
    if (x->shape) reshape(ui, x);
    L.eglSwapBuffers(x->edpy, x->esurf);
}

static uintptr_t p_handle(hxu *ui) { return XD(ui) ? (uintptr_t)XD(ui)->win : 0; }

static void p_title(hxu *ui, const char *t) {
    xd *x = XD(ui);
    L.XStoreName(x->dpy, x->win, t ? t : "");
    L.XFlush(x->dpy);
}

/* hand the drag to the window manager: it moves or resizes, snapping and all */
static void moveresize(hxu *ui, long dir) {
    xd *x = XD(ui);
    XEvent e;
    memset(&e, 0, sizeof e);
    e.xclient.type = ClientMessage;
    e.xclient.window = x->win;
    e.xclient.message_type = x->net_moveresize;
    e.xclient.format = 32;
    e.xclient.data.l[0] = x->last_x_root;
    e.xclient.data.l[1] = x->last_y_root;
    e.xclient.data.l[2] = dir;
    e.xclient.data.l[3] = x->last_button ? x->last_button : 1;
    e.xclient.data.l[4] = 1;
    L.XUngrabPointer(x->dpy, 0);
    L.XSendEvent(x->dpy, x->root, 0, SubstructureRedirectMask | SubstructureNotifyMask, &e);
    L.XFlush(x->dpy);
    ui->buttons = 0;                       /* the window manager has the release now */
    ui->capture = NULL;
}

static void p_begin_move(hxu *ui) { moveresize(ui, 8); }

static void p_begin_resize(hxu *ui, int edges) {
    static const long dir[16] = {
        /* none */ -1, /* L */ 7, /* R */ 3, -1, /* T */ 1, /* TL */ 0, /* TR */ 2, -1,
        /* B */ 5, /* BL */ 6, /* BR */ 4, -1, -1, -1, -1, -1 };
    long d = dir[edges & 15];
    if (d >= 0) moveresize(ui, d);
}

static void p_lock(hxu *ui) { pthread_mutex_lock(&XD(ui)->mtx); }
static void p_unlock(hxu *ui) { pthread_mutex_unlock(&XD(ui)->mtx); }
static uintptr_t p_self(void) { return (uintptr_t)pthread_self(); }
static uint64_t p_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

/* GPU pictures (hxu_dmabuf.h) */
static int p_gpu_types(hxu *ui) {
    hxu_dmabuf_init(&XD(ui)->dmabuf, XD(ui)->edpy, (const char *(*)(void *, int))L.eglQueryString, getproc);
    return XD(ui)->dmabuf.ok ? HXU_GPU_DMABUF : 0;
}
static int p_gpu_bind(hxu *ui, const hxu_gpu_picture *pic, int plane, int w, int h) {
    return p_gpu_types(ui) ? hxu_dmabuf_bind(&XD(ui)->dmabuf, XD(ui)->edpy, pic, plane, w, h) : -1;
}

const hxu_plat hxu_platform = {
    "x11", p_open, p_close, p_pump, p_wait, p_wake, p_present, p_title, p_begin_move, p_begin_resize,
    p_lock, p_unlock, p_self, p_now, p_handle, p_gpu_types, p_gpu_bind
};
