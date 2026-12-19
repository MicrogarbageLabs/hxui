/* ============================================================
 *  hxu_record.c -- the input recorder and replayer.
 *
 *  Input is recorded where it enters (hxu_feed_*), against the surface it
 *  went to: its path and the position as a fraction of its size. A replay
 *  resolves each path in the tree as it is then, so it lands on the same
 *  surface at any window size, layout or DPI. Times are frames from the
 *  start. A script can also be written by hand, as a tutorial: steps that
 *  move a pointer along a curve, click, type at a readable speed and show
 *  captions, timed relative to the step before. No libc beyond memcpy.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxu_internal.h"

#include <string.h>

enum { OP_DOWN, OP_UP, OP_DRAG, OP_WHEEL, OP_KEYDOWN, OP_KEYUP, OP_TEXT, OP_GLIDE,
       OP_MOVE, OP_DRAGTO, OP_SAY, OP_WAIT };

typedef struct {
    uint32_t    frame;
    uint8_t     kind;
    const char *path;            /* into the script copy; NULL: where the pointer is */
    const char *say;             /* OP_SAY: the caption, into the script copy */
    float       u, v, u1, v1, cu, cv;
    float       bend;            /* OP_MOVE, OP_DRAGTO: how far the path bows, of its length */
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
    int          nops, cap, next, replaying, missed;
    uint32_t     pstart;
    unsigned     flags;          /* HXU_REPLAY_* */
    uint64_t     t0_us;          /* HXU_REPLAY_REALTIME: when frame 0 was, 0 not yet */
    float        now;            /* frames since the start, this tick */
    /* a glide, move or dragto under way: from (sx, sy) px */
    op_t         g;
    int          gliding;
    float        sx, sy;
    /* the replayed pointer, in window px */
    float        cx, cy;
    int          has_c, held;
    float        down_at;        /* when it was last pressed, for the click ring; < 0 none */
    int          swallow_up, swallow_text, said;
    hxu_path    *arrow;
    /* the app's named spots: PATH#NAME */
    hxu_spot_fn  spot;
    void        *spot_ctx;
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

/* "Text with \"quotes\"": unescaped in place (\" \\ \n \t); *p moves past it. */
static char *quoted(char **p) {
    char *s = *p;
    while (*s == ' ' || *s == '\t') s++;
    if (*s != '"') return NULL;
    char *out = ++s, *w = s;
    for (; *s && *s != '"'; s++) {
        if (*s == '\\' && s[1]) {
            s++;
            *w++ = *s == 'n' ? '\n' : *s == 't' ? '\t' : *s;
        } else *w++ = *s;
    }
    if (*s != '"') return NULL;
    *p = s + 1;
    *w = 0;
    return out;
}

