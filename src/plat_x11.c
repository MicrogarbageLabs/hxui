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
 *
 *  Text input goes through an input method (XIM: ibus, fcitx, or Xlib's
 *  own compose and dead keys) and Xutf8LookupString. XIM needs a real
 *  LC_CTYPE, so if the program's is still "C" it's set from the
 *  environment (LC_CTYPE only, as GLFW and SDL do). With no input method
 *  it falls back to XLookupString (Latin-1).
 *
 *  The clipboard is CLIPBOARD (not PRIMARY): served as TARGETS, UTF8_STRING
 *  and STRING while this program owns it; read as UTF8_STRING (else
 *  STRING), INCR transfers included. Cursors come from the cursor theme
 *  through libXcursor when it's there, else from the core cursor font.
 *
 *  Wheels: with XInput 2.1 (libXi), scrolling comes from the pointer's
 *  scroll valuators, so touchpads and high-resolution wheels give fine
 *  steps (120 a notch); the wheel buttons the server makes from the same
 *  scrolling are dropped. Without it, wheel buttons are 120 each.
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
#include <limits.h>
#include <locale.h>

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
typedef struct {
    int type; unsigned long serial; Bool send_event; Display *display;
    Window owner, requestor; Atom selection, target, property; Time time;
} XSelectionRequestEvent;
typedef struct {
    int type; unsigned long serial; Bool send_event; Display *display;
    Window requestor; Atom selection, target, property; Time time;
} XSelectionEvent;
typedef struct {
    int type; unsigned long serial; Bool send_event; Display *display; Window window; Atom selection; Time time;
} XSelectionClearEvent;
typedef struct {
    int type; unsigned long serial; Bool send_event; Display *display; Window window; Atom atom; Time time; int state;
} XPropertyEvent;
typedef struct {
    int type; unsigned long serial; Bool send_event; Display *display; int extension, evtype; unsigned cookie; void *data;
} XGenericEventCookie;
typedef union {
    int type;
    XAnyEvent xany;
    XKeyEvent xkey;
    XButtonEvent xbutton;
    XMotionEvent xmotion;
    XConfigureEvent xconfigure;
    XClientMessageEvent xclient;
    XSelectionRequestEvent xselectionrequest;
    XSelectionEvent xselection;
    XSelectionClearEvent xselectionclear;
    XPropertyEvent xproperty;
    XGenericEventCookie xcookie;
    long pad[24];
} XEvent;
typedef struct {
    long flags; int x, y, width, height, min_width, min_height, max_width, max_height, width_inc, height_inc;
    struct { int x, y; } min_aspect, max_aspect;
    int base_width, base_height, win_gravity;
} XSizeHints;

enum { KeyPress = 2, KeyRelease = 3, ButtonPress = 4, ButtonRelease = 5, MotionNotify = 6,
       FocusIn = 9, FocusOut = 10, Expose = 12, ConfigureNotify = 22, PropertyNotify = 28,
       SelectionClear = 29, SelectionRequest = 30, SelectionNotify = 31, ClientMessage = 33, GenericEvent = 35 };
#define PropertyChangeMask  (1L << 22)
#define PropertyNewValue 0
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
#define XA_STRING 31
typedef XID Pixmap, Cursor;
typedef struct { unsigned long pixel; unsigned short red, green, blue; char flags, pad; } XColor;
typedef struct _XIM *XIM;
typedef struct _XIC *XIC;
#define XIMPreeditNothing 0x0008L
#define XIMStatusNothing  0x0400L
enum { XBufferOverflow = -1, XLookupChars = 2, XLookupKeySym = 3, XLookupBoth = 4 };

