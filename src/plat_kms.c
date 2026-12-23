/* ============================================================
 *  plat_kms.c -- full screen on Linux without X or Wayland:
 *  DRM/KMS for the display, GBM for buffers, EGL + GLES2 for drawing,
 *  evdev for keyboards, mice and touchscreens.
 *
 *  For a Raspberry Pi (vc4) or a Rockchip board (Mali, Panfrost) booting
 *  straight into one program. libdrm, libgbm, libEGL and libGLESv2 are
 *  opened at run time; their few types are declared below.
 *
 *  Run it from a text console (or a service). It needs the DRM card
 *  (the console's user normally has it) and /dev/input/event* (the
 *  'input' group, or root).
 *
 *  Environment:
 *    HXU_DRM_DEVICE=/dev/dri/card1   the card (default: the first with a screen)
 *    HXU_MODE=1280x720               a mode the screen offers (default: its preferred one)
 *    HXU_DPI=144                     override (default: hxu_desc.dpi, else the screen's mm size)
 *    HXU_KMS_NOGRAB=1                don't grab input devices from the console
 *    HXU_KMS_TIMEOUT=10              quit after this many seconds (for trying things)
 *    HXU_KMS_OFFSCREEN=1             no display, no input: render on the render node
 *                                    at hxu_desc's size (for tests: hxu_screenshot works)
 *
 *  While it runs, the keyboard is grabbed (the console under it sees no
 *  keys), so Ctrl+Alt+Backspace always quits. If the program dies, the
 *  kernel releases the grab and gives the console back.
 *
 *  US keyboard layout built in; text is what that layout types.
 *
 *  Link: -ldl -lpthread.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define _GNU_SOURCE
#include "hxu_internal.h"
#include "hxu_dmabuf.h"
#include "hxu_gl.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <linux/input.h>

/* ---- libdrm, as much as is used (xf86drmMode.h) ----------------------------------- */
/* Linux 5.0 and later: wheels in 120ths of a notch, sent beside REL_WHEEL/REL_HWHEEL */
#define HXU_REL_WHEEL_HI_RES  0x0b
#define HXU_REL_HWHEEL_HI_RES 0x0c

typedef struct {
    uint32_t clock;
    uint16_t hdisplay, hsync_start, hsync_end, htotal, hskew;
    uint16_t vdisplay, vsync_start, vsync_end, vtotal, vscan;
    uint32_t vrefresh, flags, type;
    char     name[32];
} drmModeModeInfo;
typedef struct {
    int count_fbs; uint32_t *fbs;
    int count_crtcs; uint32_t *crtcs;
    int count_connectors; uint32_t *connectors;
    int count_encoders; uint32_t *encoders;
    uint32_t min_width, max_width, min_height, max_height;
} drmModeRes;
typedef struct {
    uint32_t connector_id, encoder_id, connector_type, connector_type_id;
    int      connection;                 /* 1 connected */
    uint32_t mmWidth, mmHeight;
    int      subpixel;
    int count_modes; drmModeModeInfo *modes;
    int count_props; uint32_t *props; uint64_t *prop_values;
    int count_encoders; uint32_t *encoders;
} drmModeConnector;
typedef struct { uint32_t encoder_id, encoder_type, crtc_id, possible_crtcs, possible_clones; } drmModeEncoder;
typedef struct {
    uint32_t crtc_id, buffer_id, x, y, width, height;
    int mode_valid;
    drmModeModeInfo mode;
    int gamma_size;
} drmModeCrtc;
#define DRM_MODE_CONNECTED        1
#define DRM_MODE_TYPE_PREFERRED   (1 << 3)
#define DRM_MODE_PAGE_FLIP_EVENT  0x01
#define DRM_EVENT_FLIP_COMPLETE   0x02

#define DRM_FUNCS(F) \
    F(drmModeRes *, drmModeGetResources, (int)) \
    F(void, drmModeFreeResources, (drmModeRes *)) \
    F(drmModeConnector *, drmModeGetConnector, (int, uint32_t)) \
    F(void, drmModeFreeConnector, (drmModeConnector *)) \
    F(drmModeEncoder *, drmModeGetEncoder, (int, uint32_t)) \
    F(void, drmModeFreeEncoder, (drmModeEncoder *)) \
    F(drmModeCrtc *, drmModeGetCrtc, (int, uint32_t)) \
    F(void, drmModeFreeCrtc, (drmModeCrtc *)) \
    F(int, drmModeSetCrtc, (int, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t *, int, drmModeModeInfo *)) \
    F(int, drmModeAddFB, (int, uint32_t, uint32_t, uint8_t, uint8_t, uint32_t, uint32_t, uint32_t *)) \
    F(int, drmModeRmFB, (int, uint32_t)) \
    F(int, drmModePageFlip, (int, uint32_t, uint32_t, uint32_t, void *)) \
    F(int, drmModeSetCursor, (int, uint32_t, uint32_t, uint32_t, uint32_t)) \
    F(int, drmModeMoveCursor, (int, uint32_t, int, int))

/* ---- libgbm ----------------------------------------------------------------------- */
struct gbm_device; struct gbm_surface; struct gbm_bo;
union gbm_bo_handle { void *ptr; int32_t s32; uint32_t u32; int64_t s64; uint64_t u64; };
#define GBM_FORMAT_XRGB8888  0x34325258u   /* 'XR24' */
#define GBM_FORMAT_ARGB8888  0x34325241u   /* 'AR24' */
#define GBM_BO_USE_SCANOUT   (1u << 0)
#define GBM_BO_USE_CURSOR    (1u << 1)
#define GBM_BO_USE_RENDERING (1u << 2)
#define GBM_BO_USE_WRITE     (1u << 3)