/* key names for "press": ctrl+shift+s, enter, f2, left... */
static int key_named(const char *t, uint32_t *key, uint16_t *mods) {
    static const struct { const char *n; uint32_t k; } NAMES[] = {
        { "enter", HXU_KEY_ENTER }, { "return", HXU_KEY_ENTER }, { "tab", HXU_KEY_TAB }, { "esc", HXU_KEY_ESCAPE },
        { "escape", HXU_KEY_ESCAPE }, { "backspace", HXU_KEY_BACKSPACE }, { "delete", HXU_KEY_DELETE },
        { "del", HXU_KEY_DELETE }, { "space", HXU_KEY_SPACE }, { "left", HXU_KEY_LEFT }, { "right", HXU_KEY_RIGHT },
        { "up", HXU_KEY_UP }, { "down", HXU_KEY_DOWN }, { "home", HXU_KEY_HOME }, { "end", HXU_KEY_END },
        { "pageup", HXU_KEY_PAGE_UP }, { "pagedown", HXU_KEY_PAGE_DOWN }, { "insert", HXU_KEY_INSERT },
        { "plus", '+' }, { "minus", '-' },
    };
    *mods = 0;
    char part[16];
    for (;;) {
        size_t n = 0;
        while (t[n] && t[n] != '+' && n < sizeof part - 1) { part[n] = t[n]; n++; }
        part[n] = 0;
        if (t[n] == '+' && t[n + 1]) {               /* a modifier */
            if (hxu__streq(part, "ctrl")) *mods |= HXU_MOD_CTRL;
            else if (hxu__streq(part, "shift")) *mods |= HXU_MOD_SHIFT;
            else if (hxu__streq(part, "alt")) *mods |= HXU_MOD_ALT;
            else if (hxu__streq(part, "super")) *mods |= HXU_MOD_SUPER;
            else return 0;
            t += n + 1;
            continue;
        }
        if (t[n]) return 0;
        for (size_t k = 0; k < sizeof NAMES / sizeof NAMES[0]; k++)
            if (hxu__streq(part, NAMES[k].n)) { *key = NAMES[k].k; return 1; }
        if (part[0] == 'f' && part[1] >= '1' && part[1] <= '9') {
            uint32_t f = (uint32_t)(part[1] - '0');
            if (part[2] >= '0' && part[2] <= '9' && !part[3]) f = f * 10 + (uint32_t)(part[2] - '0');
            else if (part[2]) return 0;
            if (f > 12) return 0;
            *key = HXU_KEY_F1 + f - 1;
            return 1;
        }
        if (n == 1 && (unsigned char)part[0] > ' ' && (unsigned char)part[0] < 127) {
            char c = part[0];
            *key = (uint32_t)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
            return 1;
        }
        return 0;
    }
}

static int push(hxu_rec *r, const op_t *o) {
    if (r->nops == r->cap) {
        int cap = r->cap ? r->cap * 2 : 64;
        op_t *v = HXU_MALLOC(sizeof(op_t) * (size_t)cap);
        if (!v) return -1;
        if (r->nops) memcpy(v, r->ops, sizeof(op_t) * (size_t)r->nops);
        HXU_FREE(r->ops);
        r->ops = v; r->cap = cap;
    }
    int i = r->nops++;                   /* keep them in frame order (stable) */
    while (i > 0 && r->ops[i - 1].frame > o->frame) { r->ops[i] = r->ops[i - 1]; i--; }
    r->ops[i] = *o;
    return 0;
}

/* One line. Its frame is a number from the start, or +N: N frames after
 * the step before has finished (*end). Returns 0 if it didn't parse. */