/* XInput 2.1, as much as is used */
typedef struct { int type, sourceid; } XIAnyClassInfo;
typedef struct { int type, sourceid, number, scroll_type; double increment; int flags; } XIScrollClassInfo;
typedef struct { int type, sourceid, number; Atom label; double min, max, value; int resolution, mode; } XIValuatorClassInfo;
typedef struct { int deviceid; char *name; int use, attachment; Bool enabled; int num_classes; XIAnyClassInfo **classes; } XIDeviceInfo;
typedef struct { int deviceid, mask_len; unsigned char *mask; } XIEventMask;
typedef struct { int mask_len; unsigned char *mask; } XIButtonState;
typedef struct { int mask_len; unsigned char *mask; double *values; } XIValuatorState;
typedef struct { int base, latched, locked, effective; } XIModifierState;
typedef struct {
    int type; unsigned long serial; Bool send_event; Display *display; int extension, evtype; Time time;
    int deviceid, sourceid, detail; Window root, event, child;
    double root_x, root_y, event_x, event_y; int flags;
    XIButtonState buttons; XIValuatorState valuators; XIModifierState mods, group;
} XIDeviceEvent;
typedef struct {
    int type; unsigned long serial; Bool send_event; Display *display; int extension, evtype; Time time;
    int deviceid, sourceid, reason, num_classes; XIAnyClassInfo **classes;
} XIDeviceChangedEvent;
enum { XIAllMasterDevices = 1, XIMasterPointer = 1, XIValuatorClass = 2, XIScrollClass = 3, XIScrollTypeVertical = 1,
       XI_DeviceChanged = 1, XI_Motion = 6, XI_Enter = 7 };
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
    F(void, XSetWMNormalHints, (Display *, Window, XSizeHints *)) \
    /* the clipboard */ \
    F(int, XSetSelectionOwner, (Display *, Atom, Window, Time)) \
    F(Window, XGetSelectionOwner, (Display *, Atom)) \
    F(int, XConvertSelection, (Display *, Atom, Atom, Atom, Window, Time)) \
    F(int, XGetWindowProperty, (Display *, Window, Atom, long, long, Bool, Atom, Atom *, int *, unsigned long *, unsigned long *, unsigned char **)) \
    F(int, XDeleteProperty, (Display *, Window, Atom)) \
    F(int, XFree, (void *)) \
    F(Bool, XCheckTypedWindowEvent, (Display *, Window, int, XEvent *)) \
    F(long, XMaxRequestSize, (Display *)) \
    F(long, XExtendedMaxRequestSize, (Display *)) \
    /* cursors */ \
    F(Cursor, XCreateFontCursor, (Display *, unsigned)) \
    F(int, XDefineCursor, (Display *, Window, Cursor)) \
    F(int, XFreeCursor, (Display *, Cursor)) \
    F(Pixmap, XCreateBitmapFromData, (Display *, Window, const char *, unsigned, unsigned)) \
    F(Cursor, XCreatePixmapCursor, (Display *, Pixmap, Pixmap, XColor *, XColor *, unsigned, unsigned)) \
    F(int, XFreePixmap, (Display *, Pixmap)) \
    /* the input method */ \
    F(char *, XSetLocaleModifiers, (const char *)) \
    F(XIM, XOpenIM, (Display *, void *, char *, char *)) \
    F(int, XCloseIM, (XIM)) \
    F(XIC, XCreateIC, (XIM, ...)) \
    F(void, XDestroyIC, (XIC)) \
    F(void, XSetICFocus, (XIC)) \
    F(void, XUnsetICFocus, (XIC)) \
    F(Bool, XFilterEvent, (XEvent *, Window)) \
    F(int, Xutf8LookupString, (XIC, XKeyEvent *, char *, int, KeySym *, int *)) \
    /* extension events (XInput 2) */ \
    F(Bool, XQueryExtension, (Display *, const char *, int *, int *, int *)) \
    F(Bool, XGetEventData, (Display *, XGenericEventCookie *)) \
    F(void, XFreeEventData, (Display *, XGenericEventCookie *))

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
    /* libXcursor, for themed cursors; optional */
    void *xcursor;
    Cursor (*XcursorLibraryLoadCursor)(Display *, const char *);
    /* libXi, for smooth scrolling; optional */
    void *xi;
    int (*XIQueryVersion)(Display *, int *, int *);
    int (*XISelectEvents)(Display *, Window, XIEventMask *, int);
    XIDeviceInfo *(*XIQueryDevice)(Display *, int, int *);
    void (*XIFreeDeviceInfo)(XIDeviceInfo *);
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
    if ((L.xcursor = dlopen("libXcursor.so.1", RTLD_NOW | RTLD_LOCAL)))
        *(void **)&L.XcursorLibraryLoadCursor = dlsym(L.xcursor, "XcursorLibraryLoadCursor");
    if ((L.xi = dlopen("libXi.so.6", RTLD_NOW | RTLD_LOCAL))) {
        *(void **)&L.XIQueryVersion = dlsym(L.xi, "XIQueryVersion");
        *(void **)&L.XISelectEvents = dlsym(L.xi, "XISelectEvents");
        *(void **)&L.XIQueryDevice = dlsym(L.xi, "XIQueryDevice");
        *(void **)&L.XIFreeDeviceInfo = dlsym(L.xi, "XIFreeDeviceInfo");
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
    Time            time;                   /* the server time of the last input, for selections */
    /* the clipboard */
    Atom            a_clipboard, a_targets, a_utf8, a_incr, a_prop;
    char           *clip;                   /* what we offer while we own CLIPBOARD; NULL: we don't */
    size_t          nclip;
    /* cursors, loaded on first use */
    Cursor          cursors[HXU_CURSOR_COUNT];
    /* the input method; NULL: XLookupString */
    XIM             im;
    XIC             ic;
    /* smooth scrolling (XInput 2.1); xi_opcode 0: none */
    int             xi_opcode, scroll_dev, nscroll;
    struct { int number, vertical, valid; double increment, last; } scroll[8];
    double          acc_x, acc_y;           /* 120ths not yet sent */
    Time            smooth_time[2];         /* the last smooth scroll, horizontally and vertically */
    int             smooth_seen[2];
    double          mx, my;                 /* the last pointer position fed */
} xd;