#define GBM_FUNCS(F) \
    F(struct gbm_device *, gbm_create_device, (int)) \
    F(void, gbm_device_destroy, (struct gbm_device *)) \
    F(struct gbm_surface *, gbm_surface_create, (struct gbm_device *, uint32_t, uint32_t, uint32_t, uint32_t)) \
    F(void, gbm_surface_destroy, (struct gbm_surface *)) \
    F(struct gbm_bo *, gbm_surface_lock_front_buffer, (struct gbm_surface *)) \
    F(void, gbm_surface_release_buffer, (struct gbm_surface *, struct gbm_bo *)) \
    F(struct gbm_bo *, gbm_bo_create, (struct gbm_device *, uint32_t, uint32_t, uint32_t, uint32_t)) \
    F(void, gbm_bo_destroy, (struct gbm_bo *)) \
    F(int, gbm_bo_write, (struct gbm_bo *, const void *, size_t)) \
    F(union gbm_bo_handle, gbm_bo_get_handle, (struct gbm_bo *)) \
    F(uint32_t, gbm_bo_get_stride, (struct gbm_bo *)) \
    F(uint32_t, gbm_bo_get_width, (struct gbm_bo *)) \
    F(uint32_t, gbm_bo_get_height, (struct gbm_bo *)) \
    F(void, gbm_bo_set_user_data, (struct gbm_bo *, void *, void (*)(struct gbm_bo *, void *))) \
    F(void *, gbm_bo_get_user_data, (struct gbm_bo *))

/* ---- EGL --------------------------------------------------------------------------- */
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
#define EGL_WINDOW_BIT        0x0004
#define EGL_OPENGL_ES2_BIT    0x0004
#define EGL_PLATFORM_GBM_KHR  0x31D7

#define EGL_FUNCS(F) \
    F(EGLDisplay, eglGetDisplay, (void *)) \
    F(EGLBoolean, eglInitialize, (EGLDisplay, EGLint *, EGLint *)) \
    F(EGLBoolean, eglBindAPI, (EGLenum)) \
    F(EGLBoolean, eglChooseConfig, (EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *)) \
    F(EGLBoolean, eglGetConfigAttrib, (EGLDisplay, EGLConfig, EGLint, EGLint *)) \
    F(EGLSurface, eglCreateWindowSurface, (EGLDisplay, EGLConfig, void *, const EGLint *)) \
    F(EGLContext, eglCreateContext, (EGLDisplay, EGLConfig, EGLContext, const EGLint *)) \
    F(EGLBoolean, eglMakeCurrent, (EGLDisplay, EGLSurface, EGLSurface, EGLContext)) \
    F(EGLBoolean, eglSwapInterval, (EGLDisplay, EGLint)) \
    F(EGLBoolean, eglSwapBuffers, (EGLDisplay, EGLSurface)) \
    F(EGLBoolean, eglDestroySurface, (EGLDisplay, EGLSurface)) \
    F(EGLBoolean, eglDestroyContext, (EGLDisplay, EGLContext)) \
    F(EGLBoolean, eglTerminate, (EGLDisplay)) \
    F(EGLint, eglGetError, (void)) \
    F(void *, eglGetProcAddress, (const char *)) \
    F(const char *, eglQueryString, (EGLDisplay, EGLint))

static struct {
    void *drm, *gbm, *egl, *gles;
#define F(ret, name, args) ret (*name) args;
    DRM_FUNCS(F)
    GBM_FUNCS(F)
    EGL_FUNCS(F)
#undef F
    EGLDisplay (*eglGetPlatformDisplay)(EGLenum, void *, const intptr_t *);
} L;

static int load(void) {
    if (L.drm) return 0;
    void *d = dlopen("libdrm.so.2", RTLD_NOW | RTLD_LOCAL), *g = dlopen("libgbm.so.1", RTLD_NOW | RTLD_LOCAL);
    void *e = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL), *s = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!d || !g || !e || !s) {
        fprintf(stderr, "hxui kms: can't open %s\n", !d ? "libdrm.so.2" : !g ? "libgbm.so.1" : !e ? "libEGL.so.1" : "libGLESv2.so.2");
        return -1;
    }
#define F(ret, name, args) if (!(*(void **)&L.name = dlsym(LIB, #name))) { fprintf(stderr, "hxui kms: no " #name "\n"); return -1; }
#define LIB d
    DRM_FUNCS(F)
#undef LIB
#define LIB g
    GBM_FUNCS(F)
#undef LIB
#define LIB e
    EGL_FUNCS(F)
#undef LIB
#undef F
    *(void **)&L.eglGetPlatformDisplay = dlsym(e, "eglGetPlatformDisplay");
    L.drm = d; L.gbm = g; L.egl = e; L.gles = s;
    return 0;
}

static void *getproc(const char *name) {
    void *p = dlsym(L.gles, name);
    return p ? p : L.eglGetProcAddress(name);
}

/* ---- the platform ------------------------------------------------------------------- */
#define MAXIN 32
enum { IN_KEYS = 1, IN_REL = 2, IN_TOUCH = 4 };

typedef struct {
    int fd, kind;
    int ax0, ax1, ay0, ay1;            /* touch ranges */
    int tx, ty, touch, touch_was;      /* touch state, applied at SYN */
    int dx, dy, wheel, hwheel;         /* mouse, applied at SYN */
    int wheel_hi, hwheel_hi, hi;       /* REL_*WHEEL_HI_RES, 120 a notch; hi: some came in this report */
} indev;

typedef struct {
    int              fd, offscreen;
    uint32_t         conn, crtc;
    drmModeModeInfo  mode;
    drmModeCrtc     *saved;
    struct gbm_device  *gbm;
    struct gbm_surface *gs;
    struct gbm_bo      *front, *cursor;
    int              modeset, cursor_on;
    int              screen_off;       /* the signal is stopped (hxu_screen_power) */
    EGLDisplay       edpy;
    hxu_dmabuf       dmabuf;          /* GPU pictures in */
    EGLSurface       esurf;
    EGLContext       ectx;
    indev            in[MAXIN];
    int              nin;
    float            cx, cy;           /* the pointer, px */
    uint16_t         mods;
    int              lshift, rshift, lctrl, rctrl, lalt, ralt, lmeta, rmeta, caps;
    float            screen_dpi;       /* from the connector's mm size; 0 if it doesn't say */
    int              wake[2];
    uint64_t         deadline_us;
    pthread_mutex_t  mtx;
} kd;