static int parse(hxu_rec *r, char *line, int version, uint32_t *end, uint32_t *seed) {
    op_t o;
    memset(&o, 0, sizeof o);
    char *p = line, *t;
    uint32_t u, dur = 0;
    if (!(t = tok(&p))) return 0;
    if (*t == '+') { if (!num_u(t + 1, &u)) return 0; o.frame = *end + u; }
    else if (!num_u(t, &o.frame)) return 0;
    if (!(t = tok(&p))) return 0;
    if (hxu__streq(t, "down") || hxu__streq(t, "up") || hxu__streq(t, "drag") || hxu__streq(t, "wheel")) {
        o.kind = hxu__streq(t, "down") ? OP_DOWN : hxu__streq(t, "up") ? OP_UP : hxu__streq(t, "drag") ? OP_DRAG : OP_WHEEL;
        if (!(o.path = tok(&p)) || !num_f(tok(&p), &o.u) || !num_f(tok(&p), &o.v)) return 0;
        if (o.kind == OP_DOWN || o.kind == OP_UP) {
            if (!num_u(tok(&p), &u)) return 0;
            o.button = (int)u;
            if (num_u(tok(&p), &u)) o.mods = (uint16_t)u;
        } else if (o.kind == OP_WHEEL) {
            if (!num_i(tok(&p), &o.dx) || !num_i(tok(&p), &o.dy)) return 0;
            if (version < 2) { o.dx *= 120; o.dy *= 120; }   /* recorded in whole notches */
            if (num_u(tok(&p), &u)) o.mods = (uint16_t)u;
        }
    } else if (hxu__streq(t, "key")) {
        if (!(t = tok(&p))) return 0;
        if (hxu__streq(t, "down")) o.kind = OP_KEYDOWN; else if (hxu__streq(t, "up")) o.kind = OP_KEYUP; else return 0;
        if (!num_u(tok(&p), &o.key)) return 0;
        if (num_u(tok(&p), &o.sc) && num_u(tok(&p), &u)) {
            o.mods = (uint16_t)u;
            if (num_u(tok(&p), &u)) o.repeat = (uint8_t)(u != 0);
        }
    } else if (hxu__streq(t, "text")) {
        o.kind = OP_TEXT;
        if (!(t = tok(&p))) return 0;
        int n = 0;
        while (t[0] && t[1] && n < 7) {
            int a = hexval(t[0]), b = hexval(t[1]);
            if (a < 0 || b < 0) return 0;
            o.text[n++] = (char)(a * 16 + b);
            t += 2;
        }
        if (!n) return 0;
    } else if (hxu__streq(t, "glide")) {
        o.kind = OP_GLIDE;
        if (!(o.path = tok(&p)) || !num_f(tok(&p), &o.u) || !num_f(tok(&p), &o.v) ||
            !num_f(tok(&p), &o.u1) || !num_f(tok(&p), &o.v1) || !num_u(tok(&p), &u)) return 0;
        o.frames = u ? (int)u : 1;
        o.button = num_u(tok(&p), &u) ? (int)u : 1;
        o.has_ctrl = num_f(tok(&p), &o.cu) && num_f(tok(&p), &o.cv);
        dur = (uint32_t)o.frames;
    } else if (hxu__streq(t, "move") || hxu__streq(t, "dragto")) {
        /* move PATH U V [FRAMES [BEND]]; dragto PATH U V [FRAMES [BUTTON [BEND]]] */
        o.kind = hxu__streq(t, "move") ? OP_MOVE : OP_DRAGTO;
        if (!(o.path = tok(&p)) || !num_f(tok(&p), &o.u) || !num_f(tok(&p), &o.v)) return 0;
        o.frames = num_u(tok(&p), &u) && u ? (int)u : 30;
        o.button = 1;
        if (o.kind == OP_DRAGTO && (t = tok(&p))) { if (!num_u(t, &u)) return 0; o.button = (int)u; }
        o.bend = 0.12f;
        if ((t = tok(&p)) && !num_f(t, &o.bend)) return 0;
        dur = (uint32_t)o.frames;
    } else if (hxu__streq(t, "click")) {
        /* click [BUTTON [COUNT]], where the pointer is: down and up, 5 frames apart */
        int button = 1, count = 1;
        if ((t = tok(&p))) { if (!num_u(t, &u) || !u) return 0; button = (int)u; }
        if ((t = tok(&p))) { if (!num_u(t, &u) || !u || u > 3) return 0; count = (int)u; }
        for (int k = 0; k < count * 2; k++) {
            op_t c = o;
            c.kind = k & 1 ? OP_UP : OP_DOWN;
            c.button = button;
            c.frame = o.frame + (uint32_t)k * 5;
            if (push(r, &c)) return 0;
        }
        *end = o.frame + (uint32_t)(count * 2 - 1) * 5;
        return 1;
    } else if (hxu__streq(t, "press")) {
        /* press KEYS: down, and up 4 frames later */
        uint32_t key;
        uint16_t mods;
        if (!(t = tok(&p)) || !key_named(t, &key, &mods)) return 0;
        op_t k = o;
        k.kind = OP_KEYDOWN; k.key = key; k.mods = mods;
        if (push(r, &k)) return 0;
        k.kind = OP_KEYUP; k.frame = o.frame + 4;
        if (push(r, &k)) return 0;
        *end = k.frame;
        return 1;
    } else if (hxu__streq(t, "type")) {
        /* type "TEXT" [PER_SECOND]: one character at a time, unevenly, as a person types */
        char *s = quoted(&p);
        if (!s) return 0;
        float cps = 10;
        if ((t = tok(&p)) && (!num_f(t, &cps) || cps <= 0)) return 0;
        float at = (float)o.frame, base = 60.0f / cps;
        uint32_t last = o.frame;
        while (*s) {
            op_t c = o;
            c.frame = (uint32_t)(at + 0.5f);
            int n = 1;
            if (*s == '\n' || *s == '\t') {
                c.kind = OP_KEYDOWN; c.key = *s == '\n' ? HXU_KEY_ENTER : HXU_KEY_TAB;
                if (push(r, &c)) return 0;
                c.kind = OP_KEYUP; c.frame += 2;
                if (push(r, &c)) return 0;
                last = c.frame;
            } else {
                unsigned char b = (unsigned char)*s;
                n = b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
                c.kind = OP_TEXT;
                for (int k = 0; k < n && s[k]; k++) c.text[k] = s[k];
                if (push(r, &c)) return 0;
                last = c.frame;
            }
            char was = *s;
            for (int k = 0; k < n && *s; k++) s++;
            *seed = *seed * 1664525u + 1013904223u;                 /* a steady, repeatable unevenness */
            float jitter = 0.6f + 0.8f * (float)(*seed >> 8) / 16777216.0f;
            float gap = base * jitter;
            if (was == ' ') gap += base * 0.3f;
            else if (was == '.' || was == ',' || was == ':' || was == ';' || was == '!' || was == '?') gap += base * 1.5f;
            else if (was == '\n') gap += base * 2;
            if (*s) at += gap;
        }
        *end = last;                     /* the last key let go */
        return 1;
    } else if (hxu__streq(t, "say")) {
        o.kind = OP_SAY;
        if (!(o.say = quoted(&p))) return 0;
    } else if (hxu__streq(t, "wait")) {
        o.kind = OP_WAIT;
    } else return 0;
    if (push(r, &o)) return 0;
    *end = o.frame + dur;
    return 1;
}

