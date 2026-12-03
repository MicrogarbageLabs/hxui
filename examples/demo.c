/* ============================================================
 *  demo.c -- hxui's ideas in one window.
 *
 *  - no system frame: the title bar, the round close button and the
 *    resize grip are surfaces; moving and resizing go through the window
 *    manager
 *  - buttons are plain surfaces with a press animation, sending a
 *    "button.click" event of our own that bubbles to the root
 *  - the side buttons gray the panel (and everything in it), cache it,
 *    record input to demo.rec and replay it
 *  - anchors: the tiles keep their share of the panel, the slider
 *    stretches, the badge is scale-locked
 *  - text: labels, a live value, and a text field (click it and type)
 *  - sound (hxu_audio, through hxmix): the buttons tick, the tiles pluck
 *    notes of a scale, and the slider is the master volume
 *
 *  The font is DejaVu Sans (Segoe UI on Windows), or HXU_FONT=/path/to.ttf.
 *
 *  Keys: Esc quits, g grays, r records, p replays.
 *    demo --shot out.ppm     draw, save a screenshot, exit
 *    demo --selftest         replay a script and check what it did
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define _DEFAULT_SOURCE
#include "hxui.h"
#include "hxu_audio.h"
#include "hxm_wav.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BG     HXU_RGB(24, 26, 32)
#define PANEL  HXU_RGB(36, 40, 50)
#define ACCENT HXU_RGB(90, 160, 255)

static hxu *ui;
static hxu_evt EV_CLICK;
static hxu_surface *panel, *track, *knob;
static float slider = 0.3f;
static int clicks_seen;
static int snd_tick = -1, snd_pluck = -1;

/* the sounds, made here: a short tick, and a plucked tone with an envelope that dies away */
#define SR 48000
static int16_t tick_pcm[SR / 50], pluck_pcm[SR * 3 / 4];
static uint8_t pluck_ima[SR * 3 / 4 / 2 + 512];   /* the pluck kept as IMA ADPCM: a quarter of its 16-bit size */
static void make_sounds(void) {
    hxmix *m = hxu_audio_mixer(ui);
    if (!m) return;
    for (int i = 0; i < SR / 50; i++)
        tick_pcm[i] = (int16_t)(9000 * exp(-i / 90.0) * sin(i * 2 * 3.14159265 * 2400 / SR));
    for (int i = 0; i < SR * 3 / 4; i++) {
        double t = (double)i / SR;
        pluck_pcm[i] = (int16_t)(7000 * exp(-t * 5) * (sin(t * 2 * 3.14159265 * 330) + 0.3 * sin(t * 4 * 3.14159265 * 330)));
    }
    hxm_sound s = { .data = tick_pcm, .frames = SR / 50, .format = HXM_S16, .channels = 1, .rate = SR, .volume = HXM_UNITY };
    snd_tick = hxm_sound_add(m, &s);
    s.data = pluck_pcm; s.frames = SR * 3 / 4; s.reverb = 4;   /* a touch of the room */
    hxm_sound packed;
    if (hxm_ima_pack(&s, 0, 0, pluck_ima, sizeof pluck_ima, &packed) == 0) s = packed;   /* effects stay small */
    snd_pluck = hxm_sound_add(m, &s);
    hxm_master(m, (uint16_t)(slider * HXM_UNITY));
}

/* tile n plucks the n-th note of a pentatonic scale, panned by where the tile sits */
static void pluck(int n) {
    static const int semis[6] = { 0, 2, 4, 7, 9, 12 };
    hxmix *m = hxu_audio_mixer(ui);
    if (!m || snd_pluck < 0 || n < 0 || n > 5) return;
    hxm_play_opts o = { .set = HXM_SET_RATIO | HXM_SET_PAN, .ratio = HXM_RATIO(pow(2, semis[n] / 12.0)),
                        .pan = (int8_t)((n % 3 - 1) * 50) };
    hxm_play(m, snd_pluck, &o);
}
static hxu_font *font;

/* text centred in a rect, if there's a font */
static void label(hxu_canvas *c, hxu_rect r, hxu_unit size, const char *t, hxu_color col) {
    if (!font) return;
    hxu_text_metrics m = hxu_text_measure(font, size, t, -1);
    hxu_draw_text(c, font, size, r.x + (r.w - m.width) / 2, r.y + (r.h + m.ascent - m.descent) / 2, t, -1, col);
}