#define KD(ui) ((kd *)(ui)->pd)

static uint64_t now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

/* ---- the screen ----------------------------------------------------------------------- */
static int pick_output(kd *k, const char *want_mode) {
    drmModeRes *res = L.drmModeGetResources(k->fd);
    if (!res) return -1;
    int ok = -1;
    for (int i = 0; i < res->count_connectors && ok; i++) {
        drmModeConnector *c = L.drmModeGetConnector(k->fd, res->connectors[i]);
        if (!c) continue;
        if (c->connection == DRM_MODE_CONNECTED && c->count_modes > 0) {
            int m = 0;
            for (int j = 0; j < c->count_modes; j++) if (c->modes[j].type & DRM_MODE_TYPE_PREFERRED) { m = j; break; }
            if (want_mode) {
                for (int j = 0; j < c->count_modes; j++) {
                    char wh[32];
                    snprintf(wh, sizeof wh, "%ux%u", c->modes[j].hdisplay, c->modes[j].vdisplay);
                    if (!strcmp(wh, want_mode)) { m = j; break; }
                }
            }
            /* a CRTC: the encoder's, else any it can use */
            uint32_t crtc = 0;
            drmModeEncoder *e = c->encoder_id ? L.drmModeGetEncoder(k->fd, c->encoder_id) : NULL;
            if (e && e->crtc_id) crtc = e->crtc_id;
            if (e) L.drmModeFreeEncoder(e);
            for (int j = 0; j < c->count_encoders && !crtc; j++) {
                drmModeEncoder *en = L.drmModeGetEncoder(k->fd, c->encoders[j]);
                if (!en) continue;
                for (int x = 0; x < res->count_crtcs && !crtc; x++)
                    if (en->possible_crtcs & (1u << x)) crtc = res->crtcs[x];
                L.drmModeFreeEncoder(en);
            }
            if (crtc) {
                k->conn = c->connector_id;
                k->crtc = crtc;
                k->mode = c->modes[m];
                ok = 0;
                if (c->mmWidth > 0) {
                    float dpi = (float)k->mode.hdisplay * 25.4f / (float)c->mmWidth;
                    k->screen_dpi = dpi > 50 && dpi < 400 ? dpi : 0;   /* TVs report nonsense sizes */
                }
            }
        }
        L.drmModeFreeConnector(c);
    }
    L.drmModeFreeResources(res);
    return ok;
}

static int open_card(kd *k, const char *want_mode) {
    const char *dev = getenv("HXU_DRM_DEVICE");
    if (dev && *dev) {
        k->fd = open(dev, O_RDWR | O_CLOEXEC);
        if (k->fd < 0) { fprintf(stderr, "hxui kms: %s: %s\n", dev, strerror(errno)); return -1; }
        if (k->offscreen) return 0;
        if (pick_output(k, want_mode)) { fprintf(stderr, "hxui kms: %s has no connected screen\n", dev); return -1; }
        return 0;
    }
    if (k->offscreen) {
        k->fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
        return k->fd < 0 ? -1 : 0;
    }
    for (int i = 0; i < 8; i++) {
        char path[32];
        snprintf(path, sizeof path, "/dev/dri/card%d", i);
        k->fd = open(path, O_RDWR | O_CLOEXEC);
        if (k->fd < 0) continue;
        if (!pick_output(k, want_mode)) return 0;
        close(k->fd);
    }
    k->fd = -1;
    fprintf(stderr, "hxui kms: no DRM card with a connected screen\n");
    return -1;
}

typedef struct { int fd; uint32_t fb; } fbinfo;

static void fb_gone(struct gbm_bo *bo, void *p) {
    (void)bo;
    fbinfo *f = p;
    L.drmModeRmFB(f->fd, f->fb);
    free(f);
}

static uint32_t fb_of(kd *k, struct gbm_bo *bo) {
    fbinfo *f = L.gbm_bo_get_user_data(bo);
    if (f) return f->fb;
    if (!(f = malloc(sizeof *f))) return 0;
    f->fd = k->fd;
    uint32_t w = L.gbm_bo_get_width(bo), h = L.gbm_bo_get_height(bo);
    if (L.drmModeAddFB(k->fd, w, h, 24, 32, L.gbm_bo_get_stride(bo), L.gbm_bo_get_handle(bo).u32, &f->fb)) {
        fprintf(stderr, "hxui kms: drmModeAddFB: %s\n", strerror(errno));
        free(f);
        return 0;
    }
    L.gbm_bo_set_user_data(bo, f, fb_gone);
    return f->fb;
}

/* the page flip event: read the DRM fd until it arrives (that's vsync) */
static void wait_flip(kd *k) {
    for (;;) {
        struct pollfd p = { k->fd, POLLIN, 0 };
        if (poll(&p, 1, 100) <= 0) return;           /* no event in 100 ms: don't hang */
        char buf[256];
        ssize_t n = read(k->fd, buf, sizeof buf);
        for (ssize_t at = 0; at + 8 <= n;) {
            uint32_t type, len;
            memcpy(&type, buf + at, 4);
            memcpy(&len, buf + at + 4, 4);
            if (type == DRM_EVENT_FLIP_COMPLETE) return;
            if (len < 8) break;
            at += len;
        }
    }
}

/* a small arrow for the hardware cursor plane: white, outlined, at the DPI */
static void make_cursor(hxu *ui, kd *k) {
    k->cursor = L.gbm_bo_create(k->gbm, 64, 64, GBM_FORMAT_ARGB8888, GBM_BO_USE_CURSOR | GBM_BO_USE_WRITE);
    if (!k->cursor) return;
    uint32_t *px = malloc(sizeof(uint32_t) * 64 * 64);
    if (!px) { L.gbm_bo_destroy(k->cursor); k->cursor = NULL; return; }
    float sc = ui->dpi / 96.0f;
    if (sc < 1) sc = 1;
    if (sc > 3) sc = 3;
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            float fx = (float)x / sc, fy = (float)y / sc;
            int in = fy < 17 && fx <= fy * 0.62f + 0.5f && !(fy > 12 && fx > 7 - (fy - 12) * 0.6f);
            int edge = !in && (fy < 18.2f && fx <= fy * 0.62f + 1.6f && !(fy > 13.2f && fx > 8.2f - (fy - 12) * 0.6f));
            px[y * 64 + x] = in ? 0xFFFFFFFFu : edge ? 0xFF000000u : 0;
        }
    L.gbm_bo_write(k->cursor, px, sizeof(uint32_t) * 64 * 64);
    free(px);
}