static void replay_reset(hxu *ui, hxu_rec *r) {
    HXU_FREE(r->script); HXU_FREE(r->ops);
    r->script = NULL; r->ops = NULL; r->nops = r->cap = r->next = 0;
    r->gliding = r->missed = r->held = r->said = 0;
    r->replaying = 0;
    r->t0_us = 0;
    r->now = 0;
    r->down_at = -1;
    r->has_c = 0;
    (void)ui;
}

int hxu_replay_ex(hxu *ui, const char *script, unsigned flags) {
    hxu_rec *r = rec_of(ui);
    if (!r || !script) return -1;
    if (r->replaying) hxu_replay_stop(ui);
    replay_reset(ui, r);
    if (!(r->script = hxu__strdup(script))) return -1;
    int bad = 0, version = 1;
    uint32_t end = 0, seed = 12345;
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
        if (!parse(r, q, version, &end, &seed)) bad++;
    }
    r->flags = flags;
    r->replaying = r->nops > 0;
    r->pstart = ui->frame + 1;           /* from the next frame on */
    if (r->replaying && (flags & HXU_REPLAY_CURSOR)) {
        /* the pointer starts where the real one was, else in the middle */
        r->has_c = 1;
        r->cx = ui->px || ui->py ? ui->px : (float)ui->w_px * 0.5f;
        r->cy = ui->px || ui->py ? ui->py : (float)ui->h_px * 0.5f;
        ui->dirty = 1;
    }
    return bad;
}

int hxu_replay(hxu *ui, const char *script) { return hxu_replay_ex(ui, script, 0); }

int hxu_replaying(const hxu *ui) { return ui->rec && ui->rec->replaying; }
int hxu_replay_missed(const hxu *ui) { return ui->rec ? ui->rec->missed : 0; }