/* which of this program's windows owns CLIPBOARD: asking ourselves would
   wait for an answer only we can give */
static xd *clip_owner;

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

/* ---- the input method ------------------------------------------------------------ */
static void im_open(xd *x) {
    const char *lc = setlocale(LC_CTYPE, NULL);
    if (!lc || !strcmp(lc, "C") || !strcmp(lc, "POSIX")) setlocale(LC_CTYPE, "");   /* XIM needs a real one */
    L.XSetLocaleModifiers("");                          /* XMODIFIERS: @im=ibus, fcitx, ... */
    if (!(x->im = L.XOpenIM(x->dpy, NULL, NULL, NULL))) {
        L.XSetLocaleModifiers("@im=none");              /* no server: Xlib's own compose still works */
        x->im = L.XOpenIM(x->dpy, NULL, NULL, NULL);
    }
    if (!x->im) return;
    x->ic = L.XCreateIC(x->im, "inputStyle", XIMPreeditNothing | XIMStatusNothing,
                        "clientWindow", x->win, "focusWindow", x->win, (char *)NULL);
    if (!x->ic) { L.XCloseIM(x->im); x->im = NULL; }
}

/* ---- smooth scrolling (XInput 2.1) --------------------------------------------------- */
static uint16_t mods_of(unsigned state);

static void scroll_classes(xd *x, int dev, XIAnyClassInfo **cl, int n) {
    x->scroll_dev = dev;
    x->nscroll = 0;
    for (int i = 0; i < n && x->nscroll < 8; i++) {
        if (cl[i]->type != XIScrollClass) continue;
        const XIScrollClassInfo *sc = (const XIScrollClassInfo *)cl[i];
        if (sc->increment == 0) continue;
        x->scroll[x->nscroll].number = sc->number;
        x->scroll[x->nscroll].vertical = sc->scroll_type == XIScrollTypeVertical;
        x->scroll[x->nscroll].increment = sc->increment;
        x->scroll[x->nscroll].valid = 0;
        for (int j = 0; j < n; j++) {                   /* where the axis is now: the first step counts */
            const XIValuatorClassInfo *v = (const XIValuatorClassInfo *)cl[j];
            if (v->type == XIValuatorClass && v->number == sc->number) {
                x->scroll[x->nscroll].last = v->value;
                x->scroll[x->nscroll].valid = 1;
            }
        }
        x->nscroll++;
    }
    x->acc_x = x->acc_y = 0;
}

static void query_scroll(xd *x, int dev) {
    int n = 0;
    XIDeviceInfo *info = L.XIQueryDevice(x->dpy, dev, &n);
    x->scroll_dev = dev;
    x->nscroll = 0;
    if (info && n > 0) scroll_classes(x, dev, info[0].classes, info[0].num_classes);
    if (info) L.XIFreeDeviceInfo(info);
}

static void xi_open(xd *x) {
    int ev, err, maj = 2, min = 1;
    if (!L.XIQueryVersion || !L.XISelectEvents || !L.XIQueryDevice || !L.XIFreeDeviceInfo ||
        !L.XQueryExtension(x->dpy, "XInputExtension", &x->xi_opcode, &ev, &err) ||
        L.XIQueryVersion(x->dpy, &maj, &min) || maj < 2 || (maj == 2 && min < 1)) {
        x->xi_opcode = 0;
        return;
    }
    unsigned char m[1] = { (1 << XI_DeviceChanged) | (1 << XI_Motion) | (1 << XI_Enter) };
    XIEventMask em = { XIAllMasterDevices, sizeof m, m };
    L.XISelectEvents(x->dpy, x->win, &em, 1);
    int n = 0;
    XIDeviceInfo *all = L.XIQueryDevice(x->dpy, XIAllMasterDevices, &n);
    for (int i = 0; all && i < n; i++)
        if (all[i].use == XIMasterPointer) { scroll_classes(x, all[i].deviceid, all[i].classes, all[i].num_classes); break; }
    if (all) L.XIFreeDeviceInfo(all);
}