/* ---- a button: any surface whose user data is this ------------------------------ */
typedef struct { hxu_color color; float scale, target; int hover, id; const char *text; } button;

static void draw_button(hxu_surface *s, hxu_canvas *c) {
    button *b = hxu_user(s);
    hxu_rect r = hxu_bounds(s);
    hxu_fill(c, r, HXU_DP(8), b->hover ? (b->color | 0x00202020u) : b->color);
    if (b->hover) hxu_stroke(c, r, HXU_DP(8), HXU_DP(2), HXU_RGBA(255, 255, 255, 110));
    if (b->text) label(c, r, HXU_DP(16), b->text, HXU_RGB(250, 250, 252));
}

static void animate(hxu_surface *s, float target) {
    ((button *)hxu_user(s))->target = target;
    hxu_set_flags(s, HXU_FRAME, 0);              /* "frame" events until it settles */
}

static int on_button(hxu_surface *s, hxu_event *e) {
    button *b = hxu_user(s);
    if (e->phase != HXU_PHASE_TARGET) return 0;
    switch (e->type) {
    case HXU_EV_ENTER: b->hover = 1; hxu_invalidate(s); break;
    case HXU_EV_LEAVE: b->hover = 0; hxu_invalidate(s); break;
    case HXU_EV_POINTER_DOWN: animate(s, 0.9f); return 1;
    case HXU_EV_POINTER_UP: {
        hxu_pointer *p = e->data;
        hxu_rect r = hxu_bounds(s);
        animate(s, 1.0f);
        if (p->x >= 0 && p->y >= 0 && p->x < r.w && p->y < r.h)      /* released on it: a click */
            hxu_emit(s, EV_CLICK, &b->id, sizeof b->id);
        return 1;
    }
    case HXU_EV_FRAME:
        b->scale += (b->target - b->scale) * 0.35f;
        if ((b->scale - b->target) * (b->scale - b->target) < 1e-5f) { b->scale = b->target; hxu_set_flags(s, 0, HXU_FRAME); }
        hxu_set_visual(s, &(hxu_visual){ .scale = b->scale, .alpha = 1, .tint = 0xFFFFFFFFu });
        break;
    }
    return 0;
}

static hxu_surface *make_button(hxu_surface *parent, const char *name, hxu_anchor a, hxu_unit l, hxu_unit t,
                                hxu_unit r, hxu_unit b, hxu_color color, int id, hxu_draw_fn draw, hxu_hit_fn hit,
                                const char *text) {
    button *st = calloc(1, sizeof *st);
    st->color = color; st->scale = st->target = 1; st->id = id; st->text = text;
    return hxu_surface_new(parent, &(hxu_surface_desc){ .name = name, .anchor = a, .l = l, .t = t, .r = r, .b = b,
                                                        .draw = draw ? draw : draw_button, .on = on_button,
                                                        .hit = hit, .user = st });
}

/* ---- the frame: title bar, close, grip ------------------------------------------- */
static void draw_title(hxu_surface *s, hxu_canvas *c) {
    hxu_rect r = hxu_bounds(s);
    hxu_fill(c, r, 0, HXU_RGB(30, 33, 42));
    hxu_fill(c, (hxu_rect){ HXU_DP(14), r.h / 2 - HXU_DP(5), HXU_DP(10), HXU_DP(10) }, HXU_DP(5), ACCENT);
    if (font) {
        hxu_text_metrics m = hxu_text_measure(font, HXU_DP(14), "hxui demo", -1);
        hxu_draw_text(c, font, HXU_DP(14), HXU_DP(32), (r.h + m.ascent - m.descent) / 2, "hxui demo", -1, HXU_RGB(200, 205, 220));
    }
    hxu_fill(c, (hxu_rect){ 0, r.h - HXU_DP(1), r.w, HXU_DP(1) }, 0, HXU_RGB(50, 55, 70));
}

static int on_title(hxu_surface *s, hxu_event *e) {
    (void)s;
    if (e->type == HXU_EV_POINTER_DOWN && e->phase == HXU_PHASE_TARGET && ((hxu_pointer *)e->data)->button == 1)
        hxu_window_begin_move(ui);
    return 0;
}