void hxu_replay_spots(hxu *ui, hxu_spot_fn fn, void *ctx) {
    hxu_rec *r = rec_of(ui);
    if (!r) return;
    r->spot = fn; r->spot_ctx = ctx;
}

/* The window px of a fraction of a surface, or -1 if the path is gone.
 * PATH#NAME is a fraction of a spot the app names inside the surface. */
static int locate(hxu *ui, const char *path, float u, float v, float *x, float *y) {
    const char *hash = path;
    while (*hash && *hash != '#') hash++;
    hxu_surface *s;
    hxu_rect b = { 0, 0, 0, 0 };
    if (*hash) {
        char buf[256];
        size_t n = (size_t)(hash - path);
        if (n >= sizeof buf || !ui->rec->spot) return -1;
        memcpy(buf, path, n);
        buf[n] = 0;
        if (!(s = hxu_find(ui, buf)) || ui->rec->spot(s, hash + 1, &b, ui->rec->spot_ctx)) return -1;
        hxu__layout(ui);                     /* the app may have scrolled to show it */
    } else {
        if (!(s = hxu_find(ui, path))) return -1;
        b.w = s->cw; b.h = s->ch;
    }
    *x = s->ox + ((float)b.x + u * (float)b.w) * s->s;
    *y = s->oy + ((float)b.y + v * (float)b.h) * s->s;
    return 0;
}

static float ease(float t) { return t * t * (3 - 2 * t); }

static void say(hxu *ui, const char *text) {
    hxu_evt e = hxu_event_id(ui, "replay.say");
    ui->rec->said = text && *text;
    if (e) hxu_emit(ui->root, e, (void *)(text ? text : ""), hxu__strlen(text ? text : "") + 1);
}

/* a replayed pointer event, where the drawn pointer then is */
static void pointer(hxu *ui, hxu_rec *r, hxu_evt type, float x, float y, int button, uint16_t mods) {
    r->cx = x; r->cy = y; r->has_c = 1;
    if (type == HXU_EV_POINTER_DOWN) { r->held++; r->down_at = r->now; }
    if (type == HXU_EV_POINTER_UP && r->held) r->held--;
    if (r->flags & HXU_REPLAY_CURSOR) ui->dirty = 1;
    hxu__pointer_px(ui, type, x, y, button, mods, 1);
}

static void glide_step(hxu *ui, hxu_rec *r) {
    op_t *g = &r->g;
    float t = (r->now - (float)g->frame) / (float)g->frames;
    int last = t >= 1;
    if (last) t = 1;
    if (t < 0) t = 0;
    t = ease(t);
    float x, y;
    if (g->kind == OP_GLIDE) {
        float cu = g->has_ctrl ? g->cu : (g->u + g->u1) * 0.5f, cv = g->has_ctrl ? g->cv : (g->v + g->v1) * 0.5f;
        float a = (1 - t) * (1 - t), b = 2 * (1 - t) * t, c = t * t;
        if (locate(ui, g->path, a * g->u + b * cu + c * g->u1, a * g->v + b * cv + c * g->v1, &x, &y)) {
            r->missed++; r->gliding = 0; return;
        }
    } else {
        /* from where the pointer was to the target, bowed to one side by bend */
        float ex, ey;
        if (locate(ui, g->path, g->u, g->v, &ex, &ey)) {
            r->missed++; r->gliding = 0;
            if (g->kind == OP_DRAGTO && r->held) pointer(ui, r, HXU_EV_POINTER_UP, r->cx, r->cy, g->button, 0);
            return;
        }
        float mx = (r->sx + ex) * 0.5f, my = (r->sy + ey) * 0.5f, dx = ex - r->sx, dy = ey - r->sy;
        float cx = mx - dy * g->bend, cy = my + dx * g->bend;
        float a = (1 - t) * (1 - t), b = 2 * (1 - t) * t, c = t * t;
        x = a * r->sx + b * cx + c * ex;
        y = a * r->sy + b * cy + c * ey;
    }
    int press = g->kind == OP_GLIDE || g->kind == OP_DRAGTO;
    if (press && !r->gliding) pointer(ui, r, HXU_EV_POINTER_DOWN, x, y, g->button, g->mods);
    else pointer(ui, r, HXU_EV_POINTER_MOVE, x, y, 0, g->mods);
    r->gliding = 1;
    if (last) {
        if (press) pointer(ui, r, HXU_EV_POINTER_UP, x, y, g->button, g->mods);
        r->gliding = 0;
    }
}