static void move_to(hxu *ui, xd *x, double px, double py, uint16_t mods) {
    if (px == x->mx && py == x->my) return;            /* scrolling alone: no move */
    x->mx = px; x->my = py;
    hxu_feed_pointer(ui, HXU_EV_POINTER_MOVE, (float)px, (float)py, 0, mods);
}

/* An XI2 motion: the pointer's position, and its scroll valuators' change as wheel 120ths */
static void xi_motion(hxu *ui, xd *x, const XIDeviceEvent *d) {
    uint16_t mods = mods_of((unsigned)d->mods.effective);
    x->time = d->time;
    move_to(ui, x, d->event_x, d->event_y, mods);
    if (d->deviceid != x->scroll_dev) query_scroll(x, d->deviceid);
    double dx = 0, dy = 0;
    for (int i = 0, k = 0; i < d->valuators.mask_len * 8; i++) {
        if (!(d->valuators.mask[i >> 3] & (1 << (i & 7)))) continue;
        double v = d->valuators.values[k++];
        for (int j = 0; j < x->nscroll; j++) {
            if (x->scroll[j].number != i) continue;
            if (x->scroll[j].valid) {
                double step = (v - x->scroll[j].last) / x->scroll[j].increment * 120.0;
                if (x->scroll[j].vertical) dy += step; else dx += step;
            }
            x->scroll[j].last = v;
            x->scroll[j].valid = 1;
        }
    }
    if (dx != 0) { x->smooth_time[0] = d->time; x->smooth_seen[0] = 1; }
    if (dy != 0) { x->smooth_time[1] = d->time; x->smooth_seen[1] = 1; }
    x->acc_x += dx; x->acc_y += dy;
    int32_t ix = (int32_t)x->acc_x, iy = (int32_t)x->acc_y;   /* toward zero; the rest waits */
    x->acc_x -= ix; x->acc_y -= iy;
    if (ix || iy) hxu_feed_wheel(ui, (float)x->mx, (float)x->my, ix, iy, mods);
}

static void xi_event(hxu *ui, xd *x, XGenericEventCookie *c) {
    if (!x->xi_opcode || c->extension != x->xi_opcode || !L.XGetEventData(x->dpy, c)) return;
    if (c->evtype == XI_Motion) xi_motion(ui, x, c->data);
    else if (c->evtype == XI_DeviceChanged) {        /* another device took over the pointer */
        const XIDeviceChangedEvent *d = c->data;
        scroll_classes(x, d->deviceid, d->classes, d->num_classes);
    } else if (c->evtype == XI_Enter) {              /* the valuators moved while we didn't see them */
        for (int j = 0; j < x->nscroll; j++) x->scroll[j].valid = 0;
        x->acc_x = x->acc_y = 0;
    }
    L.XFreeEventData(x->dpy, c);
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
                                   PointerMotionMask | ExposureMask | StructureNotifyMask | FocusChangeMask |
                                   PropertyChangeMask);
    L.XStoreName(x->dpy, x->win, d->title ? d->title : "hxui");
    x->wm_delete = L.XInternAtom(x->dpy, "WM_DELETE_WINDOW", 0);
    x->wm_protocols = L.XInternAtom(x->dpy, "WM_PROTOCOLS", 0);
    x->net_moveresize = L.XInternAtom(x->dpy, "_NET_WM_MOVERESIZE", 0);
    L.XSetWMProtocols(x->dpy, x->win, &x->wm_delete, 1);
    x->a_clipboard = L.XInternAtom(x->dpy, "CLIPBOARD", 0);
    x->a_targets = L.XInternAtom(x->dpy, "TARGETS", 0);
    x->a_utf8 = L.XInternAtom(x->dpy, "UTF8_STRING", 0);
    x->a_incr = L.XInternAtom(x->dpy, "INCR", 0);
    x->a_prop = L.XInternAtom(x->dpy, "HXU_CLIPBOARD", 0);
    im_open(x);
    xi_open(x);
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
    if (getenv("HXU_VERBOSE"))
        fprintf(stderr, "hxui x11: %s, %.0f dpi, input method %s, smooth scrolling %s (%d scroll axes)\n",
                hxu_gles2_renderer(ui), ui->dpi, x->ic ? "yes" : "no", x->xi_opcode ? "yes" : "no", x->nscroll);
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
    if (clip_owner == x) clip_owner = NULL;
    free(x->clip);
    if (x->ic) L.XDestroyIC(x->ic);
    if (x->im) L.XCloseIM(x->im);
    if (x->dpy) {
        for (int i = 0; i < HXU_CURSOR_COUNT; i++) if (x->cursors[i]) L.XFreeCursor(x->dpy, x->cursors[i]);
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
    case 0xFF67: case 0x1008FF65: return HXU_KEY_MENU;       /* Menu, XF86MenuKB */
    case 0x1008FF26: return HXU_KEY_BACK;                    /* the XF86 keysyms from here */
    case 0x1008FF18: return HXU_KEY_HOMEPAGE;
    case 0x1008FF2A: case 0x1008FF2F: return HXU_KEY_POWER;  /* PowerOff, Sleep */
    case 0x1008FF14: return HXU_KEY_PLAY_PAUSE;              /* AudioPlay: what a play/pause key is here */
    case 0x1008FF31: return HXU_KEY_PAUSE;
    case 0x1008FF15: return HXU_KEY_STOP;
    case 0x1008FF17: return HXU_KEY_NEXT;
    case 0x1008FF16: return HXU_KEY_PREVIOUS;
    case 0x1008FF3E: return HXU_KEY_REWIND;
    case 0x1008FF97: return HXU_KEY_FORWARD;
    case 0x1008FF13: return HXU_KEY_VOLUME_UP;
    case 0x1008FF11: return HXU_KEY_VOLUME_DOWN;
    case 0x1008FF12: return HXU_KEY_MUTE;
    }
    return HXU_KEY_OTHER;
}

