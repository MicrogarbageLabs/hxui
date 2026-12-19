/* ============================================================
 *  hxu_record.c -- the input recorder and replayer.
 *
 *  Input is recorded where it enters (hxu_feed_*), against the surface it
 *  went to: its path and the position as a fraction of its size. A replay
 *  resolves each path in the tree as it is then, so it lands on the same
 *  surface at any window size, layout or DPI. Times are frames from the
 *  start. No libc beyond memcpy.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxu_internal.h"

#include <string.h>

enum { OP_DOWN, OP_UP, OP_DRAG, OP_WHEEL, OP_KEYDOWN, OP_KEYUP, OP_TEXT, OP_GLIDE };

typedef struct {
    uint32_t    frame;
    uint8_t     kind;
    const char *path;            /* into the script copy */
    float       u, v, u1, v1, cu, cv;
    int         has_ctrl;
    int         button, frames;
    int32_t     dx, dy;
    uint32_t    key, sc;
    uint16_t    mods;
    uint8_t     repeat;
    char        text[8];
} op_t;

struct hxu_rec {
    /* recording */
    hxu_write_fn write;
    void        *ctx;
    int          recording;
    uint32_t     rstart;
    /* replaying */
    char        *script;
    op_t        *ops;
    int          nops, next, replaying, missed;
    uint32_t     pstart;
    /* a glide under way */
    op_t         g;
    int          gliding, gstep;
};

static hxu_rec *rec_of(hxu *ui) {
    if (!ui->rec) {
        ui->rec = HXU_MALLOC(sizeof(hxu_rec));
        if (ui->rec) memset(ui->rec, 0, sizeof(hxu_rec));
    }
    return ui->rec;
}

/* ---- writing --------------------------------------------------------------- */

typedef struct { char b[512]; size_t n; } line_t;

static void ws(line_t *l, const char *s) { while (*s && l->n + 1 < sizeof l->b) l->b[l->n++] = *s++; }

static void wu(line_t *l, uint32_t v) {
    char t[12]; int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n && l->n + 1 < sizeof l->b) l->b[l->n++] = t[--n];
}

static void wi(line_t *l, int32_t v) {
    if (v < 0) { ws(l, "-"); wu(l, (uint32_t)(-(int64_t)v)); } else wu(l, (uint32_t)v);
}

static void wf(line_t *l, float f) {      /* four places, trailing zeros dropped */
    int32_t q = (int32_t)(f * 10000.0f + (f < 0 ? -0.5f : 0.5f));
    if (q < 0) { ws(l, "-"); q = -q; }
    wu(l, (uint32_t)(q / 10000));
    int32_t fr = q % 10000;
    if (!fr) return;
    char d[5] = { (char)('0' + fr / 1000), (char)('0' + fr / 100 % 10), (char)('0' + fr / 10 % 10), (char)('0' + fr % 10), 0 };
    for (int i = 3; i > 0 && d[i] == '0'; i--) d[i] = 0;
    ws(l, "."); ws(l, d);
}

static void sp(line_t *l) { ws(l, " "); }

static void emit(hxu_rec *r, line_t *l) {
    l->b[l->n] = 0;
    r->write(r->ctx, l->b);
}

static int start_line(hxu *ui, line_t *l) {
    hxu_rec *r = ui->rec;
    if (!r || !r->recording) return 0;
    l->n = 0;
    wu(l, ui->frame - r->rstart);
    sp(l);
    return 1;
}

static void where(hxu *ui, line_t *l, hxu_surface *t, float px, float py) {
    char path[256];
    hxu__path(t, path, sizeof path);
    ws(l, path); sp(l);
    float lx = (px - t->ox) / t->s, ly = (py - t->oy) / t->s;
    wf(l, t->cw ? lx / (float)t->cw : 0); sp(l);
    wf(l, t->ch ? ly / (float)t->ch : 0);
    (void)ui;
}