static void cursor_show(kd *k) {
    if (!k->cursor || k->cursor_on) return;
    if (!L.drmModeSetCursor(k->fd, k->crtc, L.gbm_bo_get_handle(k->cursor).u32, 64, 64)) {
        k->cursor_on = 1;
        L.drmModeMoveCursor(k->fd, k->crtc, (int)k->cx, (int)k->cy);
    }
}

/* ---- input ------------------------------------------------------------------------------ */
#define BITS_LONG (sizeof(long) * 8)
#define TEST(bits, n) (((bits)[(n) / BITS_LONG] >> ((n) % BITS_LONG)) & 1)

static void open_inputs(kd *k) {
    int grab = !getenv("HXU_KMS_NOGRAB");
    int denied = 0;
    for (int i = 0; i < 64 && k->nin < MAXIN; i++) {
        char path[32];
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) { if (errno == EACCES) denied++; continue; }
        unsigned long ev[1] = { 0 }, key[KEY_MAX / BITS_LONG + 1], rel[1] = { 0 }, abs[ABS_MAX / BITS_LONG + 1];
        memset(key, 0, sizeof key); memset(abs, 0, sizeof abs);
        ioctl(fd, EVIOCGBIT(0, sizeof ev), ev);
        ioctl(fd, EVIOCGBIT(EV_KEY, sizeof key), key);
        ioctl(fd, EVIOCGBIT(EV_REL, sizeof rel), rel);
        ioctl(fd, EVIOCGBIT(EV_ABS, sizeof abs), abs);
        indev d;
        memset(&d, 0, sizeof d);
        d.fd = fd;
        /* a keyboard, or the other half of a remote's dongle: its media and menu keys come as a
         * device of their own with no letters on it */
        if (TEST(ev, EV_KEY) && ((TEST(key, KEY_A) && TEST(key, KEY_Z)) || TEST(key, KEY_ENTER) || TEST(key, KEY_OK) ||
                                 TEST(key, KEY_SELECT) || TEST(key, KEY_BACK) || TEST(key, KEY_HOMEPAGE) || TEST(key, KEY_MENU) ||
                                 TEST(key, KEY_PLAYPAUSE) || TEST(key, KEY_VOLUMEUP)))
            d.kind |= IN_KEYS;
        if (TEST(ev, EV_REL) && TEST(rel, REL_X) && TEST(rel, REL_Y)) d.kind |= IN_REL;
        unsigned long prop[1] = { 0 };
        ioctl(fd, EVIOCGPROP(sizeof prop), prop);
        /* a touchscreen: absolute and direct (a touchpad is absolute but not direct: not this) */
        if (TEST(ev, EV_ABS) && TEST(key, BTN_TOUCH) && TEST(prop, INPUT_PROP_DIRECT) &&
            (TEST(abs, ABS_X) || TEST(abs, ABS_MT_POSITION_X))) {
            struct input_absinfo ax, ay;
            int mt = !TEST(abs, ABS_X);
            if (!ioctl(fd, EVIOCGABS(mt ? ABS_MT_POSITION_X : ABS_X), &ax) &&
                !ioctl(fd, EVIOCGABS(mt ? ABS_MT_POSITION_Y : ABS_Y), &ay) && ax.maximum > ax.minimum && ay.maximum > ay.minimum) {
                d.kind |= IN_TOUCH;
                d.ax0 = ax.minimum; d.ax1 = ax.maximum; d.ay0 = ay.minimum; d.ay1 = ay.maximum;
            }
        }
        if (!d.kind) { close(fd); continue; }
        if (grab) ioctl(fd, EVIOCGRAB, 1);
        k->in[k->nin++] = d;
    }
    if (!k->nin)
        fprintf(stderr, denied ? "hxui kms: /dev/input not readable: no input (join the 'input' group, or run as root)\n"
                               : "hxui kms: no keyboard, mouse or touchscreen found\n");
}

/* US layout: unshifted, shifted */
static const char US[][2] = {
    [KEY_1] = { '1', '!' }, [KEY_2] = { '2', '@' }, [KEY_3] = { '3', '#' }, [KEY_4] = { '4', '$' }, [KEY_5] = { '5', '%' },
    [KEY_6] = { '6', '^' }, [KEY_7] = { '7', '&' }, [KEY_8] = { '8', '*' }, [KEY_9] = { '9', '(' }, [KEY_0] = { '0', ')' },
    [KEY_MINUS] = { '-', '_' }, [KEY_EQUAL] = { '=', '+' }, [KEY_LEFTBRACE] = { '[', '{' }, [KEY_RIGHTBRACE] = { ']', '}' },
    [KEY_SEMICOLON] = { ';', ':' }, [KEY_APOSTROPHE] = { '\'', '"' }, [KEY_GRAVE] = { '`', '~' },
    [KEY_BACKSLASH] = { '\\', '|' }, [KEY_COMMA] = { ',', '<' }, [KEY_DOT] = { '.', '>' }, [KEY_SLASH] = { '/', '?' },
    [KEY_SPACE] = { ' ', ' ' },
    [KEY_Q] = { 'q', 'Q' }, [KEY_W] = { 'w', 'W' }, [KEY_E] = { 'e', 'E' }, [KEY_R] = { 'r', 'R' }, [KEY_T] = { 't', 'T' },
    [KEY_Y] = { 'y', 'Y' }, [KEY_U] = { 'u', 'U' }, [KEY_I] = { 'i', 'I' }, [KEY_O] = { 'o', 'O' }, [KEY_P] = { 'p', 'P' },
    [KEY_A] = { 'a', 'A' }, [KEY_S] = { 's', 'S' }, [KEY_D] = { 'd', 'D' }, [KEY_F] = { 'f', 'F' }, [KEY_G] = { 'g', 'G' },
    [KEY_H] = { 'h', 'H' }, [KEY_J] = { 'j', 'J' }, [KEY_K] = { 'k', 'K' }, [KEY_L] = { 'l', 'L' },
    [KEY_Z] = { 'z', 'Z' }, [KEY_X] = { 'x', 'X' }, [KEY_C] = { 'c', 'C' }, [KEY_V] = { 'v', 'V' }, [KEY_B] = { 'b', 'B' },
    [KEY_N] = { 'n', 'N' }, [KEY_M] = { 'm', 'M' },
    [KEY_KPASTERISK] = { '*', '*' }, [KEY_KPMINUS] = { '-', '-' }, [KEY_KPPLUS] = { '+', '+' }, [KEY_KPDOT] = { '.', '.' },
    [KEY_KPSLASH] = { '/', '/' }, [KEY_KP0] = { '0', '0' }, [KEY_KP1] = { '1', '1' }, [KEY_KP2] = { '2', '2' },
    [KEY_KP3] = { '3', '3' }, [KEY_KP4] = { '4', '4' }, [KEY_KP5] = { '5', '5' }, [KEY_KP6] = { '6', '6' },
    [KEY_KP7] = { '7', '7' }, [KEY_KP8] = { '8', '8' }, [KEY_KP9] = { '9', '9' },
};

