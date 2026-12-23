/* ============================================================
 *  hxu_core.c -- the tree, layout, events, the frame loop, hxu_post and
 *  the drawing walk. No platform or GL code here.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxu_internal.h"
#include <math.h>

#include <string.h>

/* ---- small helpers --------------------------------------------------------- */

size_t hxu__strlen(const char *s) { size_t n = 0; while (s && s[n]) n++; return n; }

int hxu__streq(const char *a, const char *b) {
    if (!a || !b) return a == b;
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

char *hxu__strdup(const char *s) {
    if (!s) return NULL;
    size_t n = hxu__strlen(s) + 1;
    char *d = HXU_MALLOC(n);
    if (d) memcpy(d, s, n);
    return d;
}

static void unfocus(hxu *ui);

static void *zalloc(size_t n) {
    void *p = HXU_MALLOC(n);
    if (p) memset(p, 0, n);
    return p;
}

/* ---- event names -------------------------------------------------------------- */

static const char *BUILTIN[HXU_EV_BUILTIN_COUNT] = {
    "", "pointer.down", "pointer.up", "pointer.move", "wheel", "enter", "leave",
    "key.down", "key.up", "text", "focus", "blur", "resize", "frame", "close", "dpi", "wake"
};

hxu_evt hxu_event_id(hxu *ui, const char *name) {
    for (uint32_t i = 1; i < HXU_EV_BUILTIN_COUNT; i++) if (hxu__streq(BUILTIN[i], name)) return i;
    for (uint32_t i = 0; i < ui->nnames; i++)
        if (hxu__streq(ui->names[i], name)) return HXU_EV_BUILTIN_COUNT + i;
    if (ui->nnames >= ui->maxnames || !name || !*name) return 0;
    if (!(ui->names[ui->nnames] = hxu__strdup(name))) return 0;
    return HXU_EV_BUILTIN_COUNT + ui->nnames++;
}

const char *hxu_event_name(hxu *ui, hxu_evt t) {
    if (t > 0 && t < HXU_EV_BUILTIN_COUNT) return BUILTIN[t];
    if (t >= HXU_EV_BUILTIN_COUNT && t - HXU_EV_BUILTIN_COUNT < ui->nnames) return ui->names[t - HXU_EV_BUILTIN_COUNT];
    return NULL;
}

/* ---- surfaces ---------------------------------------------------------------- */

static void mark_caches(hxu_surface *s) {      /* s changed: caches holding it draw again */
    for (; s; s = s->parent) if (s->flags & HXU_CACHE) s->dirty = 1;
}

static void touch(hxu_surface *s) {
    s->ui->dirty = 1;
    mark_caches(s);
}

static void unlink_child(hxu_surface *s) {
    hxu_surface *p = s->parent;
    if (!p) return;
    if (s->prev) s->prev->next = s->next; else p->first = s->next;
    if (s->next) s->next->prev = s->prev; else p->last = s->prev;
    s->prev = s->next = NULL;
}

static void link_last(hxu_surface *p, hxu_surface *s) {
    s->parent = p;
    s->prev = p->last; s->next = NULL;
    if (p->last) p->last->next = s; else p->first = s;
    p->last = s;
}

static void link_first(hxu_surface *p, hxu_surface *s) {
    s->parent = p;
    s->next = p->first; s->prev = NULL;
    if (p->first) p->first->prev = s; else p->last = s;
    p->first = s;
}

static hxu_surface *alloc_surface(hxu *ui, const hxu_surface_desc *d) {
    hxu_surface *s = zalloc(sizeof *s);
    if (!s) return NULL;
    s->ui = ui;
    if (d) {
        if (d->name && !(s->name = hxu__strdup(d->name))) { HXU_FREE(s); return NULL; }
        s->anchor = d->anchor;
        s->l = d->l; s->t = d->t; s->r = d->r; s->b = d->b;
        s->dw = d->design_w; s->dh = d->design_h;
        s->flags = d->flags;
        s->draw = d->draw; s->on = d->on; s->hit = d->hit; s->user = d->user;
    }
    s->vis.scale = 1; s->vis.alpha = 1; s->vis.tint = 0xFFFFFFFFu;
    s->dirty = 1;
    return s;
}

hxu_surface *hxu_root(hxu *ui) { return ui->root; }

hxu_surface *hxu_surface_new(hxu_surface *parent, const hxu_surface_desc *d) {
    if (!parent) return NULL;
    hxu_surface *s = alloc_surface(parent->ui, d);
    if (!s) return NULL;
    link_last(parent, s);
    parent->ui->layout_dirty = 1;
    touch(parent);
    return s;
}

static int in_subtree(const hxu_surface *x, const hxu_surface *top) {
    for (; x; x = x->parent) if (x == top) return 1;
    return 0;
}

static void destroy(hxu_surface *s) {
    hxu_surface *c = s->first;
    while (c) { hxu_surface *n = c->next; destroy(c); c = n; }
    if (s->cache && s->ui->gfx && s->ui->gfx->target_free) s->ui->gfx->target_free(s->ui, s->cache);
    HXU_FREE(s->name);
    HXU_FREE(s);
}

/* Freed at the end of the frame, so a handler can free its own surface
 * (or an ancestor) while an event is still travelling. */

void hxu_surface_free(hxu_surface *s) {
    if (!s || !s->parent) return;          /* the root goes with hxu_close */
    hxu *ui = s->ui;
    if (in_subtree(ui->capture, s)) ui->capture = NULL;
    if (in_subtree(ui->hover, s)) ui->hover = NULL;
    if (in_subtree(ui->focus, s)) ui->focus = NULL;
    touch(s->parent);
    unlink_child(s);
    s->parent = NULL;
    s->next = ui->graveyard;               /* unlinked: next is free to chain the dead */
    ui->graveyard = s;
    ui->layout_dirty = 1;
}

static void bury(hxu *ui) {
    while (ui->graveyard) { hxu_surface *s = ui->graveyard; ui->graveyard = s->next; s->next = NULL; destroy(s); }
}

hxu *hxu_surface_ui(const hxu_surface *s) { return s->ui; }
void *hxu_user(const hxu_surface *s) { return s->user; }
const char *hxu_name(const hxu_surface *s) { return s->name; }
hxu_surface *hxu_parent(const hxu_surface *s) { return s->parent; }

hxu_surface *hxu_child(const hxu_surface *s, const char *name) {
    for (hxu_surface *c = s->first; c; c = c->next) if (c->name && hxu__streq(c->name, name)) return c;
    return NULL;
}

/* a path component: the name, or "#n" for the n-th child */
static hxu_surface *component(const hxu_surface *s, const char *p, size_t n) {
    if (n > 1 && p[0] == '#') {
        uint32_t k = 0;
        for (size_t i = 1; i < n; i++) { if (p[i] < '0' || p[i] > '9') return NULL; k = k * 10 + (uint32_t)(p[i] - '0'); }
        hxu_surface *c = s->first;
        while (c && k--) c = c->next;
        return c;
    }
    for (hxu_surface *c = s->first; c; c = c->next)
        if (c->name && hxu__strlen(c->name) == n && !memcmp(c->name, p, n)) return c;
    return NULL;
}

hxu_surface *hxu_find(hxu *ui, const char *path) {
    hxu_surface *s = ui->root;
    while (s && path && *path) {
        while (*path == '/') path++;
        if (!*path) break;
        size_t n = 0;
        while (path[n] && path[n] != '/') n++;
        s = component(s, path, n);
        path += n;
    }
    return s;
}

static size_t put(char *buf, size_t at, size_t n, const char *src, size_t len) {
    for (size_t i = 0; i < len && at + 1 < n; i++) buf[at++] = src[i];
    return at;
}

static size_t path_into(const hxu_surface *s, char *buf, size_t n) {
    if (!s->parent) return 0;
    size_t at = path_into(s->parent, buf, n);
    at = put(buf, at, n, "/", 1);
    if (s->name) return put(buf, at, n, s->name, hxu__strlen(s->name));
    uint32_t k = 0;
    for (const hxu_surface *c = s->parent->first; c && c != s; c = c->next) k++;
    char num[12]; int m = 0;
    do { num[m++] = (char)('0' + k % 10); k /= 10; } while (k);
    at = put(buf, at, n, "#", 1);
    while (m) at = put(buf, at, n, &num[--m], 1);
    return at;
}

void hxu__path(const hxu_surface *s, char *buf, size_t n) {
    if (!n) return;
    size_t at = path_into(s, buf, n);
    if (!at) at = put(buf, 0, n, "/", 1);
    buf[at] = 0;
}

void hxu_set_handler(hxu_surface *s, hxu_handler on) { s->on = on; }
void hxu_set_draw(hxu_surface *s, hxu_draw_fn draw) { s->draw = draw; hxu_invalidate(s); }
void hxu_set_user(hxu_surface *s, void *user) { s->user = user; }

void hxu_to_local(const hxu_surface *s, hxu_unit gx, hxu_unit gy, hxu_unit *x, hxu_unit *y) {
    hxu__layout(s->ui);
    float ppu = s->ui->ppu;
    if (x) *x = (hxu_unit)(((float)gx * ppu - s->ox) / s->s);
    if (y) *y = (hxu_unit)(((float)gy * ppu - s->oy) / s->s);
}

void hxu_set_anchor(hxu_surface *s, hxu_anchor a, hxu_unit l, hxu_unit t, hxu_unit r, hxu_unit b) {
    s->anchor = a; s->l = l; s->t = t; s->r = r; s->b = b;
    s->ui->layout_dirty = 1;
    touch(s);
}

void hxu_set_flags(hxu_surface *s, uint32_t set, uint32_t clear) {
    uint32_t f = (s->flags | set) & ~clear;
    if (f == s->flags) return;
    uint32_t ch = f ^ s->flags;
    s->flags = f;
    if ((ch & HXU_CACHE) && !(f & HXU_CACHE) && s->cache) {
        s->ui->gfx->target_free(s->ui, s->cache);
        s->cache = NULL;
    }
    if (ch & HXU_SCALE_LOCK) s->ui->layout_dirty = 1;
    if (ch & (HXU_HIDDEN | HXU_GRAYED | HXU_DISABLED)) {
        hxu *ui = s->ui;               /* input can't stay with what just went away */
        if (hxu_state(s) & HXU_INHERITED) {
            if (in_subtree(ui->capture, s)) ui->capture = NULL;
            if (in_subtree(ui->focus, s)) unfocus(ui);
        }
    }
    s->dirty = 1;
    touch(s);
}

uint32_t hxu_flags(const hxu_surface *s) { return s->flags; }

uint32_t hxu_state(const hxu_surface *s) {
    uint32_t f = s->flags;
    for (const hxu_surface *p = s->parent; p; p = p->parent) f |= p->flags & HXU_INHERITED;
    return f;
}

void hxu_set_visual(hxu_surface *s, const hxu_visual *v) {
    s->vis = *v;
    if (!(s->vis.scale > 0)) s->vis.scale = 0.0001f;
    s->ui->layout_dirty = 1;
    s->ui->dirty = 1;
    mark_caches(s->parent);           /* its own cache still holds the right picture */
}

hxu_visual hxu_get_visual(const hxu_surface *s) { return s->vis; }
hxu_rect hxu_bounds(const hxu_surface *s) { return (hxu_rect){ 0, 0, s->cw, s->ch }; }
hxu_rect hxu_layout_rect(const hxu_surface *s) { return s->lr; }

void hxu_raise(hxu_surface *s) {
    hxu_surface *p = s->parent;
    if (!p || p->last == s) return;
    unlink_child(s); link_last(p, s);
    touch(p);
}

void hxu_lower(hxu_surface *s) {
    hxu_surface *p = s->parent;
    if (!p || p->first == s) return;
    unlink_child(s); link_first(p, s);
    touch(p);
}

void hxu_invalidate(hxu_surface *s) { s->dirty = 1; touch(s); }

/* ---- layout ----------------------------------------------------------------- */

static hxu_unit edge(hxu_unit size, int32_t frac, hxu_unit off) {
    return (hxu_unit)(((int64_t)size * frac) >> 16) + off;
}

static void place(hxu_surface *c) {
    hxu_surface *P = c->parent;
    hxu_rect lr;
    lr.x = edge(P->cw, c->anchor.x0, c->l);
    lr.y = edge(P->ch, c->anchor.y0, c->t);
    lr.w = edge(P->cw, c->anchor.x1, c->r) - lr.x;
    lr.h = edge(P->ch, c->anchor.y1, c->b) - lr.y;
    if (lr.w < 0) lr.w = 0;
    if (lr.h < 0) lr.h = 0;
    c->lr = lr;
    int lock = (c->flags & HXU_SCALE_LOCK) && c->dw > 0 && c->dh > 0;
    hxu_unit cw = lock ? c->dw : lr.w, ch = lock ? c->dh : lr.h;
    if (cw != c->cw || ch != c->ch) { c->cw = cw; c->ch = ch; c->resized = 1; c->dirty = 1; }

    float k = c->vis.scale;
    float fx = P->ox + P->s * ((float)(lr.x + c->vis.dx) + (float)lr.w * (1 - k) * 0.5f);
    float fy = P->oy + P->s * ((float)(lr.y + c->vis.dy) + (float)lr.h * (1 - k) * 0.5f);
    float s = P->s * k, fs = P->s;
    if (lock) {
        float f = (float)lr.w / (float)c->dw, g = (float)lr.h / (float)c->dh;
        if (g < f) f = g;
        fx += s * ((float)lr.w - (float)c->dw * f) * 0.5f;
        fy += s * ((float)lr.h - (float)c->dh * f) * 0.5f;
        s *= f; fs *= f;
    }
    if (fs != c->fs) c->dirty = 1;     /* the cache's resolution changed */
    c->ox = fx; c->oy = fy; c->s = s; c->fs = fs;
    for (hxu_surface *g = c->first; g; g = g->next) place(g);
}

static void announce_resizes(hxu_surface *s) {
    for (hxu_surface *c = s->first; c; c = c->next) announce_resizes(c);
    if (s->resized) {
        s->resized = 0;
        hxu_rect r = { 0, 0, s->cw, s->ch };
        hxu_event e = { HXU_EV_RESIZE, HXU_PHASE_TARGET, s, s, &r, sizeof r };
        if (s->on) s->on(s, &e);
    }
}

void hxu__layout(hxu *ui) {
    if (!ui->layout_dirty) return;
    ui->layout_dirty = 0;
    hxu_surface *R = ui->root;
    hxu_unit w = (hxu_unit)((float)ui->w_px / ui->ppu + 0.5f), h = (hxu_unit)((float)ui->h_px / ui->ppu + 0.5f);
    R->lr = (hxu_rect){ 0, 0, w, h };
    if (w != R->cw || h != R->ch) { R->cw = w; R->ch = h; R->resized = 1; }
    R->ox = R->oy = 0; R->s = R->fs = ui->ppu;
    for (hxu_surface *c = R->first; c; c = c->next) place(c);
    ui->dirty = 1;
    announce_resizes(R);
}

/* ---- hit testing ----------------------------------------------------------- */

static hxu_surface *hit(hxu_surface *s, float px, float py) {
    if (s->flags & HXU_HIDDEN) return NULL;
    float lx = (px - s->ox) / s->s, ly = (py - s->oy) / s->s;
    int in = lx >= 0 && ly >= 0 && lx < (float)s->cw && ly < (float)s->ch;
    if (in || !(s->flags & HXU_CLIP))
        for (hxu_surface *c = s->last; c; c = c->prev) {
            hxu_surface *h = hit(c, px, py);
            if (h) return h;
        }
    if (!in || (s->flags & HXU_PASS)) return NULL;
    if (s->hit && !s->hit(s, (hxu_unit)lx, (hxu_unit)ly)) return NULL;
    return s;
}

hxu_surface *hxu__hit(hxu *ui, float px, float py) {
    hxu_surface *h = hit(ui->root, px, py);
    return h ? h : ui->root;
}

/* ---- dispatch ----------------------------------------------------------------- */

static int pointerish(hxu_evt t) { return t >= HXU_EV_POINTER_DOWN && t <= HXU_EV_LEAVE; }

static int call(hxu_surface *cur, hxu_event *e) {
    if (!cur->on) return 0;
    e->current = cur;
    if (pointerish(e->type) && e->size >= sizeof(hxu_pointer)) {
        hxu_pointer *p = e->data;
        hxu *ui = cur->ui;
        p->x = (hxu_unit)(((float)p->gx * ui->ppu - cur->ox) / cur->s);
        p->y = (hxu_unit)(((float)p->gy * ui->ppu - cur->oy) / cur->s);
    }
    return cur->on(cur, e);
}

#define MAX_DEPTH 128

int hxu_emit(hxu_surface *target, hxu_evt type, void *data, size_t size) {
    if (!target) return 0;
    hxu_surface *path[MAX_DEPTH];
    int n = 0;
    for (hxu_surface *s = target->parent; s && n < MAX_DEPTH; s = s->parent) path[n++] = s;
    hxu_event e = { type, HXU_PHASE_CAPTURE, target, target, data, size };
    for (int i = n - 1; i >= 0; i--) if (call(path[i], &e)) return 1;
    e.phase = HXU_PHASE_TARGET;
    if (call(target, &e)) return 1;
    e.phase = HXU_PHASE_BUBBLE;
    for (int i = 0; i < n; i++) if (call(path[i], &e)) return 1;
    return 0;
}

static void send_only(hxu_surface *s, hxu_evt type, void *data, size_t size) {
    if (!s) return;
    hxu_event e = { type, HXU_PHASE_TARGET, s, s, data, size };
    call(s, &e);
}

static int blocked(const hxu_surface *s) {
    return (hxu_state(s) & (HXU_GRAYED | HXU_DISABLED | HXU_HIDDEN)) != 0;
}

void hxu_focus(hxu_surface *s) {
    hxu *ui = s ? s->ui : NULL;
    if (!ui) return;
    if (ui->focus == s) return;
    hxu_surface *old = ui->focus;
    ui->focus = s;
    if (old) send_only(old, HXU_EV_BLUR, NULL, 0);
    if (s) send_only(s, HXU_EV_FOCUS, NULL, 0);
}

static void unfocus(hxu *ui) {
    hxu_surface *old = ui->focus;
    ui->focus = NULL;
    if (old) send_only(old, HXU_EV_BLUR, NULL, 0);
}

hxu_surface *hxu_focused(hxu *ui) { return ui->focus; }
void hxu_capture(hxu_surface *s) { if (s) s->ui->capture = s; }

static hxu_pointer make_ptr(hxu *ui, float x, float y, int button, uint16_t mods) {
    hxu_pointer p;
    memset(&p, 0, sizeof p);
    p.gx = (hxu_unit)(x / ui->ppu);
    p.gy = (hxu_unit)(y / ui->ppu);
    p.button = (uint8_t)button;
    p.buttons = ui->buttons;
    p.mods = mods;
    return p;
}

void hxu__pointer_px(hxu *ui, hxu_evt type, float x, float y, int button, uint16_t mods, int from_replay) {
    if (!from_replay && hxu__rec_input(ui, type)) return;
    hxu__layout(ui);
    ui->px = x; ui->py = y;
    uint8_t bit = (button >= 1 && button <= 8) ? (uint8_t)(1u << (button - 1)) : 0;
    if (type == HXU_EV_POINTER_DOWN) ui->buttons |= bit;
    if (type == HXU_EV_POINTER_UP) ui->buttons &= (uint8_t)~bit;
    hxu_surface *under = hxu__hit(ui, x, y);
    hxu_surface *target = ui->capture ? ui->capture : under;

    if (under != ui->hover && !ui->capture) {         /* hover follows the pointer when nothing holds it */
        hxu_surface *old = ui->hover;
        ui->hover = under;
        hxu_pointer p = make_ptr(ui, x, y, 0, mods);
        if (old) send_only(old, HXU_EV_LEAVE, &p, sizeof p);
        if (under) { p = make_ptr(ui, x, y, 0, mods); send_only(under, HXU_EV_ENTER, &p, sizeof p); }
    }
    if (!from_replay) hxu__rec_pointer(ui, type, target, x, y, button, mods);

    if (type == HXU_EV_POINTER_DOWN && !blocked(target)) {
        hxu_surface *f = target;
        while (f && !(f->flags & HXU_FOCUSABLE)) f = f->parent;
        if (f) hxu_focus(f); else unfocus(ui);
        if (!ui->capture) ui->capture = target;
    }
    if (!blocked(target)) {
        hxu_pointer p = make_ptr(ui, x, y, button, mods);
        hxu_emit(target, type, &p, sizeof p);
    }
    if (type == HXU_EV_POINTER_UP && !ui->buttons) ui->capture = NULL;
}

void hxu__wheel_px(hxu *ui, float x, float y, int32_t dx, int32_t dy, uint16_t mods, int from_replay) {
    if (!from_replay && hxu__rec_input(ui, HXU_EV_WHEEL)) return;
    hxu__layout(ui);
    hxu_surface *target = ui->capture ? ui->capture : hxu__hit(ui, x, y);
    if (!from_replay) hxu__rec_wheel(ui, target, x, y, dx, dy, mods);
    if (blocked(target)) return;
    hxu_pointer p = make_ptr(ui, x, y, 0, mods);
    p.wheel_x = dx; p.wheel_y = dy;
    hxu_emit(target, HXU_EV_WHEEL, &p, sizeof p);
}

static hxu_surface *key_target(hxu *ui) {
    return ui->focus ? ui->focus : ui->root;
}

void hxu__key(hxu *ui, hxu_evt type, uint32_t key, uint32_t sc, uint16_t mods, int repeat, int from_replay) {
    if (!from_replay && hxu__rec_input(ui, type)) return;
    if (!from_replay) hxu__rec_key(ui, type, key, sc, mods, repeat);
    hxu_surface *t = key_target(ui);
    if (blocked(t)) return;
    hxu_key k = { key, sc, mods, (uint8_t)(repeat != 0) };
    hxu_emit(t, type, &k, sizeof k);
}

void hxu__text(hxu *ui, const char *utf8, int from_replay) {
    if (!utf8 || !*utf8) return;
    if (!from_replay && hxu__rec_input(ui, HXU_EV_TEXT)) return;
    if (!from_replay) hxu__rec_text(ui, utf8);
    hxu_surface *t = key_target(ui);
    if (blocked(t)) return;
    hxu_text tx;
    memset(&tx, 0, sizeof tx);
    for (int i = 0; i < 7 && utf8[i]; i++) tx.utf8[i] = utf8[i];
    hxu_emit(t, HXU_EV_TEXT, &tx, sizeof tx);
}

/* the first name of a key is the one hxu_key_name gives */
static const struct { const char *n; uint32_t k; } KEY_NAMES[] = {
    { "enter", HXU_KEY_ENTER }, { "return", HXU_KEY_ENTER }, { "tab", HXU_KEY_TAB }, { "esc", HXU_KEY_ESCAPE },
    { "escape", HXU_KEY_ESCAPE }, { "backspace", HXU_KEY_BACKSPACE }, { "delete", HXU_KEY_DELETE },
    { "del", HXU_KEY_DELETE }, { "space", HXU_KEY_SPACE }, { "left", HXU_KEY_LEFT }, { "right", HXU_KEY_RIGHT },
    { "up", HXU_KEY_UP }, { "down", HXU_KEY_DOWN }, { "home", HXU_KEY_HOME }, { "end", HXU_KEY_END },
    { "pageup", HXU_KEY_PAGE_UP }, { "pagedown", HXU_KEY_PAGE_DOWN }, { "insert", HXU_KEY_INSERT },
    { "plus", '+' }, { "minus", '-' },
    { "back", HXU_KEY_BACK }, { "menu", HXU_KEY_MENU }, { "homepage", HXU_KEY_HOMEPAGE }, { "info", HXU_KEY_INFO },
    { "power", HXU_KEY_POWER }, { "playpause", HXU_KEY_PLAY_PAUSE }, { "play", HXU_KEY_PLAY }, { "pause", HXU_KEY_PAUSE },
    { "stop", HXU_KEY_STOP }, { "next", HXU_KEY_NEXT }, { "previous", HXU_KEY_PREVIOUS }, { "rewind", HXU_KEY_REWIND },
    { "forward", HXU_KEY_FORWARD }, { "volumeup", HXU_KEY_VOLUME_UP }, { "volumedown", HXU_KEY_VOLUME_DOWN },
    { "mute", HXU_KEY_MUTE },
    { "shift", HXU_KEY_SHIFT }, { "ctrl", HXU_KEY_CTRL }, { "alt", HXU_KEY_ALT }, { "super", HXU_KEY_SUPER },
};
static const char *const F_NAMES[12] = { "f1", "f2", "f3", "f4", "f5", "f6", "f7", "f8", "f9", "f10", "f11", "f12" };

uint32_t hxu_key_named(const char *name) {
    for (size_t k = 0; k < sizeof KEY_NAMES / sizeof KEY_NAMES[0]; k++)
        if (hxu__streq(name, KEY_NAMES[k].n)) return KEY_NAMES[k].k;
    for (uint32_t f = 0; f < 12; f++)
        if (hxu__streq(name, F_NAMES[f])) return HXU_KEY_F1 + f;
    if ((unsigned char)name[0] > ' ' && (unsigned char)name[0] < 127 && !name[1])
        return (uint32_t)(name[0] >= 'A' && name[0] <= 'Z' ? name[0] - 'A' + 'a' : name[0]);
    return 0;
}

const char *hxu_key_name(uint32_t key) {
    for (size_t k = 0; k < sizeof KEY_NAMES / sizeof KEY_NAMES[0]; k++)
        if (KEY_NAMES[k].k == key) return KEY_NAMES[k].n;
    if (key >= HXU_KEY_F1 && key < HXU_KEY_F1 + 12) return F_NAMES[key - HXU_KEY_F1];
    return NULL;
}

void hxu_feed_pointer(hxu *ui, hxu_evt type, float x, float y, int button, uint16_t mods) {
    hxu__pointer_px(ui, type, x, y, button, mods, 0);
}
void hxu_feed_wheel(hxu *ui, float x, float y, int32_t dx, int32_t dy, uint16_t mods) {
    hxu__wheel_px(ui, x, y, dx, dy, mods, 0);
}
void hxu_feed_key(hxu *ui, hxu_evt type, uint32_t key, uint32_t sc, uint16_t mods, int repeat) {
    hxu__key(ui, type, key, sc, mods, repeat, 0);
}
void hxu_feed_text(hxu *ui, const char *utf8) { hxu__text(ui, utf8, 0); }

void hxu_feed_resize(hxu *ui, int w, int h) {
    if (w == ui->w_px && h == ui->h_px) return;
    ui->w_px = w; ui->h_px = h;
    ui->layout_dirty = 1; ui->dirty = 1;
}

static void dirty_all(hxu_surface *s) {
    s->dirty = 1;
    for (hxu_surface *c = s->first; c; c = c->next) dirty_all(c);
}

void hxu_feed_dpi(hxu *ui, float dpi) {
    if (!(dpi > 0) || dpi == ui->dpi) return;
    ui->dpi = dpi;
    ui->ppu = dpi / 96.0f / (float)(1 << HXU_GRAIN);
    ui->layout_dirty = 1; ui->dirty = 1;
    dirty_all(ui->root);
    send_only(ui->root, HXU_EV_DPI, &dpi, sizeof dpi);
}

/* ---- drawing ------------------------------------------------------------------- */

typedef struct {
    float     ax, ay, m;       /* target px = (window px - a) * m */
    float     alpha;
    hxu_color tint;
    int       gray;
    int       clip[4], has_clip;
} rctx;

static hxu_color mul_color(hxu_color a, hxu_color b) {
    uint32_t r = 0;
    for (int sh = 0; sh < 32; sh += 8)
        r |= ((((a >> sh) & 255) * ((b >> sh) & 255) + 127) / 255) << sh;
    return r;
}

static void premul_rgba(const hxu_canvas *c, hxu_color col, float o[4]) {
    col = mul_color(col, c->tint);
    float a = (float)(col >> 24) / 255.0f * c->alpha;
    o[0] = (float)((col >> 16) & 255) / 255.0f * a;
    o[1] = (float)((col >> 8) & 255) / 255.0f * a;
    o[2] = (float)(col & 255) / 255.0f * a;
    o[3] = a;
}

float hxu__scale(const hxu_canvas *c) {
    return c->turned ? c->sc * sqrtf(c->ta * c->ta + c->tb * c->tb) : c->sc;
}

void hxu__to_px(const hxu_canvas *c, float x, float y, float *px, float *py) {
    if (c->turned) {
        float tx = c->ta * x - c->tb * y + c->tx;
        y = c->tb * x + c->ta * y + c->ty;
        x = tx;
    }
    *px = c->ox + x * c->sc;
    *py = c->oy + y * c->sc;
}

/* a quad built in unturned target px, moved, scaled and turned by the canvas's turn */
void hxu__turn_quad(const hxu_canvas *c, hxu_quad *q) {
    if (!c->turned || !(c->sc > 0)) return;
    float cx = (q->x0 + q->x1) * 0.5f, cy = (q->y0 + q->y1) * 0.5f;
    float hx = (q->x1 - q->x0) * 0.5f, hy = (q->y1 - q->y0) * 0.5f;
    hxu__to_px(c, (cx - c->ox) / c->sc, (cy - c->oy) / c->sc, &cx, &cy);
    float k = sqrtf(c->ta * c->ta + c->tb * c->tb), ca = c->ta / k, sa = c->tb / k;
    hx *= k; hy *= k;
    q->x0 = cx - hx; q->x1 = cx + hx; q->y0 = cy - hy; q->y1 = cy + hy;
    q->radius *= k; q->stroke *= k; q->feather *= k; q->arc_r *= k; q->arc_w *= k;
    float qc = q->cs, qs = q->sn;
    if (qc == 0 && qs == 0) qc = 1;
    q->cs = qc * ca - qs * sa;
    q->sn = qs * ca + qc * sa;
}

/* the colour (and the canvas's gradient), premultiplied, tinted and faded */
void hxu__paint(const hxu_canvas *c, hxu_color col, hxu_quad *q) {
    float o[4];
    q->gray = c->gray;
    const hxu_gradient *g = c->grad;
    if (!g || (g->kind != HXU_LINEAR && g->kind != HXU_RADIAL)) {
        premul_rgba(c, col, o);
        q->r = o[0]; q->g = o[1]; q->b = o[2]; q->a = o[3];
        q->grad.kind = 0;
        return;
    }
    premul_rgba(c, mul_color(g->from, col), o);
    q->r = o[0]; q->g = o[1]; q->b = o[2]; q->a = o[3];
    premul_rgba(c, mul_color(g->to, col), o);
    q->grad.r2 = o[0]; q->grad.g2 = o[1]; q->grad.b2 = o[2]; q->grad.a2 = o[3];
    q->grad.kind = g->kind;
    hxu__to_px(c, (float)g->x0, (float)g->y0, &q->grad.x0, &q->grad.y0);
    if (g->kind == HXU_LINEAR) hxu__to_px(c, (float)g->x1, (float)g->y1, &q->grad.x1, &q->grad.y1);
    else { q->grad.x1 = (float)g->r * hxu__scale(c); q->grad.y1 = 0; }
}

static void premult(const hxu_canvas *c, hxu_color col, hxu_quad *q) {
    float o[4];
    premul_rgba(c, col, o);
    q->r = o[0]; q->g = o[1]; q->b = o[2]; q->a = o[3];
    q->gray = c->gray;
}

static int seen(const hxu_quad *q) { return q->a > 0 || (q->grad.kind && q->grad.a2 > 0); }

static void rect_px(const hxu_canvas *c, hxu_rect r, hxu_quad *q) {
    q->x0 = c->ox + (float)r.x * c->sc;
    q->y0 = c->oy + (float)r.y * c->sc;
    q->x1 = q->x0 + (float)r.w * c->sc;
    q->y1 = q->y0 + (float)r.h * c->sc;
}

static void shape_q(hxu_canvas *c, hxu_rect r, hxu_unit radius, hxu_unit width, hxu_color col, int kind, hxu_unit feather) {
    if (!c->ui->gfx || r.w <= 0 || r.h <= 0) return;
    hxu_quad q;
    memset(&q, 0, sizeof q);
    rect_px(c, r, &q);
    float rad = (float)radius * c->sc, half = (q.x1 - q.x0 < q.y1 - q.y0 ? q.x1 - q.x0 : q.y1 - q.y0) * 0.5f;
    q.radius = rad < 0 ? 0 : rad > half ? half : rad;
    q.stroke = width > 0 ? (float)width * c->sc : 0;
    q.feather = feather > 0 ? (float)feather * c->sc : 0;
    q.shape = kind;
    hxu__paint(c, col, &q);
    if (!seen(&q)) return;
    hxu__turn_quad(c, &q);
    c->ui->gfx->quad(c->ui, &q);
}

static void shape(hxu_canvas *c, hxu_rect r, hxu_unit radius, hxu_unit width, hxu_color col) {
    shape_q(c, r, radius, width, col, HXU_SHAPE_RECT, 0);
}

void hxu_fill(hxu_canvas *c, hxu_rect r, hxu_unit radius, hxu_color col) { shape(c, r, radius, 0, col); }

void hxu_stroke(hxu_canvas *c, hxu_rect r, hxu_unit radius, hxu_unit width, hxu_color col) {
    if (width > 0) shape(c, r, radius, width, col);
}

void hxu_fill_ellipse(hxu_canvas *c, hxu_rect r, hxu_color col) { shape_q(c, r, 0, 0, col, HXU_SHAPE_ELLIPSE, 0); }

void hxu_stroke_ellipse(hxu_canvas *c, hxu_rect r, hxu_unit width, hxu_color col) {
    if (width > 0) shape_q(c, r, 0, width, col, HXU_SHAPE_ELLIPSE, 0);
}

void hxu_shadow(hxu_canvas *c, hxu_rect r, hxu_unit radius, hxu_unit blur, hxu_color col) {
    shape_q(c, r, radius, 0, col, HXU_SHAPE_RECT, blur > 0 ? blur : 1);
}

static float turn_angle(const hxu_canvas *c) { return c->turned ? atan2f(c->tb, c->ta) : 0.0f; }

void hxu_line(hxu_canvas *c, hxu_unit x0, hxu_unit y0, hxu_unit x1, hxu_unit y1, hxu_unit width, int cap, hxu_color col) {
    if (!c->ui->gfx || width <= 0) return;
    float ax, ay, bx, by, s = hxu__scale(c);
    hxu__to_px(c, (float)x0, (float)y0, &ax, &ay);
    hxu__to_px(c, (float)x1, (float)y1, &bx, &by);
    float dx = bx - ax, dy = by - ay, len = sqrtf(dx * dx + dy * dy), w = (float)width * s;
    if (len < 1e-4f && cap == HXU_CAP_BUTT) return;
    hxu_quad q;
    memset(&q, 0, sizeof q);
    float hl = len * 0.5f + (cap == HXU_CAP_BUTT ? 0.0f : w * 0.5f), cx = (ax + bx) * 0.5f, cy = (ay + by) * 0.5f;
    q.x0 = cx - hl; q.x1 = cx + hl; q.y0 = cy - w * 0.5f; q.y1 = cy + w * 0.5f;
    q.radius = cap == HXU_CAP_ROUND ? w * 0.5f : 0;
    if (len >= 1e-4f) { q.cs = dx / len; q.sn = dy / len; }
    hxu__paint(c, col, &q);
    if (seen(&q)) c->ui->gfx->quad(c->ui, &q);
}

void hxu_arc(hxu_canvas *c, hxu_unit cx, hxu_unit cy, hxu_unit r, float a0, float sweep, hxu_unit width, int cap, hxu_color col) {
    if (!c->ui->gfx || width <= 0 || r <= 0 || sweep == 0) return;
    if (fabsf(sweep) >= 6.2831853f) {                        /* the whole circle: a ring */
        hxu_rect e = { cx - r - width / 2, cy - r - width / 2, 2 * r + width, 2 * r + width };
        hxu_stroke_ellipse(c, e, width, col);
        return;
    }
    float px, py, s = hxu__scale(c);
    hxu__to_px(c, (float)cx, (float)cy, &px, &py);
    hxu_quad q;
    memset(&q, 0, sizeof q);
    q.shape = HXU_SHAPE_ARC;
    q.arc_r = (float)r * s;
    q.arc_w = (float)width * s * 0.5f;
    float h = fabsf(sweep) * 0.5f, ext = q.arc_r + q.arc_w;
    q.arc_s = sinf(h); q.arc_c = cosf(h);
    q.arc_round = cap == HXU_CAP_ROUND;
    float mid = a0 + sweep * 0.5f + turn_angle(c) - 1.5707963f;   /* the arc's middle along the quad's +y */
    q.cs = cosf(mid); q.sn = sinf(mid);
    q.x0 = px - ext; q.x1 = px + ext; q.y0 = py - ext; q.y1 = py + ext;
    hxu__paint(c, col, &q);
    if (seen(&q)) c->ui->gfx->quad(c->ui, &q);
}

void hxu_canvas_gradient(hxu_canvas *c, const hxu_gradient *g) { c->grad = g; }

void hxu_canvas_turn(hxu_canvas *c, hxu_unit x, hxu_unit y, float angle, float scale) {
    float fx = (float)x, fy = (float)y, a = scale * cosf(angle), b = scale * sinf(angle);
    float mx = fx - a * fx + b * fy, my = fy - b * fx - a * fy;       /* about (x, y) */
    float ta = 1, tb = 0, tx = 0, ty = 0;
    if (c->turned) { ta = c->ta; tb = c->tb; tx = c->tx; ty = c->ty; }
    c->ta = ta * a - tb * b;
    c->tb = ta * b + tb * a;
    c->tx = ta * mx - tb * my + tx;
    c->ty = tb * mx + ta * my + ty;
    c->turned = 1;
}

void hxu_canvas_unturn(hxu_canvas *c) { c->turned = 0; }

void hxu_draw_image(hxu_canvas *c, hxu_image *img, hxu_rect r, hxu_color tint) {
    if (img) hxu_draw_image_part(c, img, r, 0, 0, img->w, img->h, tint);
}

void hxu_draw_image_part(hxu_canvas *c, hxu_image *img, hxu_rect r, int sx, int sy, int sw, int sh, hxu_color tint) {
    if (!img || !img->tex || r.w <= 0 || r.h <= 0 || sw <= 0 || sh <= 0) return;
    hxu_quad q;
    memset(&q, 0, sizeof q);
    rect_px(c, r, &q);
    q.img = img->tex;
    q.u0 = (float)sx / (float)img->w;
    q.v0 = (float)sy / (float)img->h;
    q.u1 = (float)(sx + sw) / (float)img->w;
    q.v1 = (float)(sy + sh) / (float)img->h;
    premult(c, tint ? tint : 0xFFFFFFFFu, &q);
    hxu__turn_quad(c, &q);
    if (q.a > 0) c->ui->gfx->quad(c->ui, &q);
}

hxu_surface *hxu_canvas_surface(const hxu_canvas *c) { return c->s; }

hxu_image *hxu_image_new(hxu *ui, int w, int h, const uint32_t *argb) {
    if (w <= 0 || h <= 0 || !ui->gfx) return NULL;
    hxu_image *img = zalloc(sizeof *img);
    if (!img) return NULL;
    img->ui = ui; img->w = w; img->h = h;
    img->tex = ui->gfx->image_new(ui, w, h, argb);
    if (!img->tex) { HXU_FREE(img); return NULL; }
    return img;
}

int hxu_image_update(hxu_image *img, int x, int y, int w, int h, const void *rgba, int stride) {
    if (!img || img->yuv || !rgba || w <= 0 || h <= 0 || x < 0 || y < 0 || x + w > img->w || y + h > img->h) return -1;
    if (!stride) stride = w * 4;
    if (stride < w * 4 || !img->ui->gfx->image_update) return -1;
    img->ui->gfx->image_update(img->ui, img->tex, x, y, w, h, rgba, stride);
    return 0;
}

hxu_image *hxu_image_new_yuv(hxu *ui, int w, int h, int colorspace) {
    if (w <= 0 || h <= 0 || !ui->gfx || !ui->gfx->yuv_new) return NULL;
    hxu_image *img = zalloc(sizeof *img);
    if (!img) return NULL;
    img->ui = ui; img->w = w; img->h = h; img->yuv = 1;
    img->tex = ui->gfx->yuv_new(ui, w, h, colorspace);
    if (!img->tex) { HXU_FREE(img); return NULL; }
    return img;
}

int hxu_image_update_yuv(hxu_image *img, const uint8_t *y, int ys, const uint8_t *u, int us, const uint8_t *v, int vs) {
    if (!img || !img->yuv || !y || !u || !v) return -1;
    int cw = (img->w + 1) / 2;
    if (!ys) ys = img->w;
    if (!us) us = cw;
    if (!vs) vs = cw;
    if (ys < img->w || us < cw || vs < cw) return -1;
    const uint8_t *pl[3] = { y, u, v };
    const int st[3] = { ys, us, vs };
    img->ui->gfx->yuv_update(img->ui, img->tex, pl, st);
    return 0;
}

int hxu_gpu_pictures(hxu *ui) {
    if (!ui || !ui->gfx || !ui->gfx->yuv_gpu || !ui->plat->gpu_types || !ui->plat->gpu_bind) return 0;
    return ui->plat->gpu_types(ui);
}

int hxu_image_update_gpu(hxu_image *img, hxu_gpu_picture *p) {
    if (!p) return -1;
    if (!img || !img->yuv || !(hxu_gpu_pictures(img->ui) & p->type)) {
        if (p->release) p->release(p);
        return -1;
    }
    return img->ui->gfx->yuv_gpu(img->ui, img->tex, p);
}

void hxu_image_size(const hxu_image *img, int *w, int *h) {
    if (w) *w = img ? img->w : 0;
    if (h) *h = img ? img->h : 0;
}

void hxu_image_free(hxu_image *img) {
    if (!img) return;
    if (img->tex) img->ui->gfx->image_free(img->ui, img->tex);
    HXU_FREE(img);
}

/* The walk. A cached surface draws itself and its children into its own
 * texture (at its resolution before its visual scale, so a scale
 * animation doesn't redraw it), then is composited as an image with its
 * alpha, tint and gray. */

static void draw_surface(hxu *ui, hxu_surface *s, const rctx *pc);

static void set_scissor(hxu *ui, const rctx *c) {
    ui->gfx->scissor(ui, c->has_clip ? c->clip : NULL);
}

static void draw_content(hxu *ui, hxu_surface *s, const rctx *ctx) {
    hxu_canvas cv = { .ui = ui, .s = s, .ox = (s->ox - ctx->ax) * ctx->m, .oy = (s->oy - ctx->ay) * ctx->m,
                      .sc = s->s * ctx->m, .alpha = ctx->alpha, .tint = ctx->tint, .gray = ctx->gray ? 1.0f : 0.0f };
    if (s->draw) s->draw(s, &cv);
    if (!s->first) return;
    rctx cc = *ctx;
    if (s->flags & HXU_CLIP) {
        int x0 = (int)(cv.ox + 0.5f), y0 = (int)(cv.oy + 0.5f);
        int x1 = (int)(cv.ox + (float)s->cw * cv.sc + 0.5f), y1 = (int)(cv.oy + (float)s->ch * cv.sc + 0.5f);
        if (cc.has_clip) {
            if (x0 < cc.clip[0]) x0 = cc.clip[0];
            if (y0 < cc.clip[1]) y0 = cc.clip[1];
            if (x1 > cc.clip[0] + cc.clip[2]) x1 = cc.clip[0] + cc.clip[2];
            if (y1 > cc.clip[1] + cc.clip[3]) y1 = cc.clip[1] + cc.clip[3];
        }
        if (x1 <= x0 || y1 <= y0) return;
        cc.clip[0] = x0; cc.clip[1] = y0; cc.clip[2] = x1 - x0; cc.clip[3] = y1 - y0;
        cc.has_clip = 1;
        set_scissor(ui, &cc);
    }
    for (hxu_surface *c = s->first; c; c = c->next) draw_surface(ui, c, &cc);
    if (s->flags & HXU_CLIP) set_scissor(ui, ctx);
}

static void draw_surface(hxu *ui, hxu_surface *s, const rctx *pc) {
    if (s->flags & HXU_HIDDEN) return;
    rctx c = *pc;
    c.alpha *= s->vis.alpha;
    if (c.alpha <= 0.002f) return;
    c.tint = mul_color(c.tint, s->vis.tint);
    c.gray |= (s->flags & HXU_GRAYED) != 0;

    if ((s->flags & HXU_CACHE) && ui->gfx->target_new) {
        int w = (int)((float)s->cw * s->fs + 0.999f), h = (int)((float)s->ch * s->fs + 0.999f);
        if (w <= 0 || h <= 0) return;
        if (!s->cache || w != s->cache_w || h != s->cache_h) {
            if (s->cache) ui->gfx->target_free(ui, s->cache);
            s->cache = ui->gfx->target_new(ui, w, h);
            s->cache_w = w; s->cache_h = h;
            s->dirty = 1;
        }
        if (s->cache) {
            if (s->dirty) {
                rctx in = { s->ox, s->oy, s->fs / s->s, 1.0f, 0xFFFFFFFFu, 0, { 0, 0, 0, 0 }, 0 };
                ui->gfx->target_begin(ui, s->cache);
                draw_content(ui, s, &in);
                ui->gfx->target_end(ui);
                set_scissor(ui, pc);
                s->dirty = 0;
            }
            hxu_canvas cv = { .ui = ui, .s = s, .ox = (s->ox - c.ax) * c.m, .oy = (s->oy - c.ay) * c.m,
                              .sc = s->s * c.m, .alpha = c.alpha, .tint = c.tint, .gray = c.gray ? 1.0f : 0.0f };
            hxu_quad q;
            memset(&q, 0, sizeof q);
            q.x0 = cv.ox; q.y0 = cv.oy;
            q.x1 = cv.ox + (float)s->cw * cv.sc; q.y1 = cv.oy + (float)s->ch * cv.sc;
            q.img = ui->gfx->target_image(s->cache);
            q.u1 = q.v1 = 1;
            premult(&cv, 0xFFFFFFFFu, &q);
            ui->gfx->quad(ui, &q);
            return;
        }
    }
    draw_content(ui, s, &c);
}

static void render(hxu *ui) {
    rctx c = { 0, 0, 1, 1, 0xFFFFFFFFu, 0, { 0, 0, 0, 0 }, 0 };
    ui->gfx->begin(ui, ui->w_px, ui->h_px, ui->desc.background);
    ui->gfx->scissor(ui, NULL);
    draw_content(ui, ui->root, &c);
    hxu__rec_draw(ui);
    ui->gfx->end(ui);
}

/* ---- hxu_post ----------------------------------------------------------------- */

int hxu_post(hxu *ui, void (*fn)(hxu *, void *), void *arg) {
    if (!fn) return -1;
    while (atomic_flag_test_and_set_explicit(&ui->qlock, memory_order_acquire)) ;
    uint32_t t = atomic_load_explicit(&ui->qtail, memory_order_relaxed);
    uint32_t h = atomic_load_explicit(&ui->qhead, memory_order_acquire);
    int r = -1;
    if (t - h <= ui->qmask) {
        ui->q[t & ui->qmask].fn = fn;
        ui->q[t & ui->qmask].arg = arg;
        atomic_store_explicit(&ui->qtail, t + 1, memory_order_release);
        r = 0;
    }
    atomic_flag_clear_explicit(&ui->qlock, memory_order_release);
    if (!r) ui->plat->wake(ui);
    return r;
}

static int posts_waiting(hxu *ui) {
    return atomic_load_explicit(&ui->qtail, memory_order_acquire) !=
           atomic_load_explicit(&ui->qhead, memory_order_relaxed);
}

static void drain(hxu *ui) {
    uint32_t h = atomic_load_explicit(&ui->qhead, memory_order_relaxed);
    uint32_t t = atomic_load_explicit(&ui->qtail, memory_order_acquire);
    while (h != t) {
        hxu_post_t p = ui->q[h & ui->qmask];
        h++;
        atomic_store_explicit(&ui->qhead, h, memory_order_release);   /* free the slot before running it */
        p.fn(ui, p.arg);
    }
}

void hxu_lock(hxu *ui) { ui->plat->lock(ui); }
void hxu_unlock(hxu *ui) { ui->plat->unlock(ui); }

/* ---- the loop ------------------------------------------------------------------ */

static int frame_wanted(hxu_surface *s) {
    if (s->flags & HXU_HIDDEN) return 0;
    if (s->flags & HXU_FRAME) return 1;
    for (hxu_surface *c = s->first; c; c = c->next) if (frame_wanted(c)) return 1;
    return 0;
}

static void send_frames(hxu_surface *s, hxu_frame *f) {
    if (s->flags & HXU_HIDDEN) return;
    for (hxu_surface *c = s->first; c; c = c->next) send_frames(c, f);
    if (s->flags & HXU_FRAME) send_only(s, HXU_EV_FRAME, f, sizeof *f);
}

/* ms until the hxu_wake_at time, rounded up, no more than cap (-1: no cap) */
static int wake_ms(hxu *ui, int cap) {
    if (!ui->wake_at) return cap;
    uint64_t now = ui->plat->now_us() - ui->t0;
    if (ui->wake_at <= now) return 0;
    uint64_t ms = (ui->wake_at - now + 999) / 1000;
    if (cap >= 0 && ms > (uint64_t)cap) return cap;
    return ms > 0x7FFFFFFF ? 0x7FFFFFFF : (int)ms;
}

static void wake_due(hxu *ui) {
    if (!ui->wake_at || ui->plat->now_us() - ui->t0 < ui->wake_at) return;
    uint64_t t = ui->wake_at;
    ui->wake_at = 0;                       /* the handler may ask for the next one */
    send_only(ui->root, HXU_EV_WAKE, &t, sizeof t);
}

void hxu_wake_at(hxu *ui, uint64_t time_us) {
    if (!time_us) time_us = 1;             /* 0 means none */
    if (!ui->wake_at || time_us < ui->wake_at) ui->wake_at = time_us;
}

int hxu_step(hxu *ui, int wait) {
    if (ui->quitting) return 0;
    int anim = frame_wanted(ui->root) || hxu_replaying(ui);
    if (wait && !ui->dirty && !ui->layout_dirty && !anim && !posts_waiting(ui)) {
        int ms = wake_ms(ui, -1);
        if (ms) {
            ui->plat->unlock(ui);
            ui->plat->wait(ui, ms);
            ui->plat->lock(ui);
        }
    }
    ui->plat->pump(ui);
    hxu__rec_tick(ui);
    drain(ui);
    wake_due(ui);
    uint64_t now = ui->plat->now_us();
    if (anim) {
        hxu_frame f = { ui->frame, (uint32_t)(now - ui->last_us), now - ui->t0 };
        send_frames(ui->root, &f);
    }
    ui->last_us = now;
    hxu__layout(ui);
    if (ui->dirty) {
        ui->dirty = 0;
        render(ui);
        ui->plat->unlock(ui);
        ui->plat->present(ui);
        ui->plat->lock(ui);
    } else if (wait && anim) {             /* nothing to draw, but time must pass */
        ui->plat->unlock(ui);
        ui->plat->wait(ui, wake_ms(ui, 16));
        ui->plat->lock(ui);
    }
    ui->frame++;
    bury(ui);
    return !ui->quitting;
}

/* a frame now, from inside the platform's pump but outside any handler: for
   systems that hold the thread in their own loop while the user drags a frame */
void hxu__redraw(hxu *ui) {
    hxu__layout(ui);
    ui->dirty = 0;
    render(ui);
    ui->plat->unlock(ui);
    ui->plat->present(ui);
    ui->plat->lock(ui);
}

int hxu_run(hxu *ui) {
    while (hxu_step(ui, 1)) ;
    return ui->quit_code;
}

void hxu_quit(hxu *ui, int code) {
    ui->quitting = 1;
    ui->quit_code = code;
    ui->plat->wake(ui);
}

void hxu__request_close(hxu *ui) {
    if (!hxu_emit(ui->root, HXU_EV_CLOSE, NULL, 0)) hxu_quit(ui, 0);
}

int hxu_screenshot(hxu *ui, uint32_t *argb) {
    if (!ui->gfx || !ui->gfx->read || !argb) return -1;
    hxu__layout(ui);
    render(ui);
    ui->dirty = 1;                        /* the next step still presents a fresh frame */
    return ui->gfx->read(ui, argb);
}

/* ---- cursor and clipboard ---------------------------------------------------- */

void hxu_set_cursor(hxu *ui, int shape) {
    if (shape < 0 || shape >= HXU_CURSOR_COUNT || shape == ui->cursor) return;
    ui->cursor = shape;
    if (ui->plat->cursor) ui->plat->cursor(ui, shape);
}

void hxu_free(void *p) { HXU_FREE(p); }

int hxu_clipboard_set(hxu *ui, const char *utf8, int bytes) {
    if (!utf8) { utf8 = ""; bytes = 0; }
    size_t n = bytes < 0 ? hxu__strlen(utf8) : (size_t)bytes;
    if (ui->plat->clip_set) return ui->plat->clip_set(ui, utf8, n);
    char *c = HXU_MALLOC(n + 1);
    if (!c) return -1;
    memcpy(c, utf8, n);
    c[n] = 0;
    HXU_FREE(ui->clip);
    ui->clip = c; ui->nclip = n;
    return 0;
}

char *hxu_clipboard_get(hxu *ui, size_t *bytes) {
    if (bytes) *bytes = 0;
    if (ui->plat->clip_get) return ui->plat->clip_get(ui, bytes);
    if (!ui->clip) return NULL;
    char *c = HXU_MALLOC(ui->nclip + 1);
    if (!c) return NULL;
    memcpy(c, ui->clip, ui->nclip + 1);
    if (bytes) *bytes = ui->nclip;
    return c;
}

uintptr_t hxu_window_handle(hxu *ui) { return ui && ui->plat->handle ? ui->plat->handle(ui) : 0; }

void hxu_size_px(const hxu *ui, int *w, int *h) { if (w) *w = ui->w_px; if (h) *h = ui->h_px; }

float hxu_dpi(const hxu *ui) { return ui->dpi; }
float hxu_px_per_unit(const hxu *ui) { return ui->ppu; }
uint32_t hxu_frame_count(const hxu *ui) { return ui->frame; }
uint64_t hxu_time_us(const hxu *ui) { return ui->plat->now_us() - ui->t0; }

void hxu_window_title(hxu *ui, const char *t) { if (ui->plat->title) ui->plat->title(ui, t); }
int hxu_screen_power(hxu *ui, int on) { return ui && ui->plat->screen ? ui->plat->screen(ui, on) : -1; }
void hxu_window_begin_move(hxu *ui) { if (ui->plat->begin_move) ui->plat->begin_move(ui); }
void hxu_window_begin_resize(hxu *ui, int edges) { if (ui->plat->begin_resize) ui->plat->begin_resize(ui, edges); }

hxu *hxu_open(const hxu_desc *d) {
    hxu *ui = zalloc(sizeof *ui);
    if (!ui) return NULL;
    ui->desc = *d;
    ui->desc.title = NULL;                 /* not kept */
    ui->plat = &hxu_platform;
    ui->maxnames = d->max_events ? d->max_events : 256;
    uint32_t q = d->queue ? d->queue : 256;
    if (q & (q - 1)) { HXU_FREE(ui); return NULL; }
    ui->names = zalloc(sizeof(char *) * ui->maxnames);
    ui->q = zalloc(sizeof(hxu_post_t) * q);
    ui->qmask = q - 1;
    atomic_flag_clear(&ui->qlock);
    ui->root = alloc_surface(ui, &(hxu_surface_desc){ .anchor = HXU_STRETCH });
    if (!ui->names || !ui->q || !ui->root) goto fail;
    if (ui->plat->open(ui, d)) { ui->plat->close(ui); goto fail; }
    if (!(ui->dpi > 0)) ui->dpi = 96;
    ui->ppu = ui->dpi / 96.0f / (float)(1 << HXU_GRAIN);
    ui->plat->lock(ui);
    ui->owner = ui->plat->self();
    ui->t0 = ui->last_us = ui->plat->now_us();
    ui->layout_dirty = ui->dirty = 1;
    hxu__layout(ui);
    return ui;
fail:
    if (ui->root) HXU_FREE(ui->root);
    HXU_FREE(ui->names);
    HXU_FREE(ui->q);
    HXU_FREE(ui);
    return NULL;
}

void hxu_close(hxu *ui) {
    if (!ui) return;
    if (ui->audio_close) ui->audio_close(ui);  /* the sound stops first */
    bury(ui);
    destroy(ui->root);                     /* and everything under it */
    hxu__rec_free(ui);
    hxu__text_free(ui);
    hxu__path_free(ui);
    HXU_FREE(ui->clip);
    for (uint32_t i = 0; i < ui->nnames; i++) HXU_FREE(ui->names[i]);
    HXU_FREE(ui->names);
    HXU_FREE(ui->q);
    ui->plat->unlock(ui);
    ui->plat->close(ui);
    HXU_FREE(ui);
}