static void finish(hxu *ui, hxu_rec *r) {
    r->replaying = 0;
    if (r->said) say(ui, "");
    if (r->flags & HXU_REPLAY_CURSOR) ui->dirty = 1;      /* take the drawn pointer away */
    hxu_evt e = hxu_event_id(ui, "replay.end");
    if (e) hxu_emit(ui->root, e, NULL, 0);
}

void hxu_replay_stop(hxu *ui) {
    hxu_rec *r = ui->rec;
    if (!r || !r->replaying) return;
    if (r->gliding && r->held) pointer(ui, r, HXU_EV_POINTER_UP, r->cx, r->cy, r->g.button, 0);   /* let go */
    r->gliding = 0;
    r->next = r->nops;
    finish(ui, r);
}

int hxu__rec_input(hxu *ui, hxu_evt type) {
    hxu_rec *r = ui->rec;
    if (!r) return 0;
    if (type == HXU_EV_KEY_DOWN) r->swallow_text = 0;
    if (r->swallow_up && (type == HXU_EV_POINTER_UP || type == HXU_EV_KEY_UP)) { r->swallow_up = 0; return 1; }
    if (r->swallow_text && type == HXU_EV_TEXT) { r->swallow_text = 0; return 1; }
    if (!r->replaying || !(r->flags & HXU_REPLAY_STOP_ON_INPUT)) return 0;
    if (type == HXU_EV_POINTER_MOVE || type == HXU_EV_POINTER_UP || type == HXU_EV_KEY_UP) return 1;   /* the replay has the pointer */
    /* a press, a key, the wheel: the person takes over. That press only stops the replay. */
    r->swallow_up = type == HXU_EV_POINTER_DOWN || type == HXU_EV_KEY_DOWN;
    r->swallow_text = type == HXU_EV_KEY_DOWN;          /* and the character it types */
    hxu_replay_stop(ui);
    return 1;
}

void hxu__rec_tick(hxu *ui) {
    hxu_rec *r = ui->rec;
    if (!r || !r->replaying) return;
    hxu__layout(ui);
    if ((int32_t)(ui->frame - r->pstart) < 0) return;
    if (r->flags & HXU_REPLAY_REALTIME) {
        uint64_t t = ui->plat->now_us();
        if (!r->t0_us) r->t0_us = t ? t : 1;
        r->now = (float)(t - r->t0_us) * (60.0f / 1e6f);
    } else r->now = (float)(ui->frame - r->pstart);
    if (r->gliding) glide_step(ui, r);
    while (r->next < r->nops && (float)r->ops[r->next].frame <= r->now) {
        op_t *o = &r->ops[r->next++];
        float x, y;
        switch (o->kind) {
        case OP_DOWN: case OP_UP: case OP_DRAG:
            if (!o->path) {
                if (!r->has_c) { r->cx = (float)ui->w_px * 0.5f; r->cy = (float)ui->h_px * 0.5f; }
                x = r->cx; y = r->cy;
            } else if (locate(ui, o->path, o->u, o->v, &x, &y)) { r->missed++; break; }
            pointer(ui, r, o->kind == OP_DOWN ? HXU_EV_POINTER_DOWN : o->kind == OP_UP ? HXU_EV_POINTER_UP : HXU_EV_POINTER_MOVE,
                    x, y, o->kind == OP_DRAG ? 0 : o->button, o->mods);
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
        case OP_GLIDE: case OP_MOVE: case OP_DRAGTO:
            if (r->gliding && r->held) pointer(ui, r, HXU_EV_POINTER_UP, r->cx, r->cy, r->g.button, 0);
            r->g = *o; r->gliding = 0;
            if (!r->has_c) { r->cx = (float)ui->w_px * 0.5f; r->cy = (float)ui->h_px * 0.5f; }
            r->sx = r->cx; r->sy = r->cy;
            glide_step(ui, r);
            break;
        case OP_SAY:
            say(ui, o->say);
            break;
        case OP_WAIT:
            break;
        }
        if (!r->replaying) return;          /* a handler stopped it */
    }
    if ((r->flags & HXU_REPLAY_CURSOR) && r->down_at >= 0 && r->now - r->down_at < 20) ui->dirty = 1;   /* the click ring */
    if (r->next >= r->nops && !r->gliding) finish(ui, r);
}

