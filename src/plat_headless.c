/* ============================================================
 *  plat_headless.c -- GLES2 drawing with no window, no display server
 *  and no screen: for tests and CI, and for rendering on a server.
 *
 *  Mesa's surfaceless EGL platform (EGL_MESA_platform_surfaceless) with
 *  an offscreen buffer (a pbuffer) the size of hxu_desc. It draws on the
 *  GPU's render node when there is one and in software (llvmpipe) when
 *  there isn't, as on a CI machine. hxu_screenshot reads it back; GPU
 *  pictures (DMA-BUF) go in as they do on X11 and KMS, given a GPU.
 *  No input: feed it with hxu_feed_* or a replay.
 *
 *  libEGL and libGLESv2 are opened at run time.
 *
 *  Environment:
 *    HXU_DPI=144        override (default: hxu_desc.dpi, else 96)
 *    HXU_VERBOSE=1      say which renderer it got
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
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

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
#define EGL_NONE              0x3038
#define EGL_RENDERABLE_TYPE   0x3040
#define EGL_HEIGHT            0x3056
#define EGL_WIDTH             0x3057
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define EGL_OPENGL_ES_API     0x30A0
#define EGL_PBUFFER_BIT       0x0001
#define EGL_OPENGL_ES2_BIT    0x0004
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD

#define EGL_FUNCS(F) \
    F(EGLBoolean, eglInitialize, (EGLDisplay, EGLint *, EGLint *)) \
    F(EGLBoolean, eglBindAPI, (EGLenum)) \
    F(EGLBoolean, eglChooseConfig, (EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *)) \
    F(EGLSurface, eglCreatePbufferSurface, (EGLDisplay, EGLConfig, const EGLint *)) \
    F(EGLContext, eglCreateContext, (EGLDisplay, EGLConfig, EGLContext, const EGLint *)) \
    F(EGLBoolean, eglMakeCurrent, (EGLDisplay, EGLSurface, EGLSurface, EGLContext)) \
    F(EGLBoolean, eglSwapBuffers, (EGLDisplay, EGLSurface)) \
    F(EGLBoolean, eglDestroySurface, (EGLDisplay, EGLSurface)) \
    F(EGLBoolean, eglDestroyContext, (EGLDisplay, EGLContext)) \
    F(EGLBoolean, eglTerminate, (EGLDisplay)) \
    F(EGLint, eglGetError, (void)) \
    F(void *, eglGetProcAddress, (const char *)) \
    F(const char *, eglQueryString, (EGLDisplay, EGLint))

static struct {
    void *egl, *gles;
#define F(ret, name, args) ret (*name) args;
    EGL_FUNCS(F)
#undef F
    EGLDisplay (*eglGetPlatformDisplay)(EGLenum, void *, const intptr_t *);
} L;

static int load(void) {
    if (L.egl) return 0;
    void *e = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL), *s = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!e || !s) {
        fprintf(stderr, "hxui headless: can't open %s\n", !e ? "libEGL.so.1" : "libGLESv2.so.2");
        return -1;
    }
#define F(ret, name, args) if (!(*(void **)&L.name = dlsym(e, #name))) { fprintf(stderr, "hxui headless: no " #name "\n"); return -1; }
    EGL_FUNCS(F)
#undef F
    /* EGL 1.5's, else the extension's: the same call */
    if (!(*(void **)&L.eglGetPlatformDisplay = dlsym(e, "eglGetPlatformDisplay")))
        *(void **)&L.eglGetPlatformDisplay = L.eglGetProcAddress("eglGetPlatformDisplayEXT");
    L.egl = e; L.gles = s;
    return 0;
}

static void *getproc(const char *name) {
    void *p = dlsym(L.gles, name);
    return p ? p : L.eglGetProcAddress(name);
}

/* ---- the platform ------------------------------------------------------------------- */
typedef struct {
    EGLDisplay       edpy;
    EGLSurface       esurf;
    EGLContext       ectx;
    hxu_dmabuf       dmabuf;          /* GPU pictures in */
    int              wake[2];
    pthread_mutex_t  mtx;
} hd;

#define HD(ui) ((hd *)(ui)->pd)

static uint64_t now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

