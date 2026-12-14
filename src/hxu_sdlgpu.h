/* ============================================================
 *  hxu_sdlgpu.h -- what plat_sdl3.c needs from gfx_sdlgpu.c. Not part
 *  of the public API (that is include/hxu_sdl3.h).
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HXU_SDLGPU_H
#define HXU_SDLGPU_H

#include "hxu_internal.h"
#include <SDL3/SDL.h>

extern const hxu_gfx hxu_sdlgpu;

/* the renderer on dev (which must take SPIR-V); sets ui->gd and ui->gfx. 0 ok */
int  hxu_sdlgpu_init(hxu *ui, SDL_GPUDevice *dev);
void hxu_sdlgpu_done(hxu *ui);

/* The UI's last frame blended over target (premultiplied: one, one minus
 * source alpha) at its own size from the top left, in a render pass of its
 * own on cmd. clear: target is cleared to black first (a window's
 * swapchain); else what's there stays (a host's frame). */
void hxu_sdlgpu_composite(hxu *ui, SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *target,
                          SDL_GPUTextureFormat fmt, int clear);

const char *hxu_sdlgpu_renderer(hxu *ui);

#endif
