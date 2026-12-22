/* ============================================================
 *  plat_sdl3.c -- SDL 3: a window of hxui's own, or a program's.
 *
 *  hxu_open makes a window and a GPU device (SPIR-V: Vulkan) and runs
 *  them like any platform: input from SDL's event queue, frames blended
 *  onto the swapchain at vsync. hxu_sdl3_open (hxu_sdl3.h) takes a
 *  program's window and device instead: the program keeps its loop and
 *  its events and passes them on (hxu_sdl3_event), and blends the UI over
 *  its own frame (hxu_sdl3_draw). Drawing is gfx_sdlgpu.c's.
 *
 *  Not here yet: transparent windows (HXU_WIN_TRANSPARENT opens a plain
 *  undecorated one), hxu_window_begin_move/begin_resize, GPU pictures.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxu_sdlgpu.h"
#include "hxu_sdl3.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    SDL_Window    *win;
    SDL_GPUDevice *dev;
    int            own;            /* hxui made the window and the device */
    SDL_Mutex     *mtx;
    Uint32         wake_ev;        /* an event of our own, to end a wait */
    int            fixed_dpi;      /* the DPI came from hxu_desc or HXU_DPI */
} sd;

#define SD(ui) ((sd *)(ui)->pd)

/* hxu_sdl3_open's window and device, for p_open (hxu_open's signature has no room) */
static _Thread_local struct { SDL_Window *win; SDL_GPUDevice *dev; } attach;

/* ---- input ----------------------------------------------------------------------- */

static uint16_t mods_of(SDL_Keymod m) {
    uint16_t r = 0;
    if (m & SDL_KMOD_SHIFT) r |= HXU_MOD_SHIFT;
    if (m & SDL_KMOD_CTRL) r |= HXU_MOD_CTRL;
    if (m & SDL_KMOD_ALT) r |= HXU_MOD_ALT;
    if (m & SDL_KMOD_GUI) r |= HXU_MOD_SUPER;
    if (m & SDL_KMOD_CAPS) r |= HXU_MOD_CAPS;
    return r;
}

/* the key as the unshifted character on it (SDL's keycodes already are), or one of HXU_KEY_* */
static uint32_t key_of(SDL_Keycode k) {
    if (k >= SDLK_F1 && k <= SDLK_F12) return HXU_KEY_F1 + (uint32_t)(k - SDLK_F1);
    switch (k) {
    case SDLK_LEFT: return HXU_KEY_LEFT;
    case SDLK_RIGHT: return HXU_KEY_RIGHT;
    case SDLK_UP: return HXU_KEY_UP;
    case SDLK_DOWN: return HXU_KEY_DOWN;
    case SDLK_HOME: return HXU_KEY_HOME;
    case SDLK_END: return HXU_KEY_END;
    case SDLK_PAGEUP: return HXU_KEY_PAGE_UP;
    case SDLK_PAGEDOWN: return HXU_KEY_PAGE_DOWN;
    case SDLK_INSERT: return HXU_KEY_INSERT;
    case SDLK_LSHIFT: case SDLK_RSHIFT: return HXU_KEY_SHIFT;
    case SDLK_LCTRL: case SDLK_RCTRL: return HXU_KEY_CTRL;
    case SDLK_LALT: case SDLK_RALT: return HXU_KEY_ALT;
    case SDLK_LGUI: case SDLK_RGUI: return HXU_KEY_SUPER;
    case SDLK_KP_ENTER: case SDLK_SELECT: return HXU_KEY_ENTER;
    case SDLK_AC_BACK: return HXU_KEY_BACK;
    case SDLK_APPLICATION: case SDLK_MENU: return HXU_KEY_MENU;
    case SDLK_AC_HOME: return HXU_KEY_HOMEPAGE;
    case SDLK_POWER: case SDLK_SLEEP: return HXU_KEY_POWER;
    case SDLK_MEDIA_PLAY_PAUSE: return HXU_KEY_PLAY_PAUSE;
    case SDLK_MEDIA_PLAY: return HXU_KEY_PLAY;
    case SDLK_MEDIA_PAUSE: return HXU_KEY_PAUSE;
    case SDLK_MEDIA_STOP: return HXU_KEY_STOP;
    case SDLK_MEDIA_NEXT_TRACK: return HXU_KEY_NEXT;
    case SDLK_MEDIA_PREVIOUS_TRACK: return HXU_KEY_PREVIOUS;
    case SDLK_MEDIA_REWIND: return HXU_KEY_REWIND;
    case SDLK_MEDIA_FAST_FORWARD: return HXU_KEY_FORWARD;
    case SDLK_VOLUMEUP: return HXU_KEY_VOLUME_UP;
    case SDLK_VOLUMEDOWN: return HXU_KEY_VOLUME_DOWN;
    case SDLK_MUTE: return HXU_KEY_MUTE;
    default: break;
    }
    return (k & SDLK_SCANCODE_MASK) || !k ? HXU_KEY_OTHER : (uint32_t)k;   /* Backspace, Tab, Enter, Escape, Delete: the same numbers */
}