/* Latin-1 to UTF-8; out holds 2 * n + 1 */
static size_t latin1_to_utf8(const unsigned char *in, size_t n, char *out) {
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = in[i];
        if (c < 0x80) out[o++] = (char)c;
        else { out[o++] = (char)(0xC0 | (c >> 6)); out[o++] = (char)(0x80 | (c & 0x3F)); }
    }
    out[o] = 0;
    return o;
}

static int utf8_len(unsigned char c) {
    return c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
}

/* Typed text as "text" events, without controls (they come as keys). Up to
   7 bytes go as one event; a longer commit (an input method's) goes a code
   point at a time. */
static void feed_utf8(hxu *ui, const char *s, size_t n) {
    char clean[64], *c = n < sizeof clean ? clean : malloc(n + 1);
    if (!c) return;
    size_t m = 0;
    for (size_t i = 0; i < n;) {
        int k = utf8_len((unsigned char)s[i]);
        if (i + (size_t)k > n) break;
        unsigned char b = (unsigned char)s[i];
        int ctl = k == 1 && (b < 0x20 || b == 0x7F);
        int c1 = k == 2 && b == 0xC2 && (unsigned char)s[i + 1] < 0xA0;   /* U+0080..U+009F */
        if (!ctl && !c1) { memcpy(c + m, s + i, (size_t)k); m += (size_t)k; }
        i += (size_t)k;
    }
    c[m] = 0;
    if (m && m <= 7) hxu_feed_text(ui, c);
    else for (size_t i = 0; i < m;) {
        char one[8];
        int k = utf8_len((unsigned char)c[i]);
        memcpy(one, c + i, (size_t)k);
        one[k] = 0;
        hxu_feed_text(ui, one);
        i += (size_t)k;
    }
    if (c != clean) free(c);
}

/* ---- the clipboard ------------------------------------------------------------------ */
static uint64_t mono_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

/* The next event of this type for our window, leaving every other event
   queued for the pump. -1 after timeout_ms with none. */
static int wait_event(xd *x, int type, XEvent *e, int timeout_ms) {
    uint64_t end = mono_ms() + (uint64_t)timeout_ms;
    for (;;) {
        if (L.XCheckTypedWindowEvent(x->dpy, x->win, type, e)) return 0;
        uint64_t now = mono_ms();
        if (now >= end) return -1;
        struct pollfd f = { L.XConnectionNumber(x->dpy), POLLIN, 0 };
        int ms = (int)(end - now);
        poll(&f, 1, ms < 50 ? ms : 50);
    }
}

