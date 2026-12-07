/* ============================================================
 *  hxu_dmabuf.h -- GPU pictures (hxu_gpu_picture, DMA-BUF planes) into GL
 *  textures through EGL_EXT_image_dma_buf_import, so a hardware decoder's
 *  output is drawn with nothing copied. Shared by plat_x11.c and
 *  plat_kms.c, which give it their EGL display and getproc.
 *
 *  Each plane becomes an EGLImage, the texture is pointed at it, and the
 *  EGLImage is let go at once: the texture keeps the buffer alive (it is
 *  the image's sibling) until it's pointed at another.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HXU_DMABUF_H
#define HXU_DMABUF_H

#include "hxu_internal.h"
#include <string.h>

#define HXU_EGL_EXTENSIONS                    0x3055
#define HXU_EGL_HEIGHT                        0x3056
#define HXU_EGL_WIDTH                         0x3057
#define HXU_EGL_NONE                          0x3038
#define HXU_EGL_LINUX_DMA_BUF_EXT             0x3270
#define HXU_EGL_LINUX_DRM_FOURCC_EXT          0x3271
#define HXU_EGL_DMA_BUF_PLANE0_FD_EXT         0x3272
#define HXU_EGL_DMA_BUF_PLANE0_OFFSET_EXT     0x3273
#define HXU_EGL_DMA_BUF_PLANE0_PITCH_EXT      0x3274
#define HXU_EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT 0x3443
#define HXU_EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT 0x3444
#define HXU_GL_TEXTURE_2D_                    0x0DE1

typedef struct {
    int   checked, ok, modifiers;
    void *(*create)(void *dpy, void *ctx, unsigned target, void *buffer, const int *attrs);   /* eglCreateImageKHR */
    unsigned (*destroy)(void *dpy, void *image);                                            /* eglDestroyImageKHR */
    void  (*target)(unsigned target, void *image);                                          /* glEGLImageTargetTexture2DOES */
} hxu_dmabuf;

static int hxu__has_ext(const char *list, const char *name) {
    size_t n = strlen(name);
    for (const char *p = list; p && (p = strstr(p, name)); p += n)
        if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == 0)) return 1;
    return 0;
}

/* once, with the window's EGL display: can it import DMA-BUFs? */
static void hxu_dmabuf_init(hxu_dmabuf *b, void *edpy, const char *(*query)(void *, int), void *(*getproc)(const char *)) {
    if (b->checked) return;
    b->checked = 1;
    const char *ext = query ? query(edpy, HXU_EGL_EXTENSIONS) : NULL;
    *(void **)&b->create = getproc("eglCreateImageKHR");
    *(void **)&b->destroy = getproc("eglDestroyImageKHR");
    *(void **)&b->target = getproc("glEGLImageTargetTexture2DOES");
    b->ok = ext && hxu__has_ext(ext, "EGL_EXT_image_dma_buf_import") && hxu__has_ext(ext, "EGL_KHR_image_base") &&
            b->create && b->destroy && b->target;
    b->modifiers = ext && hxu__has_ext(ext, "EGL_EXT_image_dma_buf_import_modifiers");
}

/* plane i of p, w x h texels, into the texture bound to GL_TEXTURE_2D */
static int hxu_dmabuf_bind(hxu_dmabuf *b, void *edpy, const hxu_gpu_picture *p, int i, int w, int h) {
    if (!b->ok || p->type != HXU_GPU_DMABUF || i < 0 || i >= p->nplanes || i > 1) return -1;
    int a[32], n = 0;
    a[n++] = HXU_EGL_WIDTH;                     a[n++] = w;
    a[n++] = HXU_EGL_HEIGHT;                    a[n++] = h;
    a[n++] = HXU_EGL_LINUX_DRM_FOURCC_EXT;      a[n++] = (int)p->plane[i].fourcc;
    a[n++] = HXU_EGL_DMA_BUF_PLANE0_FD_EXT;     a[n++] = p->plane[i].fd;
    a[n++] = HXU_EGL_DMA_BUF_PLANE0_OFFSET_EXT; a[n++] = (int)p->plane[i].offset;
    a[n++] = HXU_EGL_DMA_BUF_PLANE0_PITCH_EXT;  a[n++] = (int)p->plane[i].pitch;
    uint64_t mod = p->plane[i].modifier;
    if (mod != ~(uint64_t)0 && mod != 0x00ffffffffffffffULL) {   /* known (not ~0, not DRM_FORMAT_MOD_INVALID) */
        if (!b->modifiers) { if (mod) return -1; }  /* tiled, and EGL can't be told: it would read garbage */
        else {
            a[n++] = HXU_EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT; a[n++] = (int)(uint32_t)mod;
            a[n++] = HXU_EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT; a[n++] = (int)(uint32_t)(mod >> 32);
        }
    }
    a[n++] = HXU_EGL_NONE;
    void *img = b->create(edpy, NULL, HXU_EGL_LINUX_DMA_BUF_EXT, NULL, a);
    if (!img) return -1;
    b->target(HXU_GL_TEXTURE_2D_, img);
    b->destroy(edpy, img);
    return 0;
}

#endif
