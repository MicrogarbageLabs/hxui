/* ============================================================
 *  sdl3_embed.c -- hxui inside an SDL 3 program (hxu_sdl3.h): the
 *  program has the window, the GPU device and its own frame; the UI is
 *  blended over that frame and takes only the events that are its own.
 *  Draws offscreen (the window stays hidden) and checks pixels. Needs a
 *  GPU that takes SPIR-V (Vulkan).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxu_sdl3.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define W 200
#define H 120
static uint8_t px[W * H * 4];          /* the program's frame, read back: RGBA */
#define R_(x, y) px[((y) * W + (x)) * 4 + 0]
#define G_(x, y) px[((y) * W + (x)) * 4 + 1]
#define B_(x, y) px[((y) * W + (x)) * 4 + 2]
static int near(int x, int y, int r, int g, int b, int tol) {
    return abs(R_(x, y) - r) <= tol && abs(G_(x, y) - g) <= tol && abs(B_(x, y) - b) <= tol;
}
#define RGB(x, y) R_(x, y), G_(x, y), B_(x, y)

static int box_downs, root_downs;
static hxu_color box_color = HXU_RGB(255, 0, 0);
static void draw_box(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), 0, box_color); }
static void draw_half(hxu_surface *s, hxu_canvas *c) { hxu_fill(c, hxu_bounds(s), 0, HXU_RGBA(255, 255, 255, 128)); }
static int on_box(hxu_surface *s, hxu_event *e) {
    (void)s;
    if (e->type == HXU_EV_POINTER_DOWN && e->phase == HXU_PHASE_TARGET) box_downs++;
    return 0;
}
static int on_root(hxu_surface *s, hxu_event *e) {
    (void)s;
    if (e->type == HXU_EV_POINTER_DOWN && e->phase == HXU_PHASE_TARGET) root_downs++;
    return 0;
}

/* the program's frame: cleared blue, the UI over it, read back */
static void frame(SDL_GPUDevice *dev, SDL_GPUTexture *tex, SDL_GPUTransferBuffer *tb, hxu *ui) {
    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
    SDL_GPUColorTargetInfo ct = { .texture = tex, .load_op = SDL_GPU_LOADOP_CLEAR, .store_op = SDL_GPU_STOREOP_STORE,
                                  .clear_color = { 0, 0, 1, 1 } };
    SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cb, &ct, 1, NULL));
    hxu_sdl3_draw(ui, cb, tex, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM);
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
    SDL_DownloadFromGPUTexture(cp, &(SDL_GPUTextureRegion){ .texture = tex, .w = W, .h = H, .d = 1 },
                               &(SDL_GPUTextureTransferInfo){ .transfer_buffer = tb, .pixels_per_row = W, .rows_per_layer = H });
    SDL_EndGPUCopyPass(cp);
    SDL_GPUFence *f = SDL_SubmitGPUCommandBufferAndAcquireFence(cb);
    SDL_WaitForGPUFences(dev, true, &f, 1);
    SDL_ReleaseGPUFence(dev, f);
    memcpy(px, SDL_MapGPUTransferBuffer(dev, tb, false), sizeof px);
    SDL_UnmapGPUTransferBuffer(dev, tb);
}

static SDL_Event mouse(SDL_Window *win, Uint32 type, float x, float y) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = type;
    e.button.windowID = SDL_GetWindowID(win);
    e.button.button = SDL_BUTTON_LEFT;
    e.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.x = x;
    e.button.y = y;
    return e;
}