static void serve(xd *x, const XSelectionRequestEvent *rq) {
    XEvent r;
    memset(&r, 0, sizeof r);
    r.xselection.type = SelectionNotify;
    r.xselection.display = x->dpy;
    r.xselection.requestor = rq->requestor;
    r.xselection.selection = rq->selection;
    r.xselection.target = rq->target;
    r.xselection.time = rq->time;
    r.xselection.property = 0;                          /* None: refused */
    Atom prop = rq->property ? rq->property : rq->target;  /* obsolete clients give no property */
    long max = L.XExtendedMaxRequestSize(x->dpy);
    if (!max) max = L.XMaxRequestSize(x->dpy);
    size_t room = max > 64 ? (size_t)(max - 64) * 4 : 0;  /* requests are counted in 4-byte words */
    if (rq->selection == x->a_clipboard && x->clip) {
        if (rq->target == x->a_targets) {
            Atom t[3] = { x->a_targets, x->a_utf8, XA_STRING };
            L.XChangeProperty(x->dpy, rq->requestor, prop, XA_ATOM, 32, PropModeReplace, (unsigned char *)t, 3);
            r.xselection.property = prop;
        } else if (rq->target == x->a_utf8 && x->nclip <= room && x->nclip <= INT_MAX) {
            L.XChangeProperty(x->dpy, rq->requestor, prop, x->a_utf8, 8, PropModeReplace, (unsigned char *)x->clip, (int)x->nclip);
            r.xselection.property = prop;
        } else if (rq->target == XA_STRING && x->nclip <= room && x->nclip <= INT_MAX) {
            unsigned char *l = malloc(x->nclip + 1);         /* Latin-1: what it can't hold becomes '?' */
            if (l) {
                size_t o = 0;
                for (size_t i = 0; i < x->nclip;) {
                    unsigned char b = (unsigned char)x->clip[i];
                    int k = utf8_len(b);
                    if (k == 1) l[o++] = b;
                    else if (k == 2 && i + 1 < x->nclip && b <= 0xC3) l[o++] = (unsigned char)(((b & 0x1F) << 6) | ((unsigned char)x->clip[i + 1] & 0x3F));
                    else l[o++] = '?';
                    i += (size_t)k;
                }
                L.XChangeProperty(x->dpy, rq->requestor, prop, XA_STRING, 8, PropModeReplace, l, (int)o);
                free(l);
                r.xselection.property = prop;
            }
        }
    }
    L.XSendEvent(x->dpy, rq->requestor, 0, 0, &r);
    L.XFlush(x->dpy);
}

static int p_clip_set(hxu *ui, const char *utf8, size_t n) {
    xd *x = XD(ui);
    char *c = malloc(n + 1);
    if (!c) return -1;
    memcpy(c, utf8, n);
    c[n] = 0;
    L.XSetSelectionOwner(x->dpy, x->a_clipboard, x->win, x->time);
    if (L.XGetSelectionOwner(x->dpy, x->a_clipboard) != x->win) { free(c); return -1; }
    if (clip_owner && clip_owner != x) { free(clip_owner->clip); clip_owner->clip = NULL; }
    free(x->clip);
    x->clip = c; x->nclip = n;
    clip_owner = x;
    return 0;
}

/* append a property's bytes (and delete it): 0 done, 1 it was INCR, 2 there's no property, -1 failed */
static int take_prop(xd *x, char **buf, size_t *n, size_t *cap, Atom *type) {
    Atom t; int fmt; unsigned long items, after; unsigned char *d = NULL;
    if (L.XGetWindowProperty(x->dpy, x->win, x->a_prop, 0, LONG_MAX / 4, 1, 0, &t, &fmt, &items, &after, &d)) {
        if (d) L.XFree(d);
        return -1;
    }
    if (!t) { if (d) L.XFree(d); return 2; }
    if (t == x->a_incr) { L.XFree(d); return 1; }
    if (type) *type = t;
    size_t k = fmt == 8 ? (size_t)items : 0;
    if (*n + k + 1 > *cap) {
        size_t c = (*n + k + 1) * 2;
        char *b = realloc(*buf, c);
        if (!b) { L.XFree(d); return -1; }
        *buf = b; *cap = c;
    }
    if (k) memcpy(*buf + *n, d, k);
    *n += k;
    (*buf)[*n] = 0;
    L.XFree(d);
    return 0;
}