static uint32_t key_of(int code) {
    switch (code) {
    case KEY_ESC: return HXU_KEY_ESCAPE;
    case KEY_BACKSPACE: return HXU_KEY_BACKSPACE;
    case KEY_TAB: return HXU_KEY_TAB;
    case KEY_ENTER: case KEY_KPENTER: return HXU_KEY_ENTER;
    case KEY_DELETE: return HXU_KEY_DELETE;
    case KEY_LEFT: return HXU_KEY_LEFT;
    case KEY_RIGHT: return HXU_KEY_RIGHT;
    case KEY_UP: return HXU_KEY_UP;
    case KEY_DOWN: return HXU_KEY_DOWN;
    case KEY_HOME: return HXU_KEY_HOME;
    case KEY_END: return HXU_KEY_END;
    case KEY_PAGEUP: return HXU_KEY_PAGE_UP;
    case KEY_PAGEDOWN: return HXU_KEY_PAGE_DOWN;
    case KEY_INSERT: return HXU_KEY_INSERT;
    case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: return HXU_KEY_SHIFT;
    case KEY_LEFTCTRL: case KEY_RIGHTCTRL: return HXU_KEY_CTRL;
    case KEY_LEFTALT: case KEY_RIGHTALT: return HXU_KEY_ALT;
    case KEY_LEFTMETA: case KEY_RIGHTMETA: return HXU_KEY_SUPER;
    case KEY_OK: case KEY_SELECT: return HXU_KEY_ENTER;  /* a remote's middle button */
    case KEY_BACK: case KEY_EXIT: return HXU_KEY_BACK;
    case KEY_MENU: case KEY_COMPOSE: case KEY_CONTEXT_MENU: return HXU_KEY_MENU;
    case KEY_HOMEPAGE: return HXU_KEY_HOMEPAGE;
    case KEY_INFO: return HXU_KEY_INFO;
    case KEY_POWER: case KEY_SLEEP: return HXU_KEY_POWER;
    case KEY_PLAYPAUSE: return HXU_KEY_PLAY_PAUSE;
    case KEY_PLAY: case KEY_PLAYCD: return HXU_KEY_PLAY;
    case KEY_PAUSECD: return HXU_KEY_PAUSE;
    case KEY_STOP: case KEY_STOPCD: return HXU_KEY_STOP;
    case KEY_NEXTSONG: return HXU_KEY_NEXT;
    case KEY_PREVIOUSSONG: return HXU_KEY_PREVIOUS;
    case KEY_REWIND: return HXU_KEY_REWIND;
    case KEY_FASTFORWARD: return HXU_KEY_FORWARD;
    case KEY_VOLUMEUP: return HXU_KEY_VOLUME_UP;
    case KEY_VOLUMEDOWN: return HXU_KEY_VOLUME_DOWN;
    case KEY_MUTE: return HXU_KEY_MUTE;
    }
    if (code >= KEY_F1 && code <= KEY_F10) return HXU_KEY_F1 + (uint32_t)(code - KEY_F1);
    if (code == KEY_F11) return HXU_KEY_F1 + 10;
    if (code == KEY_F12) return HXU_KEY_F1 + 11;
    if (code > 0 && (size_t)code < sizeof US / sizeof US[0] && US[code][0]) return (uint32_t)(unsigned char)US[code][0];
    return HXU_KEY_OTHER;
}

static void update_mods(kd *k, int code, int down) {
    switch (code) {
    case KEY_LEFTSHIFT: k->lshift = down; break;
    case KEY_RIGHTSHIFT: k->rshift = down; break;
    case KEY_LEFTCTRL: k->lctrl = down; break;
    case KEY_RIGHTCTRL: k->rctrl = down; break;
    case KEY_LEFTALT: k->lalt = down; break;
    case KEY_RIGHTALT: k->ralt = down; break;
    case KEY_LEFTMETA: k->lmeta = down; break;
    case KEY_RIGHTMETA: k->rmeta = down; break;
    case KEY_CAPSLOCK: if (down == 1) k->caps ^= 1; break;
    }
    k->mods = (uint16_t)(((k->lshift || k->rshift) ? HXU_MOD_SHIFT : 0) | ((k->lctrl || k->rctrl) ? HXU_MOD_CTRL : 0) |
                         ((k->lalt || k->ralt) ? HXU_MOD_ALT : 0) | ((k->lmeta || k->rmeta) ? HXU_MOD_SUPER : 0) |
                         (k->caps ? HXU_MOD_CAPS : 0));
}