int main(void) {
    if (!SDL_Init(SDL_INIT_VIDEO)) { printf("sdl3_embed: no video (%s), skipped\n", SDL_GetError()); return 0; }
    SDL_Window *win = SDL_CreateWindow("hxui sdl3 embed test", W, H, SDL_WINDOW_HIDDEN);
    SDL_GPUDevice *dev = win ? SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV, false, NULL) : NULL;
    if (!dev) { printf("sdl3_embed: no SPIR-V GPU device (%s), skipped\n", SDL_GetError()); SDL_Quit(); return 0; }
    int ww, wh;
    SDL_GetWindowSizeInPixels(win, &ww, &wh);
    if (ww != W || wh != H) { printf("sdl3_embed: the window is %dx%d px, not %dx%d: skipped\n", ww, wh, W, H); SDL_Quit(); return 0; }
    SDL_GPUTexture *tex = SDL_CreateGPUTexture(dev, &(SDL_GPUTextureCreateInfo){
        .type = SDL_GPU_TEXTURETYPE_2D, .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
        .usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, .width = W, .height = H,
        .layer_count_or_depth = 1, .num_levels = 1 });
    SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(dev, &(SDL_GPUTransferBufferCreateInfo){
        .usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, .size = sizeof px });

    hxu *ui = hxu_sdl3_open(&(hxu_desc){ .dpi = 96 }, win, dev);   /* background 0: clear */
    CHECK(ui != NULL, "the UI opens on the program's window and device");
    if (!ui) return 1;
    int w, h;
    hxu_size_px(ui, &w, &h);
    CHECK(w == W && h == H, "it takes the window's size: %dx%d", w, h);
    CHECK(hxu_sdl3_window(ui) == win && hxu_sdl3_device(ui) == dev, "and gives them back");
    hxu_set_handler(hxu_root(ui), on_root);
    hxu_surface *box = hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .name = "box", .anchor = HXU_PIN(0, 0),
        .l = HXU_DP(20), .t = HXU_DP(20), .r = HXU_DP(80), .b = HXU_DP(60), .draw = draw_box, .on = on_box });
    hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){ .name = "half", .anchor = HXU_PIN(0, 0),
        .l = HXU_DP(100), .t = HXU_DP(20), .r = HXU_DP(140), .b = HXU_DP(60), .draw = draw_half });

    hxu_step(ui, 0);
    frame(dev, tex, tb, ui);
    CHECK(near(5, 5, 0, 0, 255, 0) && near(190, 110, 0, 0, 255, 0), "where the UI draws nothing the program's frame shows: %d %d %d",
          RGB(5, 5));
    CHECK(near(50, 40, 255, 0, 0, 0), "an opaque surface covers it: %d %d %d", RGB(50, 40));
    CHECK(near(120, 40, 128, 128, 255, 1), "half white over the blue blends: %d %d %d", RGB(120, 40));
    CHECK(near(19, 40, 0, 0, 255, 0) && near(20, 40, 255, 0, 0, 0) && near(79, 40, 255, 0, 0, 0) && near(80, 40, 0, 0, 255, 0),
          "at its own size from the top left, edges exact");

    /* events: the UI's own, and the program's */
    SDL_Event e = mouse(win, SDL_EVENT_MOUSE_BUTTON_DOWN, 50, 40);
    CHECK(hxu_sdl3_event(ui, &e) == 1 && box_downs == 1, "a press on the box is the UI's (%d)", box_downs);
    e = mouse(win, SDL_EVENT_MOUSE_BUTTON_UP, 150, 100);
    CHECK(hxu_sdl3_event(ui, &e) == 1, "its release, off the box, still is: the box holds the pointer");
    e = mouse(win, SDL_EVENT_MOUSE_BUTTON_DOWN, 150, 100);
    CHECK(hxu_sdl3_event(ui, &e) == 0 && box_downs == 1 && root_downs == 1,
          "a press on empty space is the program's (the root still hears it)");
    e = mouse(win, SDL_EVENT_MOUSE_BUTTON_UP, 150, 100);
    CHECK(hxu_sdl3_event(ui, &e) == 0, "and so is its release");
    memset(&e, 0, sizeof e);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.windowID = SDL_GetWindowID(win);
    e.key.key = 'w';
    e.key.down = true;
    CHECK(hxu_sdl3_event(ui, &e) == 0 && !hxu_sdl3_wants_text(ui), "with nothing focused, keys are the program's");
    hxu_set_flags(box, HXU_FOCUSABLE, 0);
    e = mouse(win, SDL_EVENT_MOUSE_BUTTON_DOWN, 50, 40);
    hxu_sdl3_event(ui, &e);
    e = mouse(win, SDL_EVENT_MOUSE_BUTTON_UP, 50, 40);
    hxu_sdl3_event(ui, &e);
    memset(&e, 0, sizeof e);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.windowID = SDL_GetWindowID(win);
    e.key.key = 'w';
    e.key.down = true;
    CHECK(hxu_sdl3_wants_text(ui) && hxu_sdl3_event(ui, &e) == 1, "once a focusable surface is pressed, they're the UI's");

    /* a frame with nothing changed draws nothing new, and blends the last one again */
    uint32_t n0 = hxu_frame_count(ui);
    hxu_step(ui, 0);
    frame(dev, tex, tb, ui);
    CHECK(hxu_frame_count(ui) == n0 + 1 && near(50, 40, 255, 0, 0, 0), "an unchanged UI shows its last frame again");
    box_color = HXU_RGB(0, 255, 0);
    hxu_invalidate(box);
    hxu_step(ui, 0);
    frame(dev, tex, tb, ui);
    CHECK(near(50, 40, 0, 255, 0, 0) && near(120, 40, 128, 128, 255, 1), "a changed surface is drawn again: %d %d %d", RGB(50, 40));

    /* the window's size changes reach it through the program's events */
    memset(&e, 0, sizeof e);
    e.type = SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED;
    e.window.windowID = SDL_GetWindowID(win);
    e.window.data1 = 160;
    e.window.data2 = 100;
    CHECK(hxu_sdl3_event(ui, &e) == 0, "a resize is the program's too");
    hxu_step(ui, 0);
    hxu_size_px(ui, &w, &h);
    CHECK(w == 160 && h == 100, "the UI follows it: %dx%d", w, h);
    frame(dev, tex, tb, ui);
    CHECK(near(50, 40, 0, 255, 0, 0) && near(170, 40, 0, 0, 255, 0), "and draws at its new size");

    hxu_close(ui);
    SDL_ReleaseGPUTransferBuffer(dev, tb);
    SDL_ReleaseGPUTexture(dev, tex);
    SDL_DestroyGPUDevice(dev);
    SDL_DestroyWindow(win);
    SDL_Quit();
    printf(fails ? "sdl3_embed: %d of %d FAILED\n" : "sdl3_embed: %d checks ok\n", fails ? fails : checks, checks);
    return fails != 0;
}
