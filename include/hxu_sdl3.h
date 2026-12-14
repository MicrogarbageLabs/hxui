/* ============================================================
 *  hxu_sdl3.h -- hxui on SDL 3: src/plat_sdl3.c and src/gfx_sdlgpu.c.
 *
 *  Two ways in:
 *
 *  - hxu_open, as on any platform: hxui opens a window of its own and
 *    draws through SDL_GPU (Vulkan: the shaders are SPIR-V).
 *
 *  - hxu_sdl3_open, inside an SDL program that already has a window and a
 *    GPU device, such as a game: the UI draws into a texture of its own,
 *    and the program blends it over its own frame. The program keeps its
 *    loop and its event queue, and passes the events on:
 *
 *        hxu *ui = hxu_sdl3_open(&(hxu_desc){ 0 }, win, dev);   // background 0: clear
 *        ...each frame:
 *        while (SDL_PollEvent(&e))
 *            if (!hxu_sdl3_event(ui, &e)) game_event(&e);         // the UI's first
 *        hxu_step(ui, 0);                                         // draws only when changed
 *        cmd = SDL_AcquireGPUCommandBuffer(dev);
 *        SDL_WaitAndAcquireGPUSwapchainTexture(cmd, win, &tex, NULL, NULL);
 *        game_draw(cmd, tex);
 *        hxu_sdl3_draw(ui, cmd, tex, SDL_GetGPUSwapchainTextureFormat(dev, win));
 *        SDL_SubmitGPUCommandBuffer(cmd);
 *
 *    The UI is the window's size in pixels (hxu_desc.width and height are
 *    not used) and follows it when the program passes on the window's
 *    events. The window's close button stays the program's.
 *
 *  Build: compile src/plat_sdl3.c and src/gfx_sdlgpu.c with SDL 3's
 *  headers and link SDL 3 (pkg-config sdl3).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HXU_SDL3_H
#define HXU_SDL3_H

#include "hxui.h"
#include <SDL3/SDL.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The UI on a program's window and GPU device (which must take SPIR-V). NULL
 * if it can't be made. Close it with hxu_close before the device. */
hxu *hxu_sdl3_open(const hxu_desc *d, SDL_Window *win, SDL_GPUDevice *dev);

/* One of the program's events for the UI. Returns 1 when the UI took it:
 * the pointer is over a surface (other than the root) or held by one, or a
 * surface has the keys; the program then leaves it alone. */
int hxu_sdl3_event(hxu *ui, const SDL_Event *e);

/* The UI's last frame, blended over target (premultiplied) in a render pass
 * of its own on cmd, at its own size from the top left. */
void hxu_sdl3_draw(hxu *ui, SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *target, SDL_GPUTextureFormat fmt);

/* A surface has the keys: the program should have SDL text input on
 * (SDL_StartTextInput) so typing reaches it. */
int hxu_sdl3_wants_text(hxu *ui);

SDL_Window    *hxu_sdl3_window(hxu *ui);
SDL_GPUDevice *hxu_sdl3_device(hxu *ui);

#ifdef __cplusplus
}
#endif

#endif