static int round_hit(hxu_surface *s, hxu_unit x, hxu_unit y) {   /* a round button is round to the pointer too */
    hxu_rect b = hxu_bounds(s);
    int64_t dx = x - b.w / 2, dy = y - b.h / 2, r = b.w / 2;
    return dx * dx + dy * dy <= r * r;
}

static void draw_close(hxu_surface *s, hxu_canvas *c) {
    button *b = hxu_user(s);
    hxu_fill(c, hxu_bounds(s), hxu_bounds(s).w / 2, b->hover ? HXU_RGB(255, 95, 87) : HXU_RGB(150, 70, 70));
}

static void draw_grip(hxu_surface *s, hxu_canvas *c) {
    hxu_rect r = hxu_bounds(s);
    for (int i = 1; i <= 3; i++) {
        hxu_unit k = HXU_DP(4) * i;
        hxu_fill(c, (hxu_rect){ r.w - k, r.h - HXU_DP(4), HXU_DP(2), HXU_DP(2) }, HXU_DP(1), HXU_RGB(120, 125, 140));
        hxu_fill(c, (hxu_rect){ r.w - HXU_DP(4), r.h - k, HXU_DP(2), HXU_DP(2) }, HXU_DP(1), HXU_RGB(120, 125, 140));
    }
}

static int on_grip(hxu_surface *s, hxu_event *e) {
    (void)s;
    if (e->type == HXU_EV_POINTER_DOWN && e->phase == HXU_PHASE_TARGET)
        hxu_window_begin_resize(ui, HXU_EDGE_RIGHT | HXU_EDGE_BOTTOM);
    return 0;
}

/* ---- the panel: tiles, a slider, a badge ---------------------------------------- */
static void draw_panel(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), HXU_DP(12), PANEL); }

static void draw_track(hxu_surface *s, hxu_canvas *c) {
    hxu_rect r = hxu_bounds(s);
    hxu_fill(c, (hxu_rect){ 0, r.h / 2 - HXU_DP(3), r.w, HXU_DP(6) }, HXU_DP(3), HXU_RGB(60, 65, 80));
    hxu_fill(c, (hxu_rect){ 0, r.h / 2 - HXU_DP(3), (hxu_unit)((float)r.w * slider), HXU_DP(6) }, HXU_DP(3), ACCENT);
}

static void draw_value(hxu_surface *s, hxu_canvas *c) {        /* "Level 30%" above the track */
    char t[32];
    snprintf(t, sizeof t, "Level %d%%", (int)(slider * 100 + 0.5f));
    if (font) hxu_draw_text(c, font, HXU_DP(14), 0, hxu_bounds(s).h - HXU_DP(4), t, -1, HXU_RGB(170, 175, 190));
}

/* ---- a text field: focus, caret, typing ------------------------------------------ */
typedef struct { char text[128]; int len, caret; } field;
static field fld = { "Type here", 9, 9 };
static hxu_surface *field_s;

static void draw_field(hxu_surface *s, hxu_canvas *c) {
    hxu_rect r = hxu_bounds(s);
    int focused = hxu_focused(hxu_surface_ui(s)) == s;
    hxu_fill(c, r, HXU_DP(6), HXU_RGB(22, 24, 30));
    hxu_stroke(c, r, HXU_DP(6), HXU_DP(focused ? 2 : 1), focused ? ACCENT : HXU_RGB(70, 75, 90));
    if (!font) return;
    hxu_text_metrics m = hxu_text_measure(font, HXU_DP(15), fld.text, fld.len);
    hxu_unit base = (r.h + m.ascent - m.descent) / 2;
    hxu_draw_text(c, font, HXU_DP(15), HXU_DP(10), base, fld.text, fld.len, HXU_RGB(235, 238, 245));
    if (focused) {
        hxu_unit cx = HXU_DP(10) + hxu_text_measure(font, HXU_DP(15), fld.text, fld.caret).width;
        hxu_fill(c, (hxu_rect){ cx, base - m.ascent, HXU_DP(2), m.ascent + m.descent }, 0, ACCENT);
    }
}