void hxu__rec_pointer(hxu *ui, hxu_evt type, hxu_surface *t, float px, float py, int button, uint16_t mods) {
    line_t l;
    if (type == HXU_EV_POINTER_MOVE && !ui->buttons) return;     /* hover isn't recorded */
    if (!start_line(ui, &l)) return;
    ws(&l, type == HXU_EV_POINTER_DOWN ? "down " : type == HXU_EV_POINTER_UP ? "up " : "drag ");
    where(ui, &l, t, px, py);
    if (type != HXU_EV_POINTER_MOVE) { sp(&l); wu(&l, (uint32_t)button); sp(&l); wu(&l, mods); }
    emit(ui->rec, &l);
}

void hxu__rec_wheel(hxu *ui, hxu_surface *t, float px, float py, int32_t dx, int32_t dy, uint16_t mods) {
    line_t l;
    if (!start_line(ui, &l)) return;
    ws(&l, "wheel ");
    where(ui, &l, t, px, py);
    sp(&l); wi(&l, dx); sp(&l); wi(&l, dy); sp(&l); wu(&l, mods);
    emit(ui->rec, &l);
}

void hxu__rec_key(hxu *ui, hxu_evt type, uint32_t key, uint32_t sc, uint16_t mods, int repeat) {
    line_t l;
    if (!start_line(ui, &l)) return;
    ws(&l, type == HXU_EV_KEY_DOWN ? "key down " : "key up ");
    wu(&l, key); sp(&l); wu(&l, sc); sp(&l); wu(&l, mods); sp(&l); wu(&l, repeat ? 1 : 0);
    emit(ui->rec, &l);
}

void hxu__rec_text(hxu *ui, const char *utf8) {
    static const char hex[] = "0123456789abcdef";
    line_t l;
    if (!start_line(ui, &l)) return;
    ws(&l, "text ");
    for (int i = 0; i < 7 && utf8[i]; i++) {
        char h[3] = { hex[(uint8_t)utf8[i] >> 4], hex[(uint8_t)utf8[i] & 15], 0 };
        ws(&l, h);
    }
    emit(ui->rec, &l);
}

void hxu_record_start(hxu *ui, hxu_write_fn write, void *ctx) {
    hxu_rec *r = rec_of(ui);
    if (!r || !write) return;
    r->write = write; r->ctx = ctx;
    r->recording = 1;
    r->rstart = ui->frame;
    write(ctx, "# hxui 2");          /* 2: wheel in 120ths of a notch (1: whole notches) */
}

void hxu_record_stop(hxu *ui) { if (ui->rec) ui->rec->recording = 0; }

/* ---- reading --------------------------------------------------------------- */

static char *tok(char **p) {
    char *s = *p;
    while (*s == ' ' || *s == '\t' || *s == '\r') s++;
    if (!*s) { *p = s; return NULL; }
    char *t = s;
    while (*s && *s != ' ' && *s != '\t' && *s != '\r') s++;
    if (*s) *s++ = 0;
    *p = s;
    return t;
}

static int num_u(const char *t, uint32_t *v) {
    if (!t || !*t) return 0;
    uint32_t x = 0;
    for (; *t; t++) { if (*t < '0' || *t > '9') return 0; x = x * 10 + (uint32_t)(*t - '0'); }
    *v = x;
    return 1;
}

static int num_i(const char *t, int32_t *v) {
    if (!t) return 0;
    int neg = *t == '-';
    uint32_t x;
    if (!num_u(t + neg, &x)) return 0;
    *v = neg ? -(int32_t)x : (int32_t)x;
    return 1;
}

static int num_f(const char *t, float *v) {
    if (!t || !*t) return 0;
    int neg = *t == '-';
    if (neg || *t == '+') t++;
    float x = 0, scale = 1;
    int digits = 0, frac = 0;
    for (; *t; t++) {
        if (*t == '.' && !frac) { frac = 1; continue; }
        if (*t < '0' || *t > '9') return 0;
        digits++;
        if (frac) { scale /= 10; x += (float)(*t - '0') * scale; }
        else x = x * 10 + (float)(*t - '0');
    }
    if (!digits) return 0;
    *v = neg ? -x : x;
    return 1;
}