/* ask the owner for target; the bytes (HXU_MALLOC'd), else NULL */
static char *convert(xd *x, Atom target, size_t *len) {
    L.XDeleteProperty(x->dpy, x->win, x->a_prop);
    L.XConvertSelection(x->dpy, x->a_clipboard, target, x->a_prop, x->win, x->time);
    XEvent e;
    do {
        if (wait_event(x, SelectionNotify, &e, 1000)) return NULL;
    } while (e.xselection.selection != x->a_clipboard);
    if (!e.xselection.property) return NULL;            /* the owner can't give it as target */
    char *buf = NULL;
    size_t n = 0, cap = 0;
    Atom type = 0;
    int r = take_prop(x, &buf, &n, &cap, &type);
    if (r == 1) {                                       /* INCR: deleting it asked for the first chunk */
        for (;;) {
            do {
                if (wait_event(x, PropertyNotify, &e, 1000)) { free(buf); return NULL; }
            } while (e.xproperty.atom != x->a_prop || e.xproperty.state != PropertyNewValue);
            size_t before = n;
            int k = take_prop(x, &buf, &n, &cap, &type);
            if (k == 2) continue;                       /* a notice from before (the INCR itself): already read */
            if (k) { free(buf); return NULL; }
            if (n == before) break;                     /* an empty chunk ends it */
        }
    } else if (r) {
        free(buf);
        return NULL;
    }
    if (!buf && !(buf = calloc(1, 1))) return NULL;
    *len = n;
    return buf;
}

static char *p_clip_get(hxu *ui, size_t *len) {
    xd *x = XD(ui);
    size_t n = 0;
    Window owner = L.XGetSelectionOwner(x->dpy, x->a_clipboard);
    if (!owner) return NULL;
    if (clip_owner && clip_owner->win == owner && clip_owner->clip) {   /* ours: no round trip */
        char *c = HXU_MALLOC(clip_owner->nclip + 1);
        if (!c) return NULL;
        memcpy(c, clip_owner->clip, clip_owner->nclip + 1);
        if (len) *len = clip_owner->nclip;
        return c;
    }
    char *raw = convert(x, x->a_utf8, &n), *out = NULL;
    if (raw) {
        if (!(out = HXU_MALLOC(n + 1))) { free(raw); return NULL; }
        memcpy(out, raw, n + 1);
    } else if ((raw = convert(x, XA_STRING, &n))) {      /* Latin-1, from older programs */
        if (!(out = HXU_MALLOC(2 * n + 1))) { free(raw); return NULL; }
        n = latin1_to_utf8((const unsigned char *)raw, n, out);
    }
    free(raw);
    if (out && len) *len = n;
    return out;
}

/* ---- cursors -------------------------------------------------------------------- */
static void p_cursor(hxu *ui, int shape) {
    xd *x = XD(ui);
    if (!x->cursors[shape]) {
        static const char *const theme[HXU_CURSOR_COUNT][2] = {
            { "default", "left_ptr" }, { "text", "xterm" }, { "pointer", "hand2" },
            { "ew-resize", "sb_h_double_arrow" }, { "ns-resize", "sb_v_double_arrow" },
            { "nwse-resize", "bottom_right_corner" }, { "nesw-resize", "bottom_left_corner" },
            { "move", "fleur" }, { "wait", "watch" }, { "crosshair", "crosshair" },
            { "not-allowed", "crossed_circle" }, { NULL, NULL } };
        /* the core cursor font's: left_ptr, xterm, hand2, sb_h/v_double_arrow, bottom_right/left_corner,
           fleur, watch, crosshair, X_cursor */
        static const unsigned font[HXU_CURSOR_COUNT] = { 68, 152, 60, 108, 116, 14, 12, 52, 150, 34, 0, 0 };
        Cursor c = 0;
        if (shape == HXU_CURSOR_NONE) {
            static const char zero[8];
            XColor black;
            memset(&black, 0, sizeof black);
            Pixmap pm = L.XCreateBitmapFromData(x->dpy, x->win, zero, 8, 8);
            c = L.XCreatePixmapCursor(x->dpy, pm, pm, &black, &black, 0, 0);
            L.XFreePixmap(x->dpy, pm);
        } else {
            for (int i = 0; i < 2 && !c && L.XcursorLibraryLoadCursor; i++)
                c = L.XcursorLibraryLoadCursor(x->dpy, theme[shape][i]);
            if (!c) c = L.XCreateFontCursor(x->dpy, font[shape]);
        }
        x->cursors[shape] = c;
    }
    L.XDefineCursor(x->dpy, x->win, x->cursors[shape]);
    L.XFlush(x->dpy);
}