static int utf8_back(const char *t, int i) { do i--; while (i > 0 && (t[i] & 0xC0) == 0x80); return i < 0 ? 0 : i; }
static int utf8_fwd(const char *t, int n, int i) { do i++; while (i < n && (t[i] & 0xC0) == 0x80); return i > n ? n : i; }

static int on_field(hxu_surface *s, hxu_event *e) {
    if (e->phase != HXU_PHASE_TARGET) return 0;
    switch (e->type) {
    case HXU_EV_FOCUS: case HXU_EV_BLUR: hxu_invalidate(s); return 0;
    case HXU_EV_POINTER_DOWN:
        if (font) fld.caret = hxu_text_index(font, HXU_DP(15), fld.text, fld.len, ((hxu_pointer *)e->data)->x - HXU_DP(10));
        hxu_invalidate(s);
        return 1;
    case HXU_EV_TEXT: {
        const char *t = ((hxu_text *)e->data)->utf8;
        int n = (int)strlen(t);
        if (fld.len + n >= (int)sizeof fld.text) return 1;
        memmove(fld.text + fld.caret + n, fld.text + fld.caret, (size_t)(fld.len - fld.caret));
        memcpy(fld.text + fld.caret, t, (size_t)n);
        fld.len += n; fld.caret += n; fld.text[fld.len] = 0;
        hxu_invalidate(s);
        return 1;
    }
    case HXU_EV_KEY_DOWN: {
        hxu_key *k = e->data;
        int c = fld.caret;
        switch (k->key) {
        case HXU_KEY_ESCAPE: return 0;               /* let it reach the root: quit */
        case HXU_KEY_LEFT: fld.caret = utf8_back(fld.text, c); break;
        case HXU_KEY_RIGHT: fld.caret = utf8_fwd(fld.text, fld.len, c); break;
        case HXU_KEY_HOME: fld.caret = 0; break;
        case HXU_KEY_END: fld.caret = fld.len; break;
        case HXU_KEY_BACKSPACE: case HXU_KEY_DELETE: {
            int a = k->key == HXU_KEY_BACKSPACE ? utf8_back(fld.text, c) : c;
            int b = k->key == HXU_KEY_BACKSPACE ? c : utf8_fwd(fld.text, fld.len, c);
            if (b > a) { memmove(fld.text + a, fld.text + b, (size_t)(fld.len - b + 1)); fld.len -= b - a; fld.caret = a; }
            break;
        }
        case HXU_KEY_ENTER: printf("field: %s\n", fld.text); break;
        }
        hxu_invalidate(s);
        return 1;                                     /* typing doesn't trigger the shortcuts */
    }
    }
    return 0;
}

static void draw_knob(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), hxu_bounds(s).w / 2, HXU_RGB(235, 238, 245)); }

static void set_slider(float v) {
    slider = v < 0 ? 0 : v > 1 ? 1 : v;
    if (hxu_audio_mixer(ui)) hxm_master(hxu_audio_mixer(ui), (uint16_t)(slider * HXM_UNITY));   /* the level is the volume */
    /* the knob rides the track: its anchor point is the value */
    hxu_set_anchor(knob, HXU_PIN(slider, 0.5), HXU_DP(-10), HXU_DP(-10), HXU_DP(10), HXU_DP(10));
    hxu_invalidate(track);
    hxu_invalidate(panel);                         /* the tiles and the label show the value too */
}

static int on_slide(hxu_surface *s, hxu_event *e) {   /* the track and the knob both drag */
    hxu_pointer *p = e->data;
    if (e->phase != HXU_PHASE_TARGET) return 0;
    if (e->type == HXU_EV_POINTER_DOWN || (e->type == HXU_EV_POINTER_MOVE && p->buttons)) {
        hxu_unit x;
        hxu_to_local(track, p->gx, p->gy, &x, NULL);
        set_slider((float)x / (float)hxu_bounds(track).w);
        (void)s;
        return 1;
    }
    return 0;
}

static void draw_tile(hxu_surface *s, hxu_canvas *c) {
    draw_button(s, c);
    hxu_rect r = hxu_bounds(s);
    hxu_unit w = (hxu_unit)((float)r.w * 0.6f * slider) + HXU_DP(4);
    hxu_fill(c, (hxu_rect){ (r.w - w) / 2, r.h - HXU_DP(16), w, HXU_DP(4) }, HXU_DP(2), HXU_RGBA(255, 255, 255, 150));
}