static int button_of(Uint8 b) {
    switch (b) {
    case SDL_BUTTON_LEFT: return HXU_BUTTON_LEFT;
    case SDL_BUTTON_MIDDLE: return HXU_BUTTON_MIDDLE;
    case SDL_BUTTON_RIGHT: return HXU_BUTTON_RIGHT;
    case SDL_BUTTON_X1: return 8;
    case SDL_BUTTON_X2: return 9;
    default: return 0;
    }
}

static float density(sd *s) {
    float p = SDL_GetWindowPixelDensity(s->win);
    return p > 0 ? p : 1;
}

/* is the UI under (or holding) the pointer: a surface other than the root */
static int ui_has_pointer(hxu *ui, float x, float y) {
    if (ui->capture && ui->capture != ui->root) return 1;
    hxu_surface *t = hxu__hit(ui, x, y);
    return t && t != ui->root;
}

/* one event, fed to the UI; 1 if the UI took it */
static int feed(hxu *ui, const SDL_Event *e) {
    sd *s = SD(ui);
    float k = density(s);
    switch (e->type) {
    case SDL_EVENT_MOUSE_MOTION: {
        if (e->motion.windowID != SDL_GetWindowID(s->win)) return 0;
        float x = e->motion.x * k, y = e->motion.y * k;
        int took = ui_has_pointer(ui, x, y);
        hxu_feed_pointer(ui, HXU_EV_POINTER_MOVE, x, y, 0, mods_of(SDL_GetModState()));
        return took;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: {
        if (e->button.windowID != SDL_GetWindowID(s->win)) return 0;
        int b = button_of(e->button.button);
        float x = e->button.x * k, y = e->button.y * k;
        int took = ui_has_pointer(ui, x, y);
        if (b) hxu_feed_pointer(ui, e->button.down ? HXU_EV_POINTER_DOWN : HXU_EV_POINTER_UP, x, y, b,
                                mods_of(SDL_GetModState()));
        return took;
    }
    case SDL_EVENT_MOUSE_WHEEL: {
        if (e->wheel.windowID != SDL_GetWindowID(s->win)) return 0;
        float x = e->wheel.mouse_x * k, y = e->wheel.mouse_y * k;
        int32_t dx = e->wheel.integer_x, dy = -e->wheel.integer_y;   /* SDL: + is up; hxui: + is down */
        if (e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) { dx = -dx; dy = -dy; }
        int took = ui_has_pointer(ui, x, y);
        if (dx || dy) hxu_feed_wheel(ui, x, y, dx, dy, mods_of(SDL_GetModState()));
        return took;
    }
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: {
        uint32_t key = key_of(e->key.key);
        int took = ui->focus != NULL;
        if (key) hxu_feed_key(ui, e->key.down ? HXU_EV_KEY_DOWN : HXU_EV_KEY_UP, key, (uint32_t)e->key.scancode,
                              mods_of(e->key.mod), e->key.repeat);
        return took;
    }
    case SDL_EVENT_TEXT_INPUT: {
        int took = ui->focus != NULL;
        hxu_feed_text(ui, e->text.text);
        return took;
    }
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        if (e->window.windowID == SDL_GetWindowID(s->win)) hxu_feed_resize(ui, e->window.data1, e->window.data2);
        return 0;
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        if (e->window.windowID == SDL_GetWindowID(s->win) && !s->fixed_dpi)
            hxu_feed_dpi(ui, SDL_GetWindowDisplayScale(s->win) * 96.0f);
        return 0;
    case SDL_EVENT_WINDOW_EXPOSED:
        if (e->window.windowID == SDL_GetWindowID(s->win)) hxu_invalidate(ui->root);
        return 0;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        if (s->own && e->window.windowID == SDL_GetWindowID(s->win)) hxu__request_close(ui);
        return 0;
    case SDL_EVENT_QUIT:
        if (s->own) hxu__request_close(ui);
        return 0;
    default:
        return 0;
    }
}

/* ---- the platform ------------------------------------------------------------------ */

static int p_open(hxu *ui, const hxu_desc *d) {
    sd *s = HXU_MALLOC(sizeof *s);
    if (!s) return -1;
    memset(s, 0, sizeof *s);
    ui->pd = s;
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) { fprintf(stderr, "hxui sdl3: %s\n", SDL_GetError()); HXU_FREE(s); ui->pd = NULL; return -1; }
    s->mtx = SDL_CreateMutex();
    s->wake_ev = SDL_RegisterEvents(1);
    const char *env = getenv("HXU_DPI");
    float dpi = env ? (float)atof(env) : d->dpi;
    s->fixed_dpi = dpi > 0;
    if (attach.win) {                                   /* a program's window and device */
        s->win = attach.win;
        s->dev = attach.dev;
        if (!(dpi > 0)) dpi = SDL_GetWindowDisplayScale(s->win) * 96.0f;
    } else {
        s->own = 1;
        if (!(dpi > 0)) {
            float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
            dpi = (scale > 0 ? scale : 1) * 96.0f;
        }
        float ppu = dpi / 96.0f / (float)(1 << HXU_GRAIN);
        int w = (int)((float)d->width * ppu + 0.5f), h = (int)((float)d->height * ppu + 0.5f);
        SDL_WindowFlags f = SDL_WINDOW_HIGH_PIXEL_DENSITY;
        if (!(d->flags & HXU_WIN_FIXED_SIZE)) f |= SDL_WINDOW_RESIZABLE;
        if (d->flags & (HXU_WIN_UNDECORATED | HXU_WIN_TRANSPARENT)) f |= SDL_WINDOW_BORDERLESS;
        if (d->flags & HXU_WIN_FULLSCREEN) f |= SDL_WINDOW_FULLSCREEN;
        /* SDL sizes windows in its own coordinates: the pixels over the pixel density, which
           (on a scaled display) the window only knows once it's made */
        s->win = SDL_CreateWindow(d->title ? d->title : "hxui", w > 0 ? w : 640, h > 0 ? h : 480, f | SDL_WINDOW_HIDDEN);
        if (s->win) {
            float k = density(s);
            if (k != 1) SDL_SetWindowSize(s->win, (int)((float)w / k + 0.5f), (int)((float)h / k + 0.5f));
            SDL_ShowWindow(s->win);
            SDL_SyncWindow(s->win);
        }
        s->dev = s->win ? SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV, false, NULL) : NULL;
        if (s->dev && !SDL_ClaimWindowForGPUDevice(s->dev, s->win)) { SDL_DestroyGPUDevice(s->dev); s->dev = NULL; }
        if (!s->dev) { fprintf(stderr, "hxui sdl3: %s\n", SDL_GetError()); return -1; }
        SDL_StartTextInput(s->win);
    }
    if (!s->win || !s->dev) return -1;
    ui->dpi = dpi;
    SDL_GetWindowSizeInPixels(s->win, &ui->w_px, &ui->h_px);
    return hxu_sdlgpu_init(ui, s->dev);
}

