/* ============================================================
 *  plat_null.c -- no window, no GPU: for tests and headless runs.
 *
 *  The window is desc.width x desc.height at desc.dpi (default 96). The
 *  renderer draws nothing; it logs what it was asked (plat_null.h), so a
 *  test can check what would have been drawn. Input comes from
 *  hxu_feed_* or a replay. POSIX threads for hxu_lock.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define _POSIX_C_SOURCE 200809L
#include "hxu_internal.h"
#include "plat_null.h"

#include <pthread.h>
#include <string.h>
#include <time.h>

typedef struct {
    pthread_mutex_t mtx;
    hxu_null_log    log;
    int             presents;
    int             target_id;      /* 0 = the screen */
    int             next_target;
    int             stack[16], depth;
} nd;

#define ND(ui) ((nd *)(ui)->pd)

static void logq(hxu *ui, int kind, const hxu_quad *q, const int *r) {
    hxu_null_log *L = &ND(ui)->log;
    if (L->n >= HXU_NULL_LOG) { L->dropped++; return; }
    hxu_null_entry *e = &L->e[L->n++];
    memset(e, 0, sizeof *e);
    e->kind = kind;
    e->target = ND(ui)->target_id;
    if (q) e->q = *q;
    if (r) { e->r[0] = r[0]; e->r[1] = r[1]; e->r[2] = r[2]; e->r[3] = r[3]; e->has_r = 1; }
}

static void g_begin(hxu *ui, int w, int h, hxu_color c) { (void)w; (void)h; (void)c; ND(ui)->log.frames++; logq(ui, HXU_NULL_BEGIN, NULL, NULL); }
static void g_end(hxu *ui) { logq(ui, HXU_NULL_END, NULL, NULL); }
static void g_quad(hxu *ui, const hxu_quad *q) { logq(ui, HXU_NULL_QUAD, q, NULL); }
static void g_scissor(hxu *ui, const int *r) { logq(ui, HXU_NULL_SCISSOR, NULL, r); }
static void g_path(hxu *ui, const hxu_path_draw *p) {
    hxu_null_log *L = &ND(ui)->log;
    if (L->path_fn) L->path_fn(p, L->path_ctx);
    hxu_quad q;
    memset(&q, 0, sizeof q);
    q.x0 = q.y0 = 1e30f; q.x1 = q.y1 = -1e30f;
    for (int k = 0; k < 2; k++) {
        const hxu_vtx *v = k ? p->edge : p->fill;
        for (int i = 0, n = k ? p->nedge : p->nfill; i < n; i++) {
            if (v[i].x < q.x0) q.x0 = v[i].x;
            if (v[i].x > q.x1) q.x1 = v[i].x;
            if (v[i].y < q.y0) q.y0 = v[i].y;
            if (v[i].y > q.y1) q.y1 = v[i].y;
        }
    }
    q.r = p->r; q.g = p->g; q.b = p->b; q.a = p->a; q.gray = p->gray; q.grad = p->grad;
    logq(ui, HXU_NULL_PATH, &q, NULL);
    if (L->n && L->e[L->n - 1].kind == HXU_NULL_PATH) {
        hxu_null_entry *e = &L->e[L->n - 1];
        e->nfill = p->nfill; e->nedge = p->nedge; e->evenodd = p->evenodd; e->once = p->once;
    }
}

static void *g_image_new(hxu *ui, int w, int h, const uint32_t *argb) {
    (void)ui; (void)argb;
    int *t = HXU_MALLOC(sizeof(int) * 3);
    if (t) { t[0] = 0; t[1] = w; t[2] = h; }
    return t;
}
static void g_image_free(hxu *ui, void *img) { (void)ui; HXU_FREE(img); }

static void *g_target_new(hxu *ui, int w, int h) {
    int *t = HXU_MALLOC(sizeof(int) * 3);
    if (t) { t[0] = ++ND(ui)->next_target; t[1] = w; t[2] = h; }
    return t;
}
static void g_target_free(hxu *ui, void *t) { (void)ui; HXU_FREE(t); }
static void g_target_begin(hxu *ui, void *t) {
    nd *d = ND(ui);
    d->stack[d->depth++ & 15] = d->target_id;
    d->target_id = ((int *)t)[0];
    logq(ui, HXU_NULL_TARGET, NULL, NULL);
}
static void g_target_end(hxu *ui) {
    nd *d = ND(ui);
    d->target_id = d->stack[--d->depth & 15];
    logq(ui, HXU_NULL_TARGET, NULL, NULL);
}
static void *g_target_image(void *t) { return t; }