static int egl_up(hd *h, int w, int hgt) {
    if (!L.eglGetPlatformDisplay) { fprintf(stderr, "hxui headless: EGL has no eglGetPlatformDisplay\n"); return -1; }
    h->edpy = L.eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, NULL, NULL);
    EGLint maj, min;
    if (!h->edpy || !L.eglInitialize(h->edpy, &maj, &min)) {
        fprintf(stderr, "hxui headless: no surfaceless EGL display (0x%x): this needs Mesa\n", L.eglGetError());
        return -1;
    }
    L.eglBindAPI(EGL_OPENGL_ES_API);
    EGLConfig pick = NULL;
    EGLint n = 0;
    for (int st = 8; st >= 0 && !pick; st -= 8) {        /* a stencil for paths, if there is one */
        const EGLint want[] = { EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                                EGL_STENCIL_SIZE, st, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                                EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
        if (!L.eglChooseConfig(h->edpy, want, &pick, 1, &n) || n < 1) pick = NULL;
    }
    if (!pick) { fprintf(stderr, "hxui headless: no RGBA8 pbuffer EGL config\n"); return -1; }
    const EGLint size[] = { EGL_WIDTH, w, EGL_HEIGHT, hgt, EGL_NONE };
    h->esurf = L.eglCreatePbufferSurface(h->edpy, pick, size);
    const EGLint ctx[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    h->ectx = L.eglCreateContext(h->edpy, pick, NULL, ctx);
    if (!h->esurf || !h->ectx || !L.eglMakeCurrent(h->edpy, h->esurf, h->esurf, h->ectx)) {
        fprintf(stderr, "hxui headless: EGL surface/context failed (0x%x)\n", L.eglGetError());
        return -1;
    }
    return 0;
}

static int p_open(hxu *ui, const hxu_desc *d) {
    if (load()) return -1;
    hd *h = calloc(1, sizeof *h);
    if (!h) return -1;
    ui->pd = h;
    h->wake[0] = h->wake[1] = -1;
    pthread_mutex_init(&h->mtx, NULL);

    const char *env = getenv("HXU_DPI");
    ui->dpi = env && atof(env) > 0 ? (float)atof(env) : d->dpi > 0 ? d->dpi : 96;
    float ppu = ui->dpi / 96.0f / (float)(1 << HXU_GRAIN);
    ui->w_px = (int)((float)(d->width ? d->width : HXU_DP(640)) * ppu + 0.5f);
    ui->h_px = (int)((float)(d->height ? d->height : HXU_DP(480)) * ppu + 0.5f);

    if (egl_up(h, ui->w_px, ui->h_px)) return -1;
    if (hxu_gles2_init(ui, getproc)) return -1;
    ui->gfx = &hxu_gles2;
    if (pipe2(h->wake, O_NONBLOCK | O_CLOEXEC)) return -1;
    if (getenv("HXU_VERBOSE"))
        fprintf(stderr, "hxui headless: %s, %dx%d, %.0f dpi\n", hxu_gles2_renderer(ui), ui->w_px, ui->h_px, ui->dpi);
    return 0;
}

static void p_close(hxu *ui) {
    hd *h = HD(ui);
    if (!h) return;
    if (ui->gd) hxu_gles2_done(ui);
    if (h->edpy) {
        L.eglMakeCurrent(h->edpy, NULL, NULL, NULL);
        if (h->ectx) L.eglDestroyContext(h->edpy, h->ectx);
        if (h->esurf) L.eglDestroySurface(h->edpy, h->esurf);
        L.eglTerminate(h->edpy);
    }
    if (h->wake[0] >= 0) { close(h->wake[0]); close(h->wake[1]); }
    pthread_mutex_destroy(&h->mtx);
    free(h);
    ui->pd = NULL;
}

static void p_pump(hxu *ui) {
    char drain[64];
    while (read(HD(ui)->wake[0], drain, sizeof drain) > 0) ;
}

static void p_wait(hxu *ui, int ms) {
    struct pollfd p = { HD(ui)->wake[0], POLLIN, 0 };
    poll(&p, 1, ms);
}

static void p_wake(hxu *ui) {
    hd *h = HD(ui);
    char c = 1;
    if (h && h->wake[1] >= 0 && write(h->wake[1], &c, 1) < 0) { /* full: already awake */ }
}

/* no screen to wait for: the frame is finished, and that's all */
static void p_present(hxu *ui) { L.eglSwapBuffers(HD(ui)->edpy, HD(ui)->esurf); }

static void p_lock(hxu *ui) { pthread_mutex_lock(&HD(ui)->mtx); }
static void p_unlock(hxu *ui) { pthread_mutex_unlock(&HD(ui)->mtx); }
static uintptr_t p_self(void) { return (uintptr_t)pthread_self(); }

/* GPU pictures (hxu_dmabuf.h) */
static int p_gpu_types(hxu *ui) {
    hxu_dmabuf_init(&HD(ui)->dmabuf, HD(ui)->edpy, (const char *(*)(void *, int))L.eglQueryString, getproc);
    return HD(ui)->dmabuf.ok ? HXU_GPU_DMABUF : 0;
}
static int p_gpu_bind(hxu *ui, const hxu_gpu_picture *pic, int plane, int w, int h) {
    return p_gpu_types(ui) ? hxu_dmabuf_bind(&HD(ui)->dmabuf, HD(ui)->edpy, pic, plane, w, h) : -1;
}

const hxu_plat hxu_platform = {
    "headless", p_open, p_close, p_pump, p_wait, p_wake, p_present, NULL, NULL, NULL,
    p_lock, p_unlock, p_self, now_us, NULL, p_gpu_types, p_gpu_bind,
    NULL, NULL, NULL   /* clipboard: the core's buffer; no cursor shapes */
};