static int hexval(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static int parse(char *line, op_t *o, int version) {
    memset(o, 0, sizeof *o);
    char *p = line, *t;
    uint32_t u;
    if (!num_u(tok(&p), &o->frame)) return 0;
    if (!(t = tok(&p))) return 0;
    if (hxu__streq(t, "down") || hxu__streq(t, "up") || hxu__streq(t, "drag") || hxu__streq(t, "wheel")) {
        o->kind = hxu__streq(t, "down") ? OP_DOWN : hxu__streq(t, "up") ? OP_UP : hxu__streq(t, "drag") ? OP_DRAG : OP_WHEEL;
        if (!(o->path = tok(&p)) || !num_f(tok(&p), &o->u) || !num_f(tok(&p), &o->v)) return 0;
        if (o->kind == OP_DOWN || o->kind == OP_UP) {
            if (!num_u(tok(&p), &u)) return 0;
            o->button = (int)u;
            if (num_u(tok(&p), &u)) o->mods = (uint16_t)u;
        } else if (o->kind == OP_WHEEL) {
            if (!num_i(tok(&p), &o->dx) || !num_i(tok(&p), &o->dy)) return 0;
            if (version < 2) { o->dx *= 120; o->dy *= 120; }   /* recorded in whole notches */
            if (num_u(tok(&p), &u)) o->mods = (uint16_t)u;
        }
        return 1;
    }
    if (hxu__streq(t, "key")) {
        if (!(t = tok(&p))) return 0;
        if (hxu__streq(t, "down")) o->kind = OP_KEYDOWN; else if (hxu__streq(t, "up")) o->kind = OP_KEYUP; else return 0;
        if (!num_u(tok(&p), &o->key)) return 0;
        if (num_u(tok(&p), &o->sc) && num_u(tok(&p), &u)) {
            o->mods = (uint16_t)u;
            if (num_u(tok(&p), &u)) o->repeat = (uint8_t)(u != 0);
        }
        return 1;
    }
    if (hxu__streq(t, "text")) {
        o->kind = OP_TEXT;
        if (!(t = tok(&p))) return 0;
        int n = 0;
        while (t[0] && t[1] && n < 7) {
            int a = hexval(t[0]), b = hexval(t[1]);
            if (a < 0 || b < 0) return 0;
            o->text[n++] = (char)(a * 16 + b);
            t += 2;
        }
        return n > 0;
    }
    if (hxu__streq(t, "glide")) {
        o->kind = OP_GLIDE;
        if (!(o->path = tok(&p)) || !num_f(tok(&p), &o->u) || !num_f(tok(&p), &o->v) ||
            !num_f(tok(&p), &o->u1) || !num_f(tok(&p), &o->v1) || !num_u(tok(&p), &u)) return 0;
        o->frames = u ? (int)u : 1;
        o->button = num_u(tok(&p), &u) ? (int)u : 1;
        o->has_ctrl = num_f(tok(&p), &o->cu) && num_f(tok(&p), &o->cv);
        return 1;
    }
    return 0;
}

int hxu_replay(hxu *ui, const char *script) {
    hxu_rec *r = rec_of(ui);
    if (!r || !script) return -1;
    HXU_FREE(r->script); HXU_FREE(r->ops);
    r->script = NULL; r->ops = NULL; r->nops = r->next = 0; r->gliding = 0; r->missed = 0;
    if (!(r->script = hxu__strdup(script))) return -1;
    int lines = 1;
    for (const char *c = script; *c; c++) lines += *c == '\n';
    if (!(r->ops = HXU_MALLOC(sizeof(op_t) * (size_t)lines))) return -1;
    int bad = 0, version = 1;
    char *p = r->script;
    while (*p) {
        char *line = p;
        while (*p && *p != '\n') p++;
        if (*p) *p++ = 0;
        char *q = line;
        while (*q == ' ' || *q == '\t' || *q == '\r') q++;
        if (*q == '#') {
            if (!strncmp(q, "# hxui ", 7) && q[7] >= '1' && q[7] <= '9') version = q[7] - '0';
            continue;
        }
        if (!*q) continue;
        op_t o;
        if (!parse(q, &o, version)) { bad++; continue; }
        int i = r->nops++;               /* keep them in frame order (stable) */
        while (i > 0 && r->ops[i - 1].frame > o.frame) { r->ops[i] = r->ops[i - 1]; i--; }
        r->ops[i] = o;
    }
    r->replaying = r->nops > 0;
    r->pstart = ui->frame + 1;           /* from the next frame on */
    return bad;
}

int hxu_replaying(const hxu *ui) { return ui->rec && ui->rec->replaying; }
int hxu_replay_missed(const hxu *ui) { return ui->rec ? ui->rec->missed : 0; }

/* the window px of a fraction of a surface, or -1 if the path is gone */
static int locate(hxu *ui, const char *path, float u, float v, float *x, float *y) {
    hxu_surface *s = hxu_find(ui, path);
    if (!s) return -1;
    *x = s->ox + u * (float)s->cw * s->s;
    *y = s->oy + v * (float)s->ch * s->s;
    return 0;
}

static float ease(float t) { return t * t * (3 - 2 * t); }

static void glide_step(hxu *ui, hxu_rec *r) {
    op_t *g = &r->g;
    float t = ease((float)r->gstep / (float)g->frames);
    float cu = g->has_ctrl ? g->cu : (g->u + g->u1) * 0.5f, cv = g->has_ctrl ? g->cv : (g->v + g->v1) * 0.5f;
    float a = (1 - t) * (1 - t), b = 2 * (1 - t) * t, c = t * t;
    float u = a * g->u + b * cu + c * g->u1, v = a * g->v + b * cv + c * g->v1;
    float x, y;
    if (locate(ui, g->path, u, v, &x, &y)) { r->missed++; r->gliding = 0; return; }
    if (r->gstep == 0) hxu__pointer_px(ui, HXU_EV_POINTER_DOWN, x, y, g->button, g->mods, 1);
    else hxu__pointer_px(ui, HXU_EV_POINTER_MOVE, x, y, 0, g->mods, 1);
    if (r->gstep >= g->frames) {
        hxu__pointer_px(ui, HXU_EV_POINTER_UP, x, y, g->button, g->mods, 1);
        r->gliding = 0;
        return;
    }
    r->gstep++;
}

void hxu__rec_tick(hxu *ui) {
    hxu_rec *r = ui->rec;
    if (!r || !r->replaying) return;
    hxu__layout(ui);
    uint32_t now = ui->frame - r->pstart;
    if ((int32_t)(ui->frame - r->pstart) < 0) return;
    if (r->gliding) glide_step(ui, r);
    while (r->next < r->nops && r->ops[r->next].frame <= now) {
        op_t *o = &r->ops[r->next++];
        float x, y;
        switch (o->kind) {
        case OP_DOWN: case OP_UP: case OP_DRAG:
            if (locate(ui, o->path, o->u, o->v, &x, &y)) { r->missed++; break; }
            hxu__pointer_px(ui, o->kind == OP_DOWN ? HXU_EV_POINTER_DOWN : o->kind == OP_UP ? HXU_EV_POINTER_UP
                                                                                         : HXU_EV_POINTER_MOVE,
                            x, y, o->kind == OP_DRAG ? 0 : o->button, o->mods, 1);
            break;
        case OP_WHEEL:
            if (locate(ui, o->path, o->u, o->v, &x, &y)) { r->missed++; break; }
            hxu__wheel_px(ui, x, y, o->dx, o->dy, o->mods, 1);
            break;
        case OP_KEYDOWN: case OP_KEYUP:
            hxu__key(ui, o->kind == OP_KEYDOWN ? HXU_EV_KEY_DOWN : HXU_EV_KEY_UP, o->key, o->sc, o->mods, o->repeat, 1);
            break;
        case OP_TEXT:
            hxu__text(ui, o->text, 1);
            break;
        case OP_GLIDE:
            r->g = *o; r->gstep = 0; r->gliding = 1;
            glide_step(ui, r);
            break;
        }
    }
    if (r->next >= r->nops && !r->gliding) r->replaying = 0;
}

void hxu__rec_free(hxu *ui) {
    if (!ui->rec) return;
    HXU_FREE(ui->rec->script);
    HXU_FREE(ui->rec->ops);
    HXU_FREE(ui->rec);
    ui->rec = NULL;
}