/* The replayed pointer, over everything, while HXU_REPLAY_CURSOR replays:
 * an arrow, and a ring that spreads from it for a moment after a press. */
void hxu__rec_draw(hxu *ui) {
    hxu_rec *r = ui->rec;
    if (!r || !r->replaying || !(r->flags & HXU_REPLAY_CURSOR) || !r->has_c) return;
    hxu_surface *root = ui->root;
    hxu_canvas cv;
    memset(&cv, 0, sizeof cv);
    cv.ui = ui; cv.s = root; cv.ox = root->ox; cv.oy = root->oy; cv.sc = root->s;
    cv.alpha = 1; cv.tint = 0xFFFFFFFFu;
    hxu_unit x = (hxu_unit)((r->cx - root->ox) / root->s), y = (hxu_unit)((r->cy - root->oy) / root->s);
    float age = r->now - r->down_at;
    if (r->down_at >= 0 && age >= 0 && age < 20) {
        float k = age / 20.0f;
        hxu_unit rad = HXU_DP(6 + 16 * k);
        uint32_t a = (uint32_t)(200 * (1 - k));
        hxu_stroke_ellipse(&cv, (hxu_rect){ x - rad, y - rad, rad * 2, rad * 2 }, HXU_DP(2.5f), (a << 24) | 0x2F6FEDu);
    }
    if (r->held) {
        hxu_unit rad = HXU_DP(7);
        hxu_fill_ellipse(&cv, (hxu_rect){ x - rad, y - rad, rad * 2, rad * 2 }, 0x552F6FEDu);
    }
    if (!r->arrow && !(r->arrow = hxu_path_new())) return;
    static const float A[][2] = { { 0, 0 }, { 0, 17 }, { 4.2f, 13.2f }, { 7, 19.6f }, { 9.8f, 18.4f }, { 7.1f, 12.2f }, { 12.4f, 12.2f } };
    hxu_path_reset(r->arrow);
    for (int i = 0; i < 7; i++) {
        hxu_unit px = x + HXU_DP(A[i][0] * 1.15f), py = y + HXU_DP(A[i][1] * 1.15f);
        if (i) hxu_path_line(r->arrow, px, py); else hxu_path_move(r->arrow, px, py);
    }
    hxu_path_close(r->arrow);
    hxu_fill_path(&cv, r->arrow, HXU_NONZERO, 0xFFFFFFFFu);
    hxu_stroke_path(&cv, r->arrow, HXU_DP(1.4f), HXU_CAP_ROUND, HXU_JOIN_ROUND, 0, 0xFF101010u);
}

void hxu__rec_free(hxu *ui) {
    if (!ui->rec) return;
    HXU_FREE(ui->rec->script);
    HXU_FREE(ui->rec->ops);
    if (ui->rec->arrow) hxu_path_free(ui->rec->arrow);
    HXU_FREE(ui->rec);
    ui->rec = NULL;
}
