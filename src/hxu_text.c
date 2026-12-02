/* ============================================================
 *  hxu_text.c -- fonts, the glyph atlas, drawing and measuring text.
 *
 *  Outlines come from stb_truetype (src/third_party, public domain /
 *  MIT). A glyph is drawn the first time it's needed at a size and a
 *  quarter-pixel offset, into one coverage texture packed in shelves.
 *  When that texture is full it's cleared and glyphs are drawn again as
 *  they come; nothing else is ever evicted.
 *
 *  Sizes are em sizes. Measuring works in units and doesn't depend on
 *  the DPI (stb_truetype doesn't hint, so advances scale linearly).
 *  Drawn glyphs are rasterised at the em size in pixels rounded to half a
 *  pixel and the quad takes up the rest, so an animated scale doesn't
 *  fill the atlas with sizes.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxu_internal.h"

#include <string.h>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_malloc(x, u) ((void)(u), HXU_MALLOC(x))
#define STBTT_free(x, u)   ((void)(u), HXU_FREE(x))
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wconversion"
#endif
#include "third_party/stb_truetype.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

struct hxu_font {
    hxu           *ui;
    stbtt_fontinfo info;
    float          em;          /* 1 / units per em */
    int            ascent, descent, gap;
    hxu_font      *next;        /* the fallback */
};

typedef struct {
    const hxu_font *font;
    int      glyph;
    uint16_t size2;              /* em px * 2 */
    uint8_t  sub;                /* quarter-pixel offset 0..3 */
    uint8_t  used;
    uint16_t x, y, w, h;         /* in the atlas */
    int16_t  ox, oy;             /* bitmap offset from the pen, px */
} slot;

#define SLOTS 4096               /* a power of two; the atlas fills long before */

typedef struct {
    void    *mask;
    int      side;
    int      sx, sy, row;        /* the shelf packer */
    slot     tab[SLOTS];
    uint8_t *scratch;
    size_t   scratch_n;
} cache;

static cache *cache_of(hxu *ui) {
    if (ui->text) return ui->text;
    if (!ui->gfx || !ui->gfx->mask_new) return NULL;
    cache *c = HXU_MALLOC(sizeof *c);
    if (!c) return NULL;
    memset(c, 0, sizeof *c);
    uint32_t side = ui->desc.glyph_atlas ? ui->desc.glyph_atlas : 512;
    if (side & (side - 1) || side < 64) side = 512;
    c->side = (int)side;
    if (!(c->mask = ui->gfx->mask_new(ui, c->side, c->side))) { HXU_FREE(c); return NULL; }
    ui->text = c;
    return c;
}

void hxu__text_free(hxu *ui) {
    cache *c = ui->text;
    if (!c) return;
    if (c->mask) ui->gfx->mask_free(ui, c->mask);
    HXU_FREE(c->scratch);
    HXU_FREE(c);
    ui->text = NULL;
}

static void clear_atlas(hxu *ui, void *c);

/* ---- fonts --------------------------------------------------------------------- */

hxu_font *hxu_font_new(hxu *ui, const void *ttf, size_t size, int index) {
    if (!ttf || size < 12) return NULL;
    const unsigned char *d = ttf;
    int off = stbtt_GetFontOffsetForIndex(d, index);
    if (off < 0 || (size_t)off >= size) return NULL;
    hxu_font *f = HXU_MALLOC(sizeof *f);
    if (!f) return NULL;
    memset(f, 0, sizeof *f);
    if (!stbtt_InitFont(&f->info, d, off)) { HXU_FREE(f); return NULL; }
    f->ui = ui;
    f->em = stbtt_ScaleForMappingEmToPixels(&f->info, 1.0f);
    stbtt_GetFontVMetrics(&f->info, &f->ascent, &f->descent, &f->gap);
    return f;
}

void hxu_font_free(hxu_font *f) {
    if (!f) return;
    cache *c = f->ui->text;
    if (c) clear_atlas(f->ui, c);    /* its glyphs go; open addressing can't drop single entries */
    HXU_FREE(f);
}

void hxu_font_fallback(hxu_font *f, hxu_font *next) {
    for (hxu_font *n = next; n; n = n->next) if (n == f) return;   /* no loops */
    f->next = next;
}

/* ---- UTF-8 --------------------------------------------------------------------- */

static uint32_t utf8_next(const unsigned char **p, const unsigned char *end) {
    const unsigned char *s = *p;
    uint32_t c = *s++;
    int n = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
    if (n < 0) { *p = s; return 0xFFFD; }
    c &= n ? (0x3Fu >> n) : 0x7Fu;
    for (int i = 0; i < n; i++) {
        if (s >= end || (*s & 0xC0) != 0x80) { *p = s; return 0xFFFD; }
        c = (c << 6) | (*s++ & 0x3F);
    }
    *p = s;
    return c;
}