static void draw_badge(hxu_surface *s, hxu_canvas *c) {
    (void)s;   /* designed at 100 x 100; scale-locked, so it scales uniformly */
    hxu_fill(c, (hxu_rect){ 0, 0, HXU_DP(100), HXU_DP(100) }, HXU_DP(50), HXU_RGB(48, 54, 70));
    hxu_stroke(c, (hxu_rect){ HXU_DP(10), HXU_DP(10), HXU_DP(80), HXU_DP(80) }, HXU_DP(40), HXU_DP(6), ACCENT);
    hxu_fill(c, (hxu_rect){ HXU_DP(35), HXU_DP(35), HXU_DP(30), HXU_DP(30) }, HXU_DP(8), HXU_RGB(255, 200, 80));
}

/* ---- recording ----------------------------------------------------------------- */
static FILE *recf;
static void rec_line(void *ctx, const char *line) { (void)ctx; fprintf(recf, "%s\n", line); fflush(recf); }

static void toggle_record(void) {
    if (recf) { hxu_record_stop(ui); fclose(recf); recf = NULL; printf("recording stopped: demo.rec\n"); return; }
    if ((recf = fopen("demo.rec", "w"))) { hxu_record_start(ui, rec_line, NULL); printf("recording to demo.rec\n"); }
}

static void replay_file(void) {
    FILE *f = fopen("demo.rec", "r");
    if (!f) { printf("no demo.rec yet\n"); return; }
    static char buf[1 << 20];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);
    printf("replaying demo.rec (%d bad lines)\n", hxu_replay(ui, buf));
}

static void toggle(hxu_surface *s, uint32_t flag) {
    if (hxu_flags(s) & flag) hxu_set_flags(s, 0, flag); else hxu_set_flags(s, flag, 0);
}

/* the root hears every click (they bubble) and every key nobody focused took */
static int on_root(hxu_surface *s, hxu_event *e) {
    (void)s;
    if (e->type == EV_CLICK && e->phase == HXU_PHASE_BUBBLE) {
        int id = *(int *)e->data;
        clicks_seen++;
        if (id >= 10) pluck(id - 10);
        else hxu_audio_play(ui, snd_tick);
        switch (id) {
        case 1: toggle(panel, HXU_GRAYED); break;
        case 2: toggle(panel, HXU_CACHE); printf("panel cache %s\n", (hxu_flags(panel) & HXU_CACHE) ? "on" : "off"); break;
        case 3: toggle_record(); break;
        case 4: replay_file(); break;
        case 99: hxu_quit(ui, 0); break;
        default: printf("tile %d\n", id - 10);
        }
        return 1;
    }
    /* shortcuts on the way back up (bubble), or with nothing focused (target):
       never on the way down, before a focused text field had the key */
    if (e->type == HXU_EV_KEY_DOWN && e->phase != HXU_PHASE_CAPTURE) {
        hxu_key *k = e->data;
        if (k->key == HXU_KEY_ESCAPE) hxu_quit(ui, 0);
        if (k->repeat) return 0;
        if (k->key == 'g') toggle(panel, HXU_GRAYED);
        if (k->key == 'r') toggle_record();
        if (k->key == 'p') replay_file();
    }
    return 0;
}