static void p_close(hxu *ui) {
    sd *s = SD(ui);
    if (!s) return;
    hxu_sdlgpu_done(ui);
    if (s->own) {
        if (s->dev && s->win) SDL_ReleaseWindowFromGPUDevice(s->dev, s->win);
        if (s->dev) SDL_DestroyGPUDevice(s->dev);
        if (s->win) SDL_DestroyWindow(s->win);
    }
    if (s->mtx) SDL_DestroyMutex(s->mtx);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    HXU_FREE(s);
    ui->pd = NULL;
}

static void p_pump(hxu *ui) {
    if (!SD(ui)->own) return;                           /* the program passes its events on */
    SDL_Event e;
    while (SDL_PollEvent(&e)) feed(ui, &e);
}

static void p_wait(hxu *ui, int ms) {
    if (!SD(ui)->own) return;
    if (ms < 0) SDL_WaitEvent(NULL);
    else SDL_WaitEventTimeout(NULL, ms);
}

static void p_wake(hxu *ui) {
    sd *s = SD(ui);
    if (!s->own || !s->wake_ev) return;
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = s->wake_ev;
    SDL_PushEvent(&e);
}

static void p_present(hxu *ui) {
    sd *s = SD(ui);
    if (!s->own) return;                                /* the program blends it (hxu_sdl3_draw) */
    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(s->dev);
    if (!cb) return;
    SDL_GPUTexture *tex = NULL;
    if (SDL_WaitAndAcquireGPUSwapchainTexture(cb, s->win, &tex, NULL, NULL) && tex)
        hxu_sdlgpu_composite(ui, cb, tex, SDL_GetGPUSwapchainTextureFormat(s->dev, s->win), 1);
    SDL_SubmitGPUCommandBuffer(cb);
}