/* the font that has the character (or the first, which draws its .notdef) */
static const hxu_font *pick(const hxu_font *f, uint32_t cp, int *glyph) {
    for (const hxu_font *t = f; t; t = t->next) {
        int g = stbtt_FindGlyphIndex(&t->info, (int)cp);
        if (g) { *glyph = g; return t; }
    }
    *glyph = 0;
    return f;
}

static size_t len_of(const char *s, int bytes) { return bytes < 0 ? hxu__strlen(s) : (size_t)bytes; }

/* walk the text: each glyph's font, index, and pen position in em-relative units of the primary size */
typedef struct {
    const unsigned char *p, *end;
    const hxu_font *pf;          /* the previous glyph's font, for kerning */
    int pg;
    float pen;                   /* in ems */
} walker;

static int walk(walker *w, const hxu_font *f, const hxu_font **gf, int *g, float *at, float *adv, const unsigned char **start) {
    if (w->p >= w->end || !*w->p) return 0;
    *start = w->p;
    uint32_t cp = utf8_next(&w->p, w->end);
    const hxu_font *t = pick(f, cp, g);
    if (w->pf == t && w->pg) w->pen += (float)stbtt_GetGlyphKernAdvance(&t->info, w->pg, *g) * t->em;
    int a, lsb;
    stbtt_GetGlyphHMetrics(&t->info, *g, &a, &lsb);
    *gf = t;
    *at = w->pen;
    *adv = (float)a * t->em;
    w->pen += *adv;
    w->pf = t; w->pg = *g;
    return 1;
}

hxu_text_metrics hxu_text_measure(hxu_font *f, hxu_unit size, const char *utf8, int bytes) {
    hxu_text_metrics m = { 0, 0, 0, 0 };
    if (!f) return m;
    float s = (float)size;
    m.ascent = (hxu_unit)((float)f->ascent * f->em * s + 0.5f);
    m.descent = (hxu_unit)((float)-f->descent * f->em * s + 0.5f);
    m.line_gap = (hxu_unit)((float)f->gap * f->em * s + 0.5f);
    if (!utf8) return m;
    walker w = { (const unsigned char *)utf8, (const unsigned char *)utf8 + len_of(utf8, bytes), NULL, 0, 0 };
    const hxu_font *gf; int g; float at, adv; const unsigned char *st;
    while (walk(&w, f, &gf, &g, &at, &adv, &st)) ;
    m.width = (hxu_unit)(w.pen * s + 0.5f);
    return m;
}

int hxu_text_index(hxu_font *f, hxu_unit size, const char *utf8, int bytes, hxu_unit x) {
    if (!f || !utf8) return 0;
    size_t n = len_of(utf8, bytes);
    walker w = { (const unsigned char *)utf8, (const unsigned char *)utf8 + n, NULL, 0, 0 };
    const hxu_font *gf; int g; float at, adv; const unsigned char *st;
    float target = (float)x / (float)size;
    while (walk(&w, f, &gf, &g, &at, &adv, &st))
        if (target < at + adv * 0.5f) return (int)(st - (const unsigned char *)utf8);
    return (int)n;
}

/* ---- the atlas ------------------------------------------------------------------- */

static uint32_t hash(const hxu_font *f, int g, int size2, int sub) {
    uint32_t h = (uint32_t)(uintptr_t)f * 2654435761u;
    h ^= (uint32_t)g * 0x9E3779B1u;
    h ^= (uint32_t)size2 * 0x85EBCA77u + (uint32_t)sub * 0xC2B2AE3Du;
    return h ^ (h >> 15);
}

static void clear_atlas(hxu *ui, void *cp) {
    cache *c = cp;
    ui->gfx->flush(ui);                  /* queued quads still point at the old glyphs */
    c->sx = c->sy = c->row = 0;
    memset(c->tab, 0, sizeof c->tab);
}

static int pack(cache *c, int w, int h, int *x, int *y) {
    if (w + 1 > c->side || h + 1 > c->side) return -1;
    if (c->sx + w + 1 > c->side) { c->sx = 0; c->sy += c->row; c->row = 0; }
    if (c->sy + h + 1 > c->side) return -1;
    *x = c->sx; *y = c->sy;
    c->sx += w + 1;
    if (h + 1 > c->row) c->row = h + 1;
    return 0;
}