static void build(void) {
    hxu_surface *R = hxu_root(ui);
    hxu_set_handler(R, on_root);

    hxu_surface *title = hxu_surface_new(R, &(hxu_surface_desc){ .name = "title", .anchor = HXU_STRETCH_H(0),
        .l = 0, .t = 0, .r = 0, .b = HXU_DP(32), .draw = draw_title, .on = on_title });
    make_button(title, "close", HXU_PIN(1, 0.5), HXU_DP(-28), HXU_DP(-8), HXU_DP(-12), HXU_DP(8), 0, 99, draw_close, round_hit, NULL);

    hxu_surface *side = hxu_surface_new(R, &(hxu_surface_desc){ .name = "side", .anchor = { 0, 0, 0, 65536 },
        .l = 0, .t = HXU_DP(32), .r = HXU_DP(64), .b = 0 });
    static const hxu_color sc[4] = { HXU_RGB(120, 120, 130), HXU_RGB(80, 150, 110), HXU_RGB(200, 70, 70), HXU_RGB(200, 160, 60) };
    static const char *sn[4] = { "gray", "cache", "record", "replay" }, *st[4] = { "G", "C", "R", "P" };
    for (int i = 0; i < 4; i++)
        make_button(side, sn[i], HXU_PIN(0.5, 0), HXU_DP(-20), HXU_DP(12 + 52 * i), HXU_DP(20), HXU_DP(52 + 52 * i),
                    sc[i], i + 1, NULL, NULL, st[i]);

    panel = hxu_surface_new(R, &(hxu_surface_desc){ .name = "panel", .anchor = HXU_STRETCH,
        .l = HXU_DP(64), .t = HXU_DP(44), .r = HXU_DP(-12), .b = HXU_DP(-12), .draw = draw_panel, .flags = HXU_CLIP });
    static const char *tiles[6] = { "Music", "Photos", "Files", "Network", "Clock", "Settings" };
    for (int i = 0; i < 6; i++) {           /* each tile keeps a third of the width, 30% of the height */
        float x0 = (float)(i % 3) / 3.0f, y0 = (float)(i / 3) * 0.3f;
        char nm[8];
        snprintf(nm, sizeof nm, "t%d", i);
        make_button(panel, nm, (hxu_anchor){ HXU_Q16(x0), HXU_Q16(y0), HXU_Q16(x0 + 1.0f / 3), HXU_Q16(y0 + 0.3f) },
                    HXU_DP(12), HXU_DP(12), HXU_DP(-12), HXU_DP(-4), HXU_RGB(60 + 25 * i, 90, 160 - 15 * i), 10 + i,
                    draw_tile, NULL, tiles[i]);
    }
    track = hxu_surface_new(panel, &(hxu_surface_desc){ .name = "track", .anchor = HXU_STRETCH_H(0.78),
        .l = HXU_DP(24), .t = HXU_DP(-14), .r = HXU_DP(-150), .b = HXU_DP(14), .draw = draw_track, .on = on_slide });
    knob = hxu_surface_new(track, &(hxu_surface_desc){ .name = "knob", .draw = draw_knob, .on = on_slide });
    hxu_surface_new(panel, &(hxu_surface_desc){ .name = "value", .anchor = HXU_STRETCH_H(0.78),
        .l = HXU_DP(24), .t = HXU_DP(-40), .r = HXU_DP(-150), .b = HXU_DP(-14), .draw = draw_value, .flags = HXU_PASS });
    field_s = hxu_surface_new(panel, &(hxu_surface_desc){ .name = "field", .anchor = HXU_STRETCH_H(1),
        .l = HXU_DP(24), .t = HXU_DP(-56), .r = HXU_DP(-150), .b = HXU_DP(-20), .draw = draw_field, .on = on_field,
        .flags = HXU_FOCUSABLE });
    set_slider(slider);
    hxu_surface_new(panel, &(hxu_surface_desc){ .name = "badge", .anchor = { 65536, HXU_Q16(0.6), 65536, 65536 },
        .l = HXU_DP(-130), .t = HXU_DP(8), .r = HXU_DP(-12), .b = HXU_DP(-12),
        .design_w = HXU_DP(100), .design_h = HXU_DP(100), .flags = HXU_SCALE_LOCK, .draw = draw_badge });

    hxu_surface_new(R, &(hxu_surface_desc){ .name = "grip", .anchor = HXU_PIN(1, 1),
        .l = HXU_DP(-16), .t = HXU_DP(-16), .r = 0, .b = 0, .draw = draw_grip, .on = on_grip });
}