static void p_title(hxu *ui, const char *t) { if (SD(ui)->own) SDL_SetWindowTitle(SD(ui)->win, t); }
static void p_lock(hxu *ui) { SDL_LockMutex(SD(ui)->mtx); }
static void p_unlock(hxu *ui) { SDL_UnlockMutex(SD(ui)->mtx); }
static uintptr_t p_self(void) { return (uintptr_t)SDL_GetCurrentThreadID(); }
static uint64_t p_now(void) { return SDL_GetTicksNS() / 1000u; }

static uintptr_t p_handle(hxu *ui) {
    SDL_PropertiesID p = SDL_GetWindowProperties(SD(ui)->win);
    void *hwnd = SDL_GetPointerProperty(p, SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    if (hwnd) return (uintptr_t)hwnd;
    return (uintptr_t)SDL_GetNumberProperty(p, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
}

const hxu_plat hxu_platform = {
    "sdl3", p_open, p_close, p_pump, p_wait, p_wake, p_present, p_title, NULL, NULL,
    p_lock, p_unlock, p_self, p_now, p_handle, NULL, NULL
};

/* ---- hxu_sdl3.h ------------------------------------------------------------------- */

hxu *hxu_sdl3_open(const hxu_desc *d, SDL_Window *win, SDL_GPUDevice *dev) {
    if (!win || !dev) return NULL;
    attach.win = win;
    attach.dev = dev;
    hxu *ui = hxu_open(d);
    attach.win = NULL;
    attach.dev = NULL;
    return ui;
}

int hxu_sdl3_event(hxu *ui, const SDL_Event *e) { return ui && e ? feed(ui, e) : 0; }

void hxu_sdl3_draw(hxu *ui, SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *target, SDL_GPUTextureFormat fmt) {
    if (ui) hxu_sdlgpu_composite(ui, cmd, target, fmt, 0);
}

int hxu_sdl3_wants_text(hxu *ui) { return ui && ui->focus != NULL; }
SDL_Window *hxu_sdl3_window(hxu *ui) { return ui ? SD(ui)->win : NULL; }
SDL_GPUDevice *hxu_sdl3_device(hxu *ui) { return ui ? SD(ui)->dev : NULL; }