static void on_key(hxu *ui, kd *k, int code, int value) {
    if (code >= BTN_MISC && code < KEY_OK) {             /* mouse buttons */
        int b = code == BTN_LEFT ? 1 : code == BTN_MIDDLE ? 2 : code == BTN_RIGHT ? 3 : 0;
        if (b && value != 2) hxu_feed_pointer(ui, value ? HXU_EV_POINTER_DOWN : HXU_EV_POINTER_UP, k->cx, k->cy, b, k->mods);
        return;
    }
    update_mods(k, code, value);
    if (value && code == KEY_BACKSPACE && (k->mods & HXU_MOD_CTRL) && (k->mods & HXU_MOD_ALT)) {
        fprintf(stderr, "hxui kms: Ctrl+Alt+Backspace: quitting\n");
        hxu_quit(ui, 130);
        return;
    }
    uint32_t key = key_of(code);
    if (key) hxu_feed_key(ui, value ? HXU_EV_KEY_DOWN : HXU_EV_KEY_UP, key, (uint32_t)code, k->mods, value == 2);
    if (value && !(k->mods & (HXU_MOD_CTRL | HXU_MOD_ALT | HXU_MOD_SUPER)) && code > 0 &&
        (size_t)code < sizeof US / sizeof US[0] && US[code][0]) {
        int shift = (k->mods & HXU_MOD_SHIFT) != 0;
        char c = US[code][shift];
        if (k->caps && c >= 'a' && c <= 'z') c = (char)(c - 32);
        else if (k->caps && c >= 'A' && c <= 'Z') c = (char)(c + 32);
        char t[2] = { c, 0 };
        hxu_feed_text(ui, t);
    }
}

static void move_pointer(hxu *ui, kd *k, float x, float y) {
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > (float)(ui->w_px - 1)) x = (float)(ui->w_px - 1);
    if (y > (float)(ui->h_px - 1)) y = (float)(ui->h_px - 1);
    if (x == k->cx && y == k->cy) return;
    k->cx = x; k->cy = y;
    if (k->cursor_on) L.drmModeMoveCursor(k->fd, k->crtc, (int)x, (int)y);   /* no redraw for a pointer move */
    hxu_feed_pointer(ui, HXU_EV_POINTER_MOVE, x, y, 0, k->mods);
}

static void read_device(hxu *ui, kd *k, indev *d) {
    struct input_event ev[32];
    ssize_t n;
    while ((n = read(d->fd, ev, sizeof ev)) > 0) {
        for (ssize_t i = 0; i < n / (ssize_t)sizeof ev[0]; i++) {
            struct input_event *e = &ev[i];
            switch (e->type) {
            case EV_KEY:
                if (e->code == BTN_TOUCH && (d->kind & IN_TOUCH)) d->touch = e->value != 0;
                else on_key(ui, k, e->code, e->value);
                break;
            case EV_REL:
                if (e->code == REL_X) d->dx += e->value;
                else if (e->code == REL_Y) d->dy += e->value;
                else if (e->code == REL_WHEEL) d->wheel += e->value;
                else if (e->code == REL_HWHEEL) d->hwheel += e->value;
                else if (e->code == HXU_REL_WHEEL_HI_RES) { d->wheel_hi += e->value; d->hi = 1; }
                else if (e->code == HXU_REL_HWHEEL_HI_RES) { d->hwheel_hi += e->value; d->hi = 1; }
                break;
            case EV_ABS:
                if (e->code == ABS_X || e->code == ABS_MT_POSITION_X) d->tx = e->value;
                else if (e->code == ABS_Y || e->code == ABS_MT_POSITION_Y) d->ty = e->value;
                break;
            case EV_SYN:
                if (e->code != SYN_REPORT) break;
                if (d->dx || d->dy) { move_pointer(ui, k, k->cx + (float)d->dx, k->cy + (float)d->dy); d->dx = d->dy = 0; }
                if (d->hi) { d->wheel = d->wheel_hi; d->hwheel = d->hwheel_hi; }   /* finer, and the same scroll */
                else { d->wheel *= 120; d->hwheel *= 120; }
                if (d->wheel || d->hwheel)
                    hxu_feed_wheel(ui, k->cx, k->cy, d->hwheel, -d->wheel, k->mods);   /* evdev's + is up */
                d->wheel = d->hwheel = d->wheel_hi = d->hwheel_hi = d->hi = 0;
                if (d->kind & IN_TOUCH) {
                    float x = (float)(d->tx - d->ax0) * (float)ui->w_px / (float)(d->ax1 - d->ax0 + 1);
                    float y = (float)(d->ty - d->ay0) * (float)ui->h_px / (float)(d->ay1 - d->ay0 + 1);
                    if (d->touch || d->touch_was) move_pointer(ui, k, x, y);
                    if (d->touch && !d->touch_was) hxu_feed_pointer(ui, HXU_EV_POINTER_DOWN, k->cx, k->cy, 1, k->mods);
                    if (!d->touch && d->touch_was) hxu_feed_pointer(ui, HXU_EV_POINTER_UP, k->cx, k->cy, 1, k->mods);
                    d->touch_was = d->touch;
                }
                break;
            }
        }
    }
}