/* ---- the self-test: a script, then the state it should leave ---------------------- */
static const char *SCRIPT =
    "# hxui 1\n"
    "2 down /side/gray 0.5 0.5 1\n"        /* gray the panel */
    "3 up /side/gray 0.5 0.5 1\n"
    "6 down /panel/t4 0.5 0.5 1\n"         /* grayed: no click */
    "7 up /panel/t4 0.5 0.5 1\n"
    "9 down /side/gray 0.5 0.5 1\n"        /* back */
    "10 up /side/gray 0.5 0.5 1\n"
    "12 glide /panel/track 0.1 0.5 0.8 0.5 20 1 0.45 0.2\n"
    "40 down /panel/t4 0.5 0.5 1\n"        /* now it clicks */
    "41 up /panel/t4 0.5 0.5 1\n"
    "44 down /panel/field 0.9 0.5 1\n"     /* focus the field, caret at the end */
    "45 up /panel/field 0.9 0.5 1\n"
    "46 key down 65364 0 0 0\n"            /* (an unknown key: ignored) */
    "47 key down 8 0 0 0\n"                /* backspace x5: "Type" */
    "47 key down 8 0 0 0\n"
    "47 key down 8 0 0 0\n"
    "47 key down 8 0 0 0\n"
    "47 key down 8 0 0 0\n"
    "48 text 20\n"                         /* " hxui", then g: typed, not a shortcut */
    "48 text 6878\n"
    "48 text 7569\n"
    "49 key down 103 0 0 0\n";

static int write_shot(const char *path) {
    int w, h;
    hxu_size_px(ui, &w, &h);
    uint32_t *px = malloc(sizeof(uint32_t) * (size_t)w * (size_t)h);
    FILE *f = px && hxu_screenshot(ui, px) == 0 ? fopen(path, "wb") : NULL;
    if (!f) { free(px); return -1; }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; i++) {
        unsigned char b[3] = { (unsigned char)(px[i] >> 16), (unsigned char)(px[i] >> 8), (unsigned char)px[i] };
        fwrite(b, 1, 3, f);
    }
    fclose(f);
    free(px);
    return 0;
}

int main(int argc, char **argv) {
    ui = hxu_open(&(hxu_desc){ .title = "hxui demo", .width = HXU_DP(720), .height = HXU_DP(460),
                               .background = BG, .flags = HXU_WIN_UNDECORATED });
    if (!ui) { fprintf(stderr, "no display\n"); return 1; }
    EV_CLICK = hxu_event_id(ui, "button.click");
    /* sound, unless checking itself: a mixer on the system's device, closed by hxu_close */
    if (argc < 2 && hxu_audio_init(ui, NULL) == 0) make_sounds();
    {   /* any TrueType font; the app owns the bytes */
        static const char *sys[] = {   /* the first that opens */
            "C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/arial.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf" };
        const char *path = getenv("HXU_FONT");
        FILE *f = path ? fopen(path, "rb") : NULL;
        for (int i = 0; !path && i < 4; i++) if ((f = fopen(sys[i], "rb"))) path = sys[i];
        static char *ttf;
        if (f) {
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            ttf = malloc((size_t)n);
            if (ttf && fread(ttf, 1, (size_t)n, f) == (size_t)n) font = hxu_font_new(ui, ttf, (size_t)n, 0);
            fclose(f);
        }
        if (!font) fprintf(stderr, "no font (%s): no text; set HXU_FONT\n", path ? path : "none found");
    }
    build();
    int code = 0;
    if (argc > 2 && !strcmp(argv[1], "--shot")) {
        for (int i = 0; i < 4; i++) hxu_step(ui, 0);
        code = write_shot(argv[2]) ? 1 : 0;
    } else if (argc > 1 && !strcmp(argv[1], "--selftest")) {
        hxu_replay(ui, SCRIPT);
        for (int i = 0; i < 200 && hxu_replaying(ui); i++) hxu_step(ui, 0);
        int ok = clicks_seen == 3 && slider > 0.75f && slider < 0.85f && !(hxu_flags(panel) & HXU_GRAYED) &&
                 !hxu_replay_missed(ui) && (!font || !strcmp(fld.text, "Type hxui")) &&
                 hxu_focused(ui) == field_s;
        printf("selftest: %s (clicks %d, slider %.2f, missed %d, field \"%s\")\n", ok ? "ok" : "FAILED", clicks_seen,
               slider, hxu_replay_missed(ui), fld.text);
        if (argc > 2) write_shot(argv[2]);
        code = !ok;
    } else {
        code = hxu_run(ui);
    }
    hxu_close(ui);
    return code;
}