static void *g_mask_new(hxu *ui, int w, int h) {
    (void)ui;
    int *m = HXU_MALLOC(sizeof(int) * 3);
    if (m) { m[0] = -1; m[1] = w; m[2] = h; }
    return m;
}
static void g_mask_update(hxu *ui, void *m, int x, int y, int w, int h, const uint8_t *a) {
    (void)m; (void)x; (void)y; (void)w; (void)h; (void)a;
    ND(ui)->log.mask_updates++;
}
static void g_mask_free(hxu *ui, void *m) { (void)ui; HXU_FREE(m); }
static void *g_yuv_new(hxu *ui, int w, int h, int cs) { (void)cs; return g_image_new(ui, w, h, NULL); }
static void g_yuv_update(hxu *ui, void *img, const uint8_t *const pl[3], const int st[3]) {
    (void)img; (void)pl; (void)st;
    ND(ui)->log.image_updates++;
}
static void g_image_update(hxu *ui, void *img, int x, int y, int w, int h, const void *rgba, int stride) {
    (void)img; (void)x; (void)y; (void)w; (void)h; (void)rgba; (void)stride;
    ND(ui)->log.image_updates++;
}
static void g_flush(hxu *ui) { (void)ui; }

static const hxu_gfx null_gfx = {
    "null", g_begin, g_end, g_quad, g_scissor, g_image_new, g_image_free,
    g_target_new, g_target_free, g_target_begin, g_target_end, g_target_image, NULL,
    g_mask_new, g_mask_update, g_mask_free, g_flush, g_image_update, g_yuv_new, g_yuv_update, NULL, g_path
};

static int p_open(hxu *ui, const hxu_desc *d) {
    nd *n = HXU_MALLOC(sizeof *n);
    if (!n) return -1;
    memset(n, 0, sizeof *n);
    pthread_mutex_init(&n->mtx, NULL);
    ui->pd = n;
    ui->dpi = d->dpi > 0 ? d->dpi : 96;
    float ppu = ui->dpi / 96.0f / (float)(1 << HXU_GRAIN);
    ui->w_px = (int)((float)d->width * ppu + 0.5f);
    ui->h_px = (int)((float)d->height * ppu + 0.5f);
    ui->gfx = &null_gfx;
    return 0;
}

static void p_close(hxu *ui) {
    if (!ui->pd) return;
    pthread_mutex_destroy(&ND(ui)->mtx);
    HXU_FREE(ui->pd);
}

static void p_pump(hxu *ui) { (void)ui; }
static void p_wait(hxu *ui, int ms) { ND(ui)->log.waits++; ND(ui)->log.wait_ms = ms; }   /* returns at once */
static void p_wake(hxu *ui) { (void)ui; }
static void p_present(hxu *ui) { ND(ui)->presents++; }
static void p_lock(hxu *ui) { pthread_mutex_lock(&ND(ui)->mtx); }
static void p_unlock(hxu *ui) { pthread_mutex_unlock(&ND(ui)->mtx); }
static uintptr_t p_self(void) { return (uintptr_t)pthread_self(); }
static uint64_t p_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

const hxu_plat hxu_platform = {
    "null", p_open, p_close, p_pump, p_wait, p_wake, p_present, NULL, NULL, NULL,
    p_lock, p_unlock, p_self, p_now, NULL, NULL, NULL,
    NULL, NULL, NULL   /* clipboard: the core's buffer; no cursor shapes */
};

hxu_null_log *hxu_null_log_of(hxu *ui) { return &ND(ui)->log; }
void hxu_null_log_clear(hxu *ui) { ND(ui)->log.n = 0; ND(ui)->log.dropped = 0; }
int hxu_null_presents(hxu *ui) { return ND(ui)->presents; }