static void p_pump(hxu *ui) {
    xd *x = XD(ui);
    char drain[64];
    current(x);
    while (read(x->wake[0], drain, sizeof drain) > 0) ;
    while (L.XPending(x->dpy)) {
        XEvent e;
        L.XNextEvent(x->dpy, &e);
        if (L.XFilterEvent(&e, 0)) continue;           /* the input method's: compose, dead keys */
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
        case MotionNotify:                 /* with XI2: while a button holds the pointer (a core grab) */
            move_to(ui, x, e.xmotion.x, e.xmotion.y, mods_of(e.xmotion.state));
            break;
        case GenericEvent:
            xi_event(ui, x, &e.xcookie);
            break;
        case ButtonPress:
        case ButtonRelease: {
            XButtonEvent *b = &e.xbutton;
            float bx = (float)b->x, by = (float)b->y;
            uint16_t m = mods_of(b->state);
            if (b->button >= 4 && b->button <= 7) {
                int axis = b->button <= 5;                 /* 1 vertical, 0 horizontal */
                /* the server makes these from smooth scrolling too: XI2 has already sent that */
                int dup = x->smooth_seen[axis] && (uint32_t)(b->time - x->smooth_time[axis]) < 500;   /* server time is 32-bit */
                if (e.type == ButtonPress && !dup)
                    hxu_feed_wheel(ui, bx, by, b->button == 6 ? -120 : b->button == 7 ? 120 : 0,
                                   b->button == 4 ? -120 : b->button == 5 ? 120 : 0, m);
                break;
            }
            x->time = b->time;
            if (e.type == ButtonPress) { x->last_x_root = b->x_root; x->last_y_root = b->y_root; x->last_button = (int)b->button; }
            hxu_feed_pointer(ui, e.type == ButtonPress ? HXU_EV_POINTER_DOWN : HXU_EV_POINTER_UP, bx, by, (int)b->button, m);
            break;
        }
        case KeyPress:
        case KeyRelease: {
            static unsigned last_down;
            XKeyEvent *k = &e.xkey;
            if (k->time) x->time = k->time;
            if (k->keycode) {                              /* 0: an input method's commit, text only */
                uint32_t key = key_of(L.XLookupKeysym(k, 0));
                int repeat = e.type == KeyPress && last_down == k->keycode;
                last_down = e.type == KeyPress ? k->keycode : 0;
                if (key) hxu_feed_key(ui, e.type == KeyPress ? HXU_EV_KEY_DOWN : HXU_EV_KEY_UP, key, k->keycode, mods_of(k->state), repeat);
            }
            if (e.type != KeyPress || (k->state & (4 | 8))) break;   /* Ctrl, Alt: keys, not text */
            KeySym ks;
            if (x->ic) {
                char buf[64], *p = buf;
                int st = 0;
                int n = L.Xutf8LookupString(x->ic, k, buf, (int)sizeof buf - 1, &ks, &st);
                if (st == XBufferOverflow && n > 0 && (p = malloc((size_t)n + 1)))
                    n = L.Xutf8LookupString(x->ic, k, p, n, &ks, &st);
                if ((st == XLookupChars || st == XLookupBoth) && n > 0) feed_utf8(ui, p, (size_t)n);
                if (p != buf) free(p);
            } else {
                char buf[16], utf[40];
                int n = L.XLookupString(k, buf, sizeof buf, &ks, NULL);
                if (n > 0) feed_utf8(ui, utf, latin1_to_utf8((const unsigned char *)buf, (size_t)n, utf));
            }
            break;
        }
        case FocusIn:
            if (x->ic) L.XSetICFocus(x->ic);
            break;
        case FocusOut:                     /* a release we'll never see */
            if (x->ic) L.XUnsetICFocus(x->ic);
            if (ui->buttons) { ui->buttons = 0; ui->capture = NULL; }
            break;
        case PropertyNotify:
            x->time = e.xproperty.time;
            break;
        case SelectionRequest:
            serve(x, &e.xselectionrequest);
            break;
        case SelectionClear:
            if (e.xselectionclear.selection == x->a_clipboard) {
                free(x->clip);
                x->clip = NULL;
                if (clip_owner == x) clip_owner = NULL;
            }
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
    p_lock, p_unlock, p_self, p_now, p_handle, p_gpu_types, p_gpu_bind,
    p_clip_set, p_clip_get, p_cursor,
    NULL               /* the screen: the desktop's to turn off */
};