/* ---- the platform calls --------------------------------------------------------------------- */
static int egl_up(kd *k) {
    k->edpy = L.eglGetPlatformDisplay ? L.eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, k->gbm, NULL) : NULL;
    if (!k->edpy) k->edpy = L.eglGetDisplay(k->gbm);
    EGLint maj, min;
    if (!k->edpy || !L.eglInitialize(k->edpy, &maj, &min)) { fprintf(stderr, "hxui kms: no EGL display\n"); return -1; }
    L.eglBindAPI(EGL_OPENGL_ES_API);
    EGLConfig cfgs[64], pick = NULL;
    EGLint n = 0;
    for (int st = 8; st >= 0 && !pick; st -= 8) {        /* a stencil for paths, if there is one */
        const EGLint want[] = { EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_STENCIL_SIZE, st,
                                EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
        if (!L.eglChooseConfig(k->edpy, want, cfgs, 64, &n)) n = 0;
        for (EGLint i = 0; i < n && !pick; i++) {      /* the one whose format is the GBM surface's */
            EGLint v = 0;
            if (L.eglGetConfigAttrib(k->edpy, cfgs[i], EGL_NATIVE_VISUAL_ID, &v) && (uint32_t)v == GBM_FORMAT_XRGB8888) pick = cfgs[i];
        }
    }
    if (!pick) { fprintf(stderr, "hxui kms: no XRGB8888 EGL config\n"); return -1; }
    k->esurf = L.eglCreateWindowSurface(k->edpy, pick, k->gs, NULL);
    const EGLint ctx[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    k->ectx = L.eglCreateContext(k->edpy, pick, NULL, ctx);
    if (!k->esurf || !k->ectx || !L.eglMakeCurrent(k->edpy, k->esurf, k->esurf, k->ectx)) {
        fprintf(stderr, "hxui kms: EGL surface/context failed (0x%x)\n", L.eglGetError());
        return -1;
    }
    L.eglSwapInterval(k->edpy, 1);
    return 0;
}

/* Only the DRM master may set modes. Opening a card no one owns makes us master;
   if a desktop owns it, say where to run instead of carrying on blind. */
#define HXU_DRM_SET_MASTER _IO('d', 0x1e)
static int take_screen(kd *k) {
    if (!ioctl(k->fd, HXU_DRM_SET_MASTER, 0)) return 0;
    int err = errno;
    char active[32] = "", mine[64] = "";
    FILE *f = fopen("/sys/class/tty/tty0/active", "r");
    if (f) { if (fscanf(f, "%31s", active) != 1) active[0] = 0; fclose(f); }
    for (int fd = 0; fd < 3 && !mine[0]; fd++)
        if (isatty(fd) && ttyname_r(fd, mine, sizeof mine)) mine[0] = 0;
    const char *me = strncmp(mine, "/dev/", 5) ? mine : mine + 5;
    fprintf(stderr, "hxui kms: can't take the screen (%s): another program owns it", strerror(err));
    if (active[0]) fprintf(stderr, ", probably the desktop on %s", active);
    fprintf(stderr, ".\n");
    if (!strncmp(me, "pts/", 4) || !me[0])
        fprintf(stderr, "hxui kms: this isn't a text console (%s). Press Ctrl+Alt+F3, "
                        "log in there and run it again.\n", me[0] ? "a terminal window" : "no terminal at all");
    else if (active[0] && strcmp(me, active))
        fprintf(stderr, "hxui kms: you're on %s but %s is on screen.\n", me, active);
    return -1;
}

static int p_open(hxu *ui, const hxu_desc *d) {
    if (load()) return -1;
    kd *k = calloc(1, sizeof *k);
    if (!k) return -1;
    ui->pd = k;
    k->fd = -1;
    k->wake[0] = k->wake[1] = -1;
    pthread_mutex_init(&k->mtx, NULL);
    k->offscreen = getenv("HXU_KMS_OFFSCREEN") != NULL;
    if (open_card(k, getenv("HXU_MODE"))) return -1;
    if (!k->offscreen && take_screen(k)) return -1;

    const char *env = getenv("HXU_DPI");
    ui->dpi = env && atof(env) > 0 ? (float)atof(env) : d->dpi > 0 ? d->dpi : k->screen_dpi > 0 ? k->screen_dpi : 96;
    if (k->offscreen) {
        float ppu = ui->dpi / 96.0f / (float)(1 << HXU_GRAIN);
        ui->w_px = (int)((float)(d->width ? d->width : HXU_DP(640)) * ppu + 0.5f);
        ui->h_px = (int)((float)(d->height ? d->height : HXU_DP(480)) * ppu + 0.5f);
    } else {
        ui->w_px = k->mode.hdisplay;               /* the whole screen, whatever the desc asked */
        ui->h_px = k->mode.vdisplay;
        k->saved = L.drmModeGetCrtc(k->fd, k->crtc);
    }

    if (!(k->gbm = L.gbm_create_device(k->fd))) { fprintf(stderr, "hxui kms: gbm_create_device failed\n"); return -1; }
    k->gs = L.gbm_surface_create(k->gbm, (uint32_t)ui->w_px, (uint32_t)ui->h_px, GBM_FORMAT_XRGB8888,
                                 k->offscreen ? GBM_BO_USE_RENDERING : GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
    if (!k->gs) { fprintf(stderr, "hxui kms: gbm_surface_create failed\n"); return -1; }
    if (egl_up(k)) return -1;
    if (hxu_gles2_init(ui, getproc)) return -1;
    ui->gfx = &hxu_gles2;

    if (pipe2(k->wake, O_NONBLOCK | O_CLOEXEC)) return -1;
    if (!k->offscreen) {
        open_inputs(k);
        k->cx = (float)ui->w_px / 2; k->cy = (float)ui->h_px / 2;
        for (int i = 0; i < k->nin; i++) if (k->in[i].kind & IN_REL) { make_cursor(ui, k); break; }
    }
    const char *t = getenv("HXU_KMS_TIMEOUT");
    if (t && atof(t) > 0) k->deadline_us = now_us() + (uint64_t)(atof(t) * 1e6);
    {   /* Mesa falls back to software when it can't use the GPU: say so, it's ~50x slower */
        const char *r = hxu_gles2_renderer(ui);
        if (strstr(r, "llvmpipe") || strstr(r, "softpipe") || strstr(r, "swrast"))
            fprintf(stderr, "hxui kms: WARNING: software rendering (%s). On a console the GPU needs this "
                            "program to own the screen; is another one (X, Wayland) active on it?\n", r);
    }
    if (getenv("HXU_VERBOSE"))
        fprintf(stderr, "hxui kms: %s, %dx%d%s, %.0f dpi, %d input device(s)\n", hxu_gles2_renderer(ui), ui->w_px, ui->h_px,
                k->offscreen ? " offscreen" : "", ui->dpi, k->nin);
    return 0;
}

static void p_close(hxu *ui) {
    kd *k = KD(ui);
    if (!k) return;
    if (ui->gd) hxu_gles2_done(ui);
    if (k->cursor_on) L.drmModeSetCursor(k->fd, k->crtc, 0, 0, 0);
    if (k->saved) {                                   /* give the console its screen back */
        drmModeCrtc *s = k->saved;
        L.drmModeSetCrtc(k->fd, s->crtc_id, s->buffer_id, s->x, s->y, &k->conn, 1, s->mode_valid ? &s->mode : NULL);
        L.drmModeFreeCrtc(s);
    }
    if (k->edpy) {
        L.eglMakeCurrent(k->edpy, NULL, NULL, NULL);
        if (k->ectx) L.eglDestroyContext(k->edpy, k->ectx);
        if (k->esurf) L.eglDestroySurface(k->edpy, k->esurf);
        L.eglTerminate(k->edpy);
    }
    if (k->front) L.gbm_surface_release_buffer(k->gs, k->front);
    if (k->cursor) L.gbm_bo_destroy(k->cursor);
    if (k->gs) L.gbm_surface_destroy(k->gs);
    if (k->gbm) L.gbm_device_destroy(k->gbm);
    for (int i = 0; i < k->nin; i++) close(k->in[i].fd);    /* closing ends the grab */
    if (k->fd >= 0) close(k->fd);
    if (k->wake[0] >= 0) { close(k->wake[0]); close(k->wake[1]); }
    pthread_mutex_destroy(&k->mtx);
    free(k);
    ui->pd = NULL;
}

static void p_pump(hxu *ui) {
    kd *k = KD(ui);
    char drain[64];
    while (read(k->wake[0], drain, sizeof drain) > 0) ;
    for (int i = 0; i < k->nin; i++) read_device(ui, k, &k->in[i]);
    if (k->deadline_us && now_us() > k->deadline_us) {
        k->deadline_us = 0;
        fprintf(stderr, "hxui kms: HXU_KMS_TIMEOUT reached: quitting\n");
        hxu_quit(ui, 0);
    }
}

static void p_wait(hxu *ui, int ms) {
    kd *k = KD(ui);
    struct pollfd p[MAXIN + 1];
    int n = 0;
    p[n++] = (struct pollfd){ k->wake[0], POLLIN, 0 };
    for (int i = 0; i < k->nin; i++) p[n++] = (struct pollfd){ k->in[i].fd, POLLIN, 0 };
    if (k->deadline_us) {
        uint64_t t = now_us();
        int left = t >= k->deadline_us ? 0 : (int)((k->deadline_us - t) / 1000) + 1;
        if (ms < 0 || left < ms) ms = left;
    }
    poll(p, (nfds_t)n, ms);
}

static void p_wake(hxu *ui) {
    kd *k = KD(ui);
    char c = 1;
    if (k && k->wake[1] >= 0 && write(k->wake[1], &c, 1) < 0) { /* full: already awake */ }
}

static void p_present(hxu *ui) {
    kd *k = KD(ui);
    L.eglSwapBuffers(k->edpy, k->esurf);
    struct gbm_bo *bo = L.gbm_surface_lock_front_buffer(k->gs);
    if (!bo) return;
    if (k->offscreen || k->screen_off) { L.gbm_surface_release_buffer(k->gs, bo); return; }
    uint32_t fb = fb_of(k, bo);
    if (!fb) { L.gbm_surface_release_buffer(k->gs, bo); return; }
    if (!k->modeset) {
        if (L.drmModeSetCrtc(k->fd, k->crtc, fb, 0, 0, &k->conn, 1, &k->mode))
            fprintf(stderr, "hxui kms: drmModeSetCrtc: %s (another program has the screen?)\n", strerror(errno));
        k->modeset = 1;
        cursor_show(k);
    } else if (!L.drmModePageFlip(k->fd, k->crtc, fb, DRM_MODE_PAGE_FLIP_EVENT, k)) {
        wait_flip(k);                                 /* vsync */
    }
    if (k->front) L.gbm_surface_release_buffer(k->gs, k->front);
    k->front = bo;
}

/* The screen off: the CRTC is given no picture, which stops the connector's signal. On again:
   the next present sets the mode afresh, as the first one did. */
static int p_screen(hxu *ui, int on) {
    kd *k = KD(ui);
    if (!k || k->offscreen) return -1;
    if (!on && !k->screen_off) {
        if (k->modeset && L.drmModeSetCrtc(k->fd, k->crtc, 0, 0, 0, NULL, 0, NULL)) {
            fprintf(stderr, "hxui kms: turning the screen off: %s\n", strerror(errno));
            return -1;
        }
        k->screen_off = 1;
    } else if (on && k->screen_off) {
        k->screen_off = 0;
        k->modeset = 0;
    }
    return 0;
}

static void p_lock(hxu *ui) { pthread_mutex_lock(&KD(ui)->mtx); }
static void p_unlock(hxu *ui) { pthread_mutex_unlock(&KD(ui)->mtx); }
static uintptr_t p_self(void) { return (uintptr_t)pthread_self(); }

/* GPU pictures (hxu_dmabuf.h) */
static int p_gpu_types(hxu *ui) {
    hxu_dmabuf_init(&KD(ui)->dmabuf, KD(ui)->edpy, (const char *(*)(void *, int))L.eglQueryString, getproc);
    return KD(ui)->dmabuf.ok ? HXU_GPU_DMABUF : 0;
}
static int p_gpu_bind(hxu *ui, const hxu_gpu_picture *pic, int plane, int w, int h) {
    return p_gpu_types(ui) ? hxu_dmabuf_bind(&KD(ui)->dmabuf, KD(ui)->edpy, pic, plane, w, h) : -1;
}

const hxu_plat hxu_platform = {
    "kms", p_open, p_close, p_pump, p_wait, p_wake, p_present, NULL, NULL, NULL,
    p_lock, p_unlock, p_self, now_us, NULL, p_gpu_types, p_gpu_bind,
    NULL, NULL, NULL,  /* clipboard: the core's buffer; no cursor shapes */
    p_screen
};