static const slot *glyph(hxu *ui, cache *c, const hxu_font *f, int g, int size2, int sub) {
    uint32_t h = hash(f, g, size2, sub);
    for (int tries = 0; tries < 2; tries++) {
        for (uint32_t i = 0; i < SLOTS; i++) {
            slot *s = &c->tab[(h + i) & (SLOTS - 1)];
            if (s->used && s->font == f && s->glyph == g && s->size2 == size2 && s->sub == sub) return s;
            if (s->used) continue;
            /* not there: draw it here */
            float scale = (float)size2 * 0.5f * f->em, shift = (float)sub * 0.25f;
            int x0, y0, x1, y1;
            stbtt_GetGlyphBitmapBoxSubpixel(&f->info, g, scale, scale, shift, 0, &x0, &y0, &x1, &y1);
            int w = x1 - x0, ht = y1 - y0, ax = 0, ay = 0;
            if (w > 0 && ht > 0) {
                if (pack(c, w, ht, &ax, &ay)) break;          /* full: clear and try once more */
                size_t need = (size_t)w * (size_t)ht;
                if (need > c->scratch_n) {
                    HXU_FREE(c->scratch);
                    if (!(c->scratch = HXU_MALLOC(need))) { c->scratch_n = 0; return NULL; }
                    c->scratch_n = need;
                }
                stbtt_MakeGlyphBitmapSubpixel(&f->info, c->scratch, w, ht, w, scale, scale, shift, 0, g);
                ui->gfx->mask_update(ui, c->mask, ax, ay, w, ht, c->scratch);
            }
            s->font = f; s->glyph = g; s->size2 = (uint16_t)size2; s->sub = (uint8_t)sub; s->used = 1;
            s->x = (uint16_t)ax; s->y = (uint16_t)ay; s->w = (uint16_t)(w > 0 ? w : 0); s->h = (uint16_t)(ht > 0 ? ht : 0);
            s->ox = (int16_t)x0; s->oy = (int16_t)y0;
            return s;
        }
        clear_atlas(ui, c);
    }
    return NULL;
}

/* ---- drawing ------------------------------------------------------------------------ */

hxu_unit hxu_draw_text(hxu_canvas *cv, hxu_font *f, hxu_unit size, hxu_unit x, hxu_unit baseline,
                       const char *utf8, int bytes, hxu_color color) {
    const hxu_canvas *c = cv;
    if (!f || !utf8 || size <= 0) return 0;
    hxu *ui = c->ui;
    cache *k = cache_of(ui);
    float em_px = (float)size * c->sc;                     /* the em in target pixels */
    int size2 = (int)(em_px * 2 + 0.5f);
    if (size2 < 2) size2 = 2;
    if (size2 > 2 * 512) size2 = 2 * 512;
    float ratio = em_px / ((float)size2 * 0.5f);           /* 1 unless animating */

    hxu_quad q;
    memset(&q, 0, sizeof q);
    hxu_color col = color;
    {   /* the same colour path as shapes */
        hxu_color t = c->tint;
        uint32_t r = 0;
        for (int sh = 0; sh < 32; sh += 8) r |= ((((col >> sh) & 255) * ((t >> sh) & 255) + 127) / 255) << sh;
        col = r;
        float a = (float)(col >> 24) / 255.0f * c->alpha;
        q.r = (float)((col >> 16) & 255) / 255.0f * a;
        q.g = (float)((col >> 8) & 255) / 255.0f * a;
        q.b = (float)(col & 255) / 255.0f * a;
        q.a = a;
        q.gray = c->gray;
    }
    q.mask = 1;

    walker w = { (const unsigned char *)utf8, (const unsigned char *)utf8 + len_of(utf8, bytes), NULL, 0, 0 };
    const hxu_font *gf; int g; float at, adv; const unsigned char *st;
    float x0 = c->ox + (float)x * c->sc;
    float by = (float)(int)(c->oy + (float)baseline * c->sc + 0.5f);      /* a whole-pixel baseline */
    float inv = 1.0f / (float)(k ? k->side : 1);
    while (walk(&w, f, &gf, &g, &at, &adv, &st)) {
        if (!k || q.a <= 0) continue;
        float pen = x0 + at * em_px;
        float base = (float)(int)pen;
        if (pen < 0 && base != pen) base -= 1;
        int sub = (int)((pen - base) * 4.0f) & 3;
        const slot *s = glyph(ui, k, gf, g, size2, sub);
        if (!s || !s->w) continue;
        q.img = k->mask;
        q.x0 = base + (float)s->ox * ratio;
        q.y0 = by + (float)s->oy * ratio;
        q.x1 = q.x0 + (float)s->w * ratio;
        q.y1 = q.y0 + (float)s->h * ratio;
        q.u0 = (float)s->x * inv; q.v0 = (float)s->y * inv;
        q.u1 = (float)(s->x + s->w) * inv; q.v1 = (float)(s->y + s->h) * inv;
        ui->gfx->quad(ui, &q);
    }
    return (hxu_unit)(w.pen * (float)size + 0.5f);
}
