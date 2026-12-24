# hxui

A small GUI library in C11, built from two ideas: **surfaces** and **events**.

A surface is a rectangle in a tree. Anchors place it, your callback draws it, and your handler gets its events, which are identified by name. There are no widgets and no fixed list of events: a button is a surface whose handler turns `pointer.down`/`pointer.up` into an event of your own, which bubbles up to whoever cares. Window frames are surfaces too.

It draws with OpenGL ES 2.0, which also runs on a Raspberry Pi Zero's VideoCore IV and on Rockchip's Mali GPUs. On Windows the same renderer runs on desktop OpenGL 2.0 or later. On SDL 3 it draws through SDL_GPU (Vulkan), in a window of its own or over an SDL program's own frame. It builds from source with no external headers. The whole engine, text and paths included, is about 104 KB of code at `-Os` (with the X11 platform).

![the demo](docs/demo.png)

## Download

The [releases](https://github.com/MicrogarbageLabs/hxui/releases) have a package for Linux and one for Windows (MinGW-w64), and `hxui-sha256.txt` to check them against. The [nightly](https://github.com/MicrogarbageLabs/hxui/releases/tag/nightly) is the latest `main` that passed the tests, rebuilt every night it changes. Each package has the headers, the sources (to compile in instead) and these static libraries, built in release. A platform library is the core and that platform together, so a program links one:

| Library | Platform | Link |
|---|---|---|
| `libhxui-x11.a` | X11 + EGL + GLES2 (Linux) | `-ldl -lpthread -lm` |
| `libhxui-kms.a` | DRM/KMS full screen (Linux) | `-ldl -lpthread -lm` |
| `libhxui-headless.a` | offscreen GLES2 (Linux) | `-ldl -lpthread -lm` |
| `libhxui-win32.a` | Win32 + WGL (Windows) | `-lgdi32 -luser32 -lm` |
| `libhxui-null.a` | no drawing, for tests (both) | `-lpthread -lm` |
| `libhxui-audio.a`, `libhxui-media.a` | [sound](#sound) and [audio and video](#audio-and-video), before the platform library | [hxmix](https://github.com/MicrogarbageLabs/hxmix/releases)'s libraries, after it |

```sh
cc app.c -Ihxui-linux-x86_64/include -Ihxmix-linux-x86_64/include \
   hxui-linux-x86_64/libhxui-audio.a hxui-linux-x86_64/libhxui-x11.a \
   hxmix-linux-x86_64/libhxmix-out-alsa.a hxmix-linux-x86_64/libhxmix.a -ldl -lpthread -lm
```

SDL 3 isn't prebuilt (it needs SDL's headers): compile its two files from `src/`. `make dist` (`tools/dist.sh`) makes the packages in `build/dist/`.

## Use

Add `include/` to your include path and compile `src/hxu_core.c`, `src/hxu_record.c`, `src/hxu_text.c`, `src/hxu_path.c` and one platform, and link `-lm`:

| Platform | Files | Link |
|---|---|---|
| X11 + EGL + GLES2 | `src/plat_x11.c src/gfx_gles2.c` | `-ldl -lpthread` |
| Windows: Win32 + WGL | `src/plat_win32.c src/gfx_gles2.c` | `-lgdi32 -luser32` (MSVC: automatic) |
| full screen: DRM/KMS + GBM + EGL + evdev | `src/plat_kms.c src/gfx_gles2.c` | `-ldl -lpthread` |
| SDL 3 + SDL_GPU (Vulkan) | `src/plat_sdl3.c src/gfx_sdlgpu.c` | SDL 3 (`pkg-config sdl3`) |
| offscreen GLES2, no display (tests, CI, servers): Mesa's surfaceless EGL, on the GPU or in software | `src/plat_headless.c src/gfx_gles2.c` | `-ldl -lpthread` |
| no drawing at all (tests: logs what would be drawn) | `src/plat_null.c` | `-lpthread` |

X11, DRM, GBM, EGL, GLES and opengl32.dll are loaded at runtime, so no development packages are needed to build. On Wayland desktops the X11 platform runs through XWayland.

### X11

- **Text input** goes through an input method (XIM: ibus, fcitx, or Xlib's own compose and dead keys) and `Xutf8LookupString`, so any layout and script types. XIM needs a real `LC_CTYPE`: if the program's is still `"C"`, hxui sets it from the environment (`LC_CTYPE` only, as GLFW and SDL do). With no input method it falls back to `XLookupString` (Latin-1). A commit longer than 7 bytes arrives as one `text` event per code point.
- **The clipboard** is `CLIPBOARD`. hxui serves `TARGETS`, `UTF8_STRING` and `STRING` while it owns it, and reads `UTF8_STRING` (else `STRING`), large `INCR` transfers included. Reading waits for the owner without dropping any other event. The text stays on offer only while the program runs. PRIMARY (middle-click paste) isn't handled.
- **Cursors** come from the desktop's cursor theme through libXcursor when it's installed, else from the core cursor font.
- **Smooth scrolling:** with XInput 2.1 (libXi, loaded at runtime), scrolling comes from the pointer's scroll axes, so touchpads and high-resolution wheels send fine steps. The wheel buttons the server makes from the same scrolling are dropped. Without XInput 2.1, each wheel button is 120.

### Windows

`plat_win32.c` opens a normal Win32 window with an OpenGL context. The shaders are GLSL ES 1.00, which desktop GL compiles too, so the drawing is the same code and passes the same GPU tests (`make test-desktop-gl` runs them on desktop GL on Linux).
- **DPI:** per monitor. Dragging the window to a screen with a different scale sends `dpi`, and the window keeps its size in dp.
- **Undecorated windows** are normal windows with the frame removed, so Aero snap, maximize and the taskbar still work. `hxu_window_begin_move`/`begin_resize` hand the drag to Windows.
- **Live resizing:** the window keeps drawing while Windows runs its own move/resize loop.
- **Text** comes from `WM_CHAR`, so every keyboard layout and input method works.
- **The clipboard** is `CF_UNICODETEXT`, converted to and from UTF-8.
- **Building:** with MinGW-w64, `make win` (cross-compiling from Linux) or `make win WIN_CC=gcc` under MSYS2. With MSVC, compile as C11 with `/std:c11 /experimental:c11atomics`.

### SDL 3

`plat_sdl3.c` and `gfx_sdlgpu.c` run hxui on SDL 3, drawing through SDL's GPU API. The shaders are SPIR-V, so the device is Vulkan (on Windows, Linux and Android). They're built from `shaders/` into `src/hxu_sdlgpu_spv.h`, which is committed: building needs SDL 3 and nothing else, and `make shaders-sdl3` rebuilds the header after a shader changes (it needs `glslc`).

- **The drawing** is the GLES2 renderer's: the same shader, ported to GLSL 4.50, and the same stencil steps for paths. SDL_GPU fixes the stencil state in its pipelines, and uploads only between render passes. So the renderer records each frame's quads and runs them as one render pass, starting a new one only where an upload or a render target comes between them. The GPU tests (`gl`, `shapes_gl`) and the demo's self-test pass on it, and the demo's screenshot matches the GLES2 renderer's to within 1/255 on every pixel.
- **The frame** is drawn into a texture of the UI's own, only when something changed, and blended onto the window when it's shown.
- **Not yet:** transparent windows (`HXU_WIN_TRANSPARENT` gives a plain undecorated one), `hxu_window_begin_move`/`begin_resize`, GPU video pictures (`hxu_image_update_gpu`), the system clipboard (`hxu_clipboard_set`/`get` keep the text inside the program) and cursor shapes. Metal and Direct3D 12 would need the shaders in MSL and DXIL too.

**Inside an SDL program.** A game or tool that already has an SDL window and GPU device can put hxui over its own frame. `hxu_sdl3_open` takes the program's window and device. The program keeps its loop and its events, and does three things a frame:
- **Passes its events on.** `hxu_sdl3_event` returns 1 for the UI's own events: the pointer is over a surface (other than the root) or held by one, or a surface has the keys. The program skips those.
- **Calls `hxu_step(ui, 0)`**, which draws the UI's texture only when something changed.
- **Blends it in.** `hxu_sdl3_draw` blends the UI's texture over the program's frame in a render pass of its own.

```c
#include "hxu_sdl3.h"

hxu *ui = hxu_sdl3_open(&(hxu_desc){ 0 }, win, dev);   /* background 0: see-through */
/* ...build surfaces as usual; then each frame: */
while (SDL_PollEvent(&e))
    if (!hxu_sdl3_event(ui, &e)) game_event(&e);
hxu_step(ui, 0);
SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(dev);
SDL_WaitAndAcquireGPUSwapchainTexture(cmd, win, &tex, NULL, NULL);
game_draw(cmd, tex);
hxu_sdl3_draw(ui, cmd, tex, SDL_GetGPUSwapchainTextureFormat(dev, win));
SDL_SubmitGPUCommandBuffer(cmd);
```

- **Size:** the UI is the window's size in pixels and follows it through the window events passed on.
- **Text input:** `hxu_sdl3_wants_text` says when a surface has the keys, so the program can turn SDL text input on.
- **Closing:** the window's close button stays the program's.

```
make test-sdl3 demo-sdl3                 # with pkg-config's sdl3
make test-sdl3 SAN=-g SDL3_CFLAGS=-I... SDL3_LIBS="...libSDL3.a -l..."   # MinGW, a static SDL
```

### Full screen without X (KMS)

`plat_kms.c` is for a board that boots straight into one program: a Raspberry Pi (vc4) or a Rockchip board with a Mali GPU (Panfrost).
- **Display:** it takes the first connected screen at its preferred mode (or `HXU_MODE=1280x720`) and works out the DPI from the size the screen reports.
- **Frames** are page-flipped on vsync.
- **Input** comes straight from evdev: keyboards (US layout built in), remote controls (a dongle's media and menu keys come as a device of their own with no letters on it, and it's taken too), mice (shown with the hardware cursor plane, so moving the pointer doesn't redraw anything) and touchscreens. High-resolution wheels (Linux 5.0 and later) send their finer steps.

Run it from a text console or a service.
- **Permissions:** it needs the DRM card (the console's user normally has it) and `/dev/input/event*` (the `input` group, or root).
- **Keyboard:** while it runs the keyboard is grabbed so the console underneath sees nothing, which means **Ctrl+Alt+Backspace always quits**.
- **Safety:** `HXU_KMS_TIMEOUT=30` quits on its own. On exit it puts the console's screen back. If it crashes, the kernel releases the grab and restores the console.
- **Testing without a screen:** `HXU_KMS_OFFSCREEN=1` renders on the render node with no display at all.

```
make kms
# on a text console (Ctrl+Alt+F3):
sudo env HXU_KMS_TIMEOUT=60 HXU_VERBOSE=1 ./build/demo_kms
```

```c
#include "hxui.h"

static hxu_evt CLICK;

static void draw_btn(hxu_surface *s, hxu_canvas *c) {
    hxu_fill(c, hxu_bounds(s), HXU_DP(8), HXU_RGB(90, 160, 255));
}

static int on_btn(hxu_surface *s, hxu_event *e) {
    if (e->type == HXU_EV_POINTER_UP && e->phase == HXU_PHASE_TARGET)
        hxu_emit(s, CLICK, NULL, 0);                 /* ours; it bubbles */
    return 0;
}

int main(void) {
    hxu *ui = hxu_open(&(hxu_desc){ .title = "hi", .width = HXU_DP(320), .height = HXU_DP(200) });
    CLICK = hxu_event_id(ui, "button.click");
    hxu_surface_new(hxu_root(ui), &(hxu_surface_desc){
        .name = "ok", .anchor = HXU_PIN(0.5, 0.5),                 /* centred... */
        .l = HXU_DP(-40), .t = HXU_DP(-16), .r = HXU_DP(40), .b = HXU_DP(16),   /* ...80 x 32 dp */
        .draw = draw_btn, .on = on_btn });
    return hxu_run(ui);
}
```

## The pieces

### Units and DPI

- `hxu_unit` is fixed point: 1 dp (1/96 inch) is `1 << HXU_GRAIN` units. The grain is 4 by default (1/16 dp) and is a compile-time define, so unit arithmetic uses shifts.
- The platform's DPI converts units to pixels. It comes from `Xft.dpi` on X11, `hxu_desc.dpi`, or `HXU_DPI` in the environment.
- Layout, events and the recorder all work in units, so a UI looks and behaves the same at any DPI.

### Anchors

Each edge sits at a fraction of the parent's size plus an offset:
- Equal fractions **pin** the surface to a point (`HXU_PIN`), so it keeps its size.
- Different fractions **stretch** it with the parent (`HXU_STRETCH`, `HXU_STRETCH_H`, `HXU_STRETCH_V`). Any mix of pinned and stretched works per axis.
- `HXU_SCALE_LOCK` lays the content out at a design size and scales it uniformly to fit, centered.

### Events

- **Keys** are a keyboard's and a remote control's: `HXU_KEY_BACK`, `MENU`, `HOMEPAGE`, `INFO`, `POWER`, `PLAY_PAUSE`, `PLAY`, `PAUSE`, `STOP`, `NEXT`, `PREVIOUS`, `REWIND`, `FORWARD`, `VOLUME_UP`, `VOLUME_DOWN` and `MUTE` come from every platform that has them, and a remote's OK is Enter. A key with no name comes as `HXU_KEY_OTHER`, its scancode saying which. A desktop may keep some for itself, and X11 passes on none the kernel numbers above 255. Each platform's table is written from its documented numbers and hasn't had a real remote's keys through it yet.
- **Built-in events** have fixed numbers: pointer down/up/move, wheel, enter/leave, keys, text, focus/blur, resize, frame, close, dpi and wake.
- **Wheel amounts** are in 120ths of a notch, as on Windows: one click of a plain wheel is 120, and touchpads and high-resolution wheels send less at a time. Add them up and scroll by what's added, not per event. + is right and down.
- **Your own events** come from `hxu_event_id(ui, "my.event")`.
- **Travel:** an event travels from the root down to the target's parent (capture), then to the target, then back up (bubble). A handler that returns nonzero stops it.
- **Pointer coordinates** are converted to each handler's own local units.
- **Pressing** captures the pointer to that surface until release.
- **Focus:** pressing a `HXU_FOCUSABLE` surface, or anything inside one, gives it the keys.

### States

These are inherited, so setting one on a parent covers everything inside it:

| Flag | Drawn | Input |
|---|---|---|
| `HXU_HIDDEN` | no | no |
| `HXU_GRAYED` | desaturated and dimmed (in the shader) | no |
| `HXU_DISABLED` | normally | no |

Other flags:
- `HXU_PASS` lets the pointer through a surface.
- A **hit function** makes non-rectangular surfaces exact, such as a round button whose corners belong to what's behind it.

### Drawing

Everything draws in the surface's local units, and all of it on the GPU, anti-aliased.

- **Shapes from the shader**, one quad each, worked out per pixel and batched into one draw call:
  - `hxu_fill` and `hxu_stroke`: rounded rectangles.
  - `hxu_fill_ellipse` and `hxu_stroke_ellipse`.
  - `hxu_line`, with butt, round or square caps.
  - `hxu_arc`: part of a circle, for spinners, progress rings and dials.
  - `hxu_shadow`: a soft rounded-rectangle shadow.
- **Paths** (`hxu_path`): lines, quadratic and cubic curves, arcs, rectangles and ellipses, filled (non-zero or even-odd) or stroked (caps, miter/round/bevel joins). How they're drawn:
  - **Flattening:** curves are flattened at the size they appear on screen, to within a quarter of a pixel.
  - **Fills:** a single convex outline is a plain fan of triangles. Anything else (concave, self-crossing, holes) is filled through the stencil buffer, with a soft edge on both sides of every real boundary.
  - **Strokes:** a translucent stroke covers each pixel once, so where it crosses itself it doesn't get darker.
- **Gradients:** `hxu_canvas_gradient` sets a linear or radial gradient that every shape, path and piece of text takes its colour from until it's cleared.
- **Turning:** `hxu_canvas_turn` rotates and scales whatever is drawn next about a point, text and images included.
- `hxu_draw_image` draws images, and YUV and GPU video frames (see Audio and video).
- `hxu_set_visual` moves, scales (about the center), fades and tints a surface on top of its layout, for animation.
- `HXU_FRAME` sends a `frame` event every frame while it's set.

`examples/vector.c` (`make vector`) shows them all, animated. On a Ryzen 3 2200G, redrawing every shape in it every frame costs:
- 0.28 ms of CPU a frame, including the GL driver;
- of which 0.04 ms is building the geometry: paths, layout and text.

### Text

Text comes from TrueType/OpenType fonts through [stb_truetype](https://github.com/nothings/stb), which is vendored unmodified in `src/third_party` (v1.28, commit `9f755b6`, public domain or MIT).

```c
hxu_font *f = hxu_font_new(ui, ttf_bytes, ttf_size, 0);   /* your bytes; they must outlive the font */
hxu_font_fallback(f, symbols);                             /* characters f lacks */
hxu_draw_text(c, f, HXU_DP(15), x, baseline, "Héllo", -1, HXU_RGB(235, 238, 245));
hxu_text_metrics m = hxu_text_measure(f, HXU_DP(15), "Héllo", -1);   /* width, ascent, descent */
int caret = hxu_text_index(f, HXU_DP(15), "Héllo", -1, click_x);     /* nearest byte boundary */
```

- **Sizes** are em sizes in units, so text follows the DPI. Measuring doesn't depend on the DPI.
- **The glyph texture** is one coverage-only texture at 1 byte per pixel (`hxu_desc.glyph_atlas`; 512×512 = 256 KB by default). Glyphs are added on first use at quarter-pixel positions for even spacing. When it fills, it's cleared and refilled.
- **Text draws through the same batch** as shapes, so it takes alpha, tint and gray like everything else.
- **Input is UTF-8.** A bad byte draws as a replacement character instead of ending the string.
- **Kerning** comes from the font's kern table. There's no shaping, so Arabic or Indic scripts won't join correctly.

### Sound

`hxu_audio_init` gives the UI a [hxmix](https://github.com/MicrogarbageLabs/hxmix) mixer on the system's sound device: ALSA on Linux, WASAPI on Windows, whichever hxmix output you compile in. It opens at the device's own rate, so nothing resamples twice, and `hxu_close` closes it.

```c
hxu_audio_init(ui, NULL);                          /* or a hxu_audio_desc: voices, lanes, echo, reverb */
int boom = hxu_audio_wav(ui, boom_wav, boom_size); /* 8/16-bit PCM or IMA ADPCM, loops from the smpl chunk */
int zap = hxu_audio_wav_packed(ui, zap_wav, zap_size, 0);   /* kept as IMA ADPCM: a quarter the memory */
hxu_audio_play(ui, boom);
hxm_master(hxu_audio_mixer(ui), HXM_UNITY / 2);    /* everything else is hxmix's own API */
```

- **Build:** add `src/hxu_audio.c`, hxmix's `src/hxmix.c` and `src/hxm_wav.c`, one hxmix output (`out/hxm_out_alsa.c`, `out/hxm_out_wasapi.c` with `-lole32`, or `out/hxm_out_null.c`), and hxmix's `include/`.
- **Effects in memory:** `hxu_audio_wav_packed` keeps a sound as IMA ADPCM in memory the UI owns, packing PCM as it loads (stereo mixed to mono), so the WAV's bytes can be freed at once. The encoder runs hxmix's own decoder as it goes, so the mixer plays exactly what it chose. Effort 0 is fast enough to pack at load time on a small board; 1 searches harder, for tools. hxmix's `imapack` packs WAVs ahead of time.
- **No device** (none, or none free): `hxu_audio_init` returns -1 and the UI runs silent; players then follow wall time.
- **Bare metal:** render the mixer from the sound device's own callback, and hand it to the UI with `hxu_audio_attach`.
- **The demo** ticks on its buttons, plucks a scale on its tiles (pitch and pan per tile, a touch of reverb), and its slider is the master volume.

### Audio and video

Media is split into four layers, each knowing only the one below it:

| Layer | Where | Knows about |
|---|---|---|
| **hxmix** | [its own repo](https://github.com/MicrogarbageLabs/hxmix) | mixing and the sound device; `hxm_out_delay` says how much the device hasn't played yet |
| **hxui** | `src/hxu_core.c` | surfaces; `hxu_image_update` streams pixels into a texture |
| **hxu_media** | `src/hxu_media.c`, `include/hxu_media.h` | threads, queues and the clock. No codecs |
| **a decoder** | yours, or `media/hxu_ffmpeg.c` | containers and codecs: packets in, PCM and pictures (YUV or RGBA) out |

A decoder is a small struct of functions: `read` (the next packet), `audio` (decode a packet into int16 PCM), `video` (decode a packet into a picture: YUV 4:2:0 planes or RGBA), plus freeing and closing. `hxu_media` calls them from three threads at once:
- **reading** packets into an audio and a video queue (this may block, on a network for example);
- **audio**, decoding into an hxmix stream lane;
- **video**, decoding into a few frame slots.

On the UI thread, each frame, `hxu_media_update` shows the picture that's due by **the sound being heard**: the stream position less the device's queue. Without sound it follows wall time.

```c
hxu_media_decoder dec;
hxu_ffmpeg_open(&dec, "https://example.com/clip.mp4", NULL);
hxu_media *m = hxu_media_open(ui, &dec, &(hxu_media_desc){ .pan = -40, .reverb = 6 });   /* on the UI's mixer */
hxu_media_surface(panel, &(hxu_surface_desc){ .anchor = HXU_STRETCH }, m, HXU_FIT_CONTAIN);
```

- **Several at once:** each player is its own object with its own lane, volume, pan, echo and reverb, so a game can run a few small video boxes with their own voices. Open as many as the mixer has lanes (`hxm_config.streams`). A player that gets no lane plays its pictures on wall time.
- **Pause and seek:** `hxu_media_pause` stops the clock: the sound fades out in under a millisecond (`hxm_stream_pause`) and the picture holds. `hxu_media_seek` goes to a time: the decoder seeks to the keyframe before it, hxu_media drops what comes before the target so the seek lands exactly, and the picture there shows at once, paused or not, so scrubbing works. After any seek, and at the start, the sound waits for its first picture, so it never runs ahead while the video decoder works its way from a keyframe. Seeking after the end plays again. A decoder that can seek provides `seek` and `flush`; the FFmpeg adapter does for anything with a duration (not live streams).
- **Fitting:** `HXU_FIT_STRETCH`, `HXU_FIT_CONTAIN` (letterboxed) or `HXU_FIT_COVER` (filled and cropped).
- **The FFmpeg adapter** is the only code that includes FFmpeg's headers or links its libraries (`-lavformat -lavcodec -lswresample -lswscale -lavutil`). It opens files and network URLs (http, hls, rtsp...), gives sound at the source's rate (hxmix resamples), and lets the decoders hand over the frames they hold back at the end. A hardware decoder or a bare-metal one replaces it without touching anything else.
- **Pictures go to the GPU as YUV.** The decoder's Y, U and V planes are uploaded as they are (1.5 bytes a pixel instead of 4) and the shader turns them into RGB, BT.601 or BT.709, limited or full range. The adapter passes the decoder's planes straight through when they're already 4:2:0 at the size wanted (H.264, HEVC, VP9 and AV1 usually are), so the CPU converts nothing. The stream's colour tags pick the matrix; untagged, HD is BT.709 and SD BT.601. Playing a 1080p clip here, that's a quarter less CPU in all than converting to RGBA (`hxu_ffmpeg_opts.rgba`), which on a Pi is the difference that matters.
- **Hardware decoders** are codec packs ([packs/README.md](packs/README.md)): the GPU's (VAAPI or NVDEC on Linux, D3D11VA or NVDEC on Windows) and a board's own V4L2 decoder (the Raspberry Pi's). Their pictures can stay where the decoder left them and be drawn from there (zero-copy, DMA-BUFs imported through EGL). If the window's EGL turns one down, hxu_media says so once on stderr and the adapter reads the later ones back through their DMA-BUFs and passes them on as copies, so the video never goes black. `HXU_MEDIA_REFUSE_GPU=1` acts as if every picture were turned down, to test that path.
- **YUV images are general:** `hxu_image_new_yuv` and `hxu_image_update_yuv` work for any I420 source (a camera, say), and draw like any image, with alpha, tint and gray.

```
make player && ./build/player movie.mp4               # letterboxed; Space, Left/Right, Home, and a seek bar
./build/player a.mp4 b.webm https://example.com/c.mp4  # a grid, each with its own sound
```

**On Windows**, the same player uses the Win32 platform and WASAPI sound. `make player-win` cross-compiles it with MinGW-w64 against an FFmpeg Windows shared build: one with MinGW import libraries (`lib/*.dll.a`), such as [FFmpeg-Builds](https://github.com/FFmpeg-Builds/FFmpeg-Builds)' `win64-lgpl-shared`, unpacked at `FFMPEG_WIN` (default `../ffmpeg-win64`). It leaves `build/player-win/`: `player.exe` (under 0.5 MB) beside the five FFmpeg DLLs it uses, about 125 MB, almost all of it `avcodec` with every codec FFmpeg has. Copy the folder over and run `player.exe movie.mp4`. The LGPL build keeps FFmpeg in its own DLLs, so your program isn't bound by the GPL. Under Wine on Linux, with FFmpeg 8.1, it passes the same self-test (pause, seek, sync within a refresh) on H.264, VP8 and over HTTP.

### Caching

- `HXU_CACHE` draws a surface and its children into a texture once, then composites that texture until something inside changes.
- The cache is drawn at the surface's resolution before its animation scale, so animating its scale doesn't redraw it.
- This is what keeps a busy screen cheap on a Pi's limited fill rate.

### The loop

- `hxu_run` draws only when something changed, and blocks when nothing did. The demo uses 0.04 s of CPU over 3 seconds idle.
- `hxu_step(ui, 0)` runs one frame, for embedding hxui in a loop you control.
- Swaps are synced to vsync.
- **Waking at a time:** `hxu_wake_at(ui, t)` ends the blocking wait at `t` (in `hxu_time_us` time) and sends `wake` to the root. It keeps one time, the earliest asked for, cleared once it's reached. There's no timer list: a caret's blink is a `wake` handler that toggles the caret and asks for the next time. Unlike `HXU_FRAME`, nothing is redrawn in between.

### The platform's own services

- **Clipboard:** `hxu_clipboard_set(ui, utf8, bytes)` and `hxu_clipboard_get(ui, &bytes)`, which returns a NUL-terminated copy to free with `hxu_free`. The text goes as it is: line endings aren't changed. Without a system clipboard (headless, KMS) it's a buffer kept by the UI.
- **Mouse cursor:** `hxu_set_cursor(ui, HXU_CURSOR_TEXT)`, with arrow, text, hand, the four resize directions, move, wait, crosshair, not-allowed and none (hidden). It's one shape for the window, so set it from your own `enter`/`leave` handlers. KMS ignores it.

### Threads

- The thread that opened the UI owns the tree.
- From any other thread, `hxu_post(ui, fn, arg)` runs `fn` on the owner thread at the next frame.
- `hxu_lock`/`hxu_unlock` gives direct access. It waits until the owner is between frames (waiting for vsync or input), and the owner never holds the lock while it waits.

### Transparent and shaped windows

With `HXU_WIN_TRANSPARENT` the desktop shows through wherever the window isn't opaque. The window's shape is simply what you draw, anti-aliased edges and translucency included, and the background colour's alpha counts (leave it 0 for clear). **Clicks go through wherever the window is fully clear**, so a round window is round to the mouse too. Transparent windows have no system frame; move them with `hxu_window_begin_move`.

- **X11:** a 32-bit ARGB window, which the compositor blends. After each frame drawn, its alpha becomes the window's input shape (the X shape extension, from libXext), sent only when it changes. It needs a compositor, which every current Linux desktop has.
- **Windows:** a layered window. Each frame is drawn offscreen and read straight into a bitmap for `UpdateLayeredWindow`; Windows blends it and lets clicks on clear pixels through. `DwmFlush` paces it.
- `examples/shaped.c` is a round clock floating on the desktop (`make shaped`; `build/shaped.exe` from `make win`).
- `make test-transparent` puts one over a magenta window on this desktop and checks both what shows through (a screen grab) and where clicks land (the X server's input shape).

Several windows can run in one program: each makes its GL context current as its frame starts. `hxu_window_handle` gives the native window (an X11 `Window` or an `HWND`).

### Custom window frames

- `HXU_WIN_UNDECORATED` removes the system frame.
- From your title bar's `pointer.down`, call `hxu_window_begin_move(ui)`; from a grip, `hxu_window_begin_resize(ui, edges)`. The window manager then does the actual move or resize, with snapping and the rest.

### The recorder

`hxu_record_start` writes each press, release, drag, wheel step, key and character as a line of text. Each line names the surface it went to by path and the position as a fraction of that surface's size. Hover isn't recorded.

```
# hxui 2
1 down /side/ok 0.5 0.5 1 0
4 drag /canvas 0.2002 0.2
8 up /canvas 0.6001 0.6 1 0
9 key down 120 53 0 0
9 text 78
12 glide /panel/track 0.1 0.5 0.8 0.5 20 1 0.45 0.2
```

- **Versions:** `# hxui 2` recordings store wheel amounts in 120ths. A recording without that line, or with `# hxui 1`, stores whole notches and replays as 120 each.
- `hxu_replay` finds each surface by path in the layout as it is now. A recording made at 96 dpi in a small window replays exactly at 144 dpi in a large one; `tests/core.c` checks this.
- **`glide`** synthesizes a drag: start and end point, a number of frames, an optional curve control point, eased in and out.
- **`hxu_screenshot`** renders the frame and reads it back, for golden images.

### Tutorials and demos

The same scripts, written by hand, make tutorials and live demos: a pointer glides along a curve to a button, clicks, types at a speed you can read, and captions explain each step. Because steps name surfaces by path, a tutorial lands in the right place at any window size and DPI, which a screen recording can't.

```
# hxui 2
0   say "Drag a class onto the canvas"
+20 move /side/palette#class 0.3 0.5 45
+15 dragto /view/canvas 0.3 0.35 55
+15 type "Customer\n- name: String" 10
+20 press ctrl+enter
+40 move /view/canvas#Customer.link 0.5 0.5
+20 click 1 2
+300 say ""
```

- **Timing:** a step's time is a frame number from the start, or `+N`: N frames after the step before has finished (after a move has arrived, or the last character is typed). A frame is a 60th of a second.
- **`move PATH U V [FRAMES [BEND]]`** takes the pointer from where it is to a point, eased in and out along a curve bowed to one side by BEND (a share of the distance; default 0.12, 0 is straight). Hover follows it, as it would a real mouse.
- **`dragto PATH U V [FRAMES [BUTTON [BEND]]]`** does the same with a button held: drag and drop, from one surface to another.
- **`click [BUTTON [COUNT]]`** clicks where the pointer is; COUNT 2 is a double-click.
- **`type "TEXT" [PER_SECOND]`** types one character at a time, about 10 a second by default, a little unevenly, with longer pauses after spaces and punctuation, as a person types. `\n` is Enter and `\t` Tab.
- **`press KEYS`** presses a key: `ctrl+s`, `shift+tab`, `enter`, `esc`, `f2`, `left`, `delete`, any single character, and a remote's keys (`back`, `menu`, `playpause`, `volumeup`...). `hxu_key_named` and `hxu_key_name` are the same names for a program's own use (a key map in a file).
- **`say "TEXT"`** sends `replay.say` (the text, `""` to clear) to the root, for the app to show as a caption. `wait` does nothing, to end on a pause.
- **Spots:** `PATH#NAME` is a part of a surface the app draws itself, such as a list row or a shape on a canvas. `hxu_replay_spots` gives hxui a function that answers "where is NAME in this surface now", and it may scroll the part into view first.
- **`hxu_replay_ex(ui, script, HXU_REPLAY_TUTORIAL)`** plays one for a person to watch: frames follow the clock, hxui draws the pointer over everything (with a ring when it presses), real mouse movement is ignored, and a real click, key or wheel stops it without doing anything else, so the person can take over. The root gets `replay.end` when it has finished or been stopped. The flags are also separate: `HXU_REPLAY_REALTIME`, `HXU_REPLAY_CURSOR`, `HXU_REPLAY_STOP_ON_INPUT`.

## Tests

The tests run on [hxci](https://github.com/MicrogarbageLabs/hxci), a test runner beside this folder (`../hxci`, or `HXCI=path`): each file in `tests/` builds into one binary, `build/tests/run_tests_<suite>`, of named tests (`HXTEST`s from hxci's `hxtests.h`), and hxci runs every test in its own process, in parallel, keeping results it can reuse. Tests that open a window take the `gpu` lock, so one runs at a time; a test without what it needs (a display, a driver, a clip) passes with a note saying so.

```
make test                        # core, text, shapes, media, audio: headless; gl, shapes_gl: the GPU, read back.
                                 # Address + UB sanitizers; hxci is built into build/hxci
make test HXCI_ARGS=--affected   # only the tests that changed files reach (from the compilers' depfiles)
make test-alone                  # the same binaries without hxci: each runs its tests in one process, in order
make tsan                        # core, media and audio under ThreadSanitizer
make demo                        # builds the demo and runs its replay self-test
```

Every binary also runs on its own: `build/tests/run_tests_core --list` lists its tests, `build/tests/run_tests_core recorder_glides` runs one (and what it depends on). A test's output directory (where `gl` leaves its screenshot and the shape tests their pictures against the references) is under `build/hxci_temp/runs/<run>/` and kept when the test fails; run alone, under `hxci_temp/standalone/`. `build/hxci run` with no suites runs every binary built so far, the ones below with targets of their own included.

| Test | Count | What |
|---|---|---|
| `tests/core.c` | 20 tests, 107 checks | layout and resizing, DPI, dispatch order, custom events, graying, hidden, round hit tests, capture, focus, what gets drawn (gray, alpha, clipping), cache reuse, freeing a surface from its own handler, posts and the lock from 3 threads, record at 96 dpi and replay at 144 dpi, glides; hand-written tutorial steps (relative timing, hover moves, clicks where the pointer is, typing one character at a time, shortcuts, captions, drags between surfaces and how far they bow, named spots, real time), and a real press or key stopping a tutorial without acting; the wait ending at a wake time, the earliest time winning, a timer re-armed from its handler, a past time; the clipboard buffer (line endings kept, by length, 100 KB, empty); wheel amounts in 120ths, recorded as version 2, version 1 recordings replayed as notches; a remote control's keys by name and back, and pressed from a script |
| `tests/text.c` | 6 tests, 20 checks | measuring and linear scaling, carets through multi-byte UTF-8, bad bytes, a quad per visible glyph, cache hits, a 64-px atlas overflowing, fallback fonts and loops |
| `tests/shapes.c` | 17 tests, 51 checks | every path case below, tessellated and rasterised in software with the GPU's own stencil steps, against the ideal coverage (8 x 8 samples a pixel): total ink within 1%, no pixel off by half; the stencil left clear |
| `tests/shapes_gl.c` | 28 tests, 56 checks | 28 cases drawn by the GPU and read back against their ideal coverage. Paths: a circle, rings by both rules with the hole either way round, a pentagram by both rules, a concave arrow, a cubic blob, strokes with round and with miter joins, a closed frame, a translucent stroke over itself, a hairline, a turned path, a radial gradient, and fills in a cached surface (a stencil in a render target). Shader shapes: lines with each cap, an ellipse, a circle outline, arcs (butt, round, anticlockwise, over half), a turned rectangle, a linear gradient, a shadow. Also run on desktop GL, KMS and Windows (Wine) |
| `tests/gl.c` | 5 tests, 35 checks | real GPU output, read back: fill colors and exact edges, rounded corners and their anti-aliasing, strokes, clipping, gray, alpha, images and partial updates, YUV (BT.601 red, green, blue and white; BT.709 full range; grayed), text stems and their anti-aliased edges, grayed text, cached = uncached pixel for pixel, 192 dpi |
| `tests/media.c` | 11 tests, 54 checks | hxu_media with a made-up decoder on hxmix's timer output: pictures never early and at most a frame late, the clock never backwards, four players at once (one without a lane), video alone, sound alone, closing mid-play, a decoder error; pausing (the clock holds, resumes where it stopped), seeking forward, after the end and while paused, 25 seeks in a burst, seeking video alone, with a decoder slow after seeks to check the sound waits for the picture; clean under TSan |
| `tests/audio.c` | 6 tests, 20 checks | hxu_audio on hxmix's timer output: init and a second init refused, a WAV that plays and ends, a broken one refused, a packed one that plays after its WAV is scribbled over and freed, a player taking the UI's mixer by default (and a silent one on wall time), close and init again, `hxu_close` stopping it mid-play; no leaks, and clean under TSan |
| `make test-ffmpeg` | 4 tests, 22 checks each, + self-tests | a generated clip whose flashes and beeps start together (H.264 with B-frames, AAC): the adapter times each pair within 0.1 ms and gives every frame, as YUV and as RGBA, and again after seeking back; then the player plays it both ways with real sound, pauses, seeks, and shows each picture within a refresh of the sound throughout; again through the codec packs, and with the GPU's pictures turned down (shown as copies) |
| `make test-gpu` | 2 tests, 11 checks each | zero-copy video (`tests/gpu.c`): the hw pack's pictures of an H.264 and a 10-bit HEVC clip drawn straight from the GPU, against the same pictures copied back and drawn from memory, read back from the window: every picture stays on the GPU, the two match, every GPU picture is released and no file descriptor is left open (VAAPI on a PC; the V4L2 pack on a Pi, `GPU_CLIPS=h264`) |
| `make test-v4l2` | 5 tests, 29 checks | the V4L2 pack against the kernel's vicodec test driver (`sudo modprobe vicodec`), which behaves as the Pi's decoder does: pictures copied out and as DMA-BUFs read back, each within 0.6 levels of what went into vicodec's encoder, times through intact (negative ones too), draining, a seek, a size change mid-stream with pictures held across it, closing with pictures still out, no file descriptor left; then the DMA-BUFs drawn through hxui's EGL import, matching the copies exactly |
| `make test-transparent` | 2 tests, 16 checks | a transparent window over a magenta one on this desktop: a screen grab shows magenta through the clear parts, the opaque disc, the half-clear blend and soft edges; the input shape covers the disc and the bar but not the disc's corners or the clear rest, and follows when the disc is hidden. (`transparent.exe` checks clicks with `WindowFromPoint` on Windows; under Wine, which ignores layered alpha there, it skips that). The screen grab can catch the desktop before the compositor shows the windows, so hxci tries it up to three times and calls a pass after a failure FLAKY |
| `make test-kms` | 33 tests, 91 checks | `gl` and `shapes_gl` through the KMS platform's GBM/EGL path, offscreen on the render node (their binaries run alone, not through hxci) |
| `tests/sdl3_embed.c` | 18 checks | (a plain program still, not an hxtests binary) hxui inside an SDL program (`make test-sdl3`): blended over the program's own frame (clear where it draws nothing, opaque and half-alpha surfaces, exact edges at its own size); the program's events split between it and the UI (a press on a surface and its release off it are the UI's, a press on empty space the program's, keys once something is focused); an unchanged UI not drawn again; following a resize. `make test-sdl3` also runs `gl` and `shapes_gl` on SDL_GPU |
| `demo --selftest` | | replays a script through the demo's own buttons, slider and text field and checks the state it leaves |

## Status

Milestones 1 to 3 (core, text, KMS) and Windows, tested on X11 (Cinnamon, AMD with Mesa). The KMS path is tested offscreen and for screen detection; a full console run on this machine and on a Pi is next.

**Coming next:**
- **Touchpads** (relative handling), **input hotplug**, and **keyboard layouts** beyond US (xkbcommon where it's installed).
- **Circle on bare metal** for the Pi Zero.
- **An input method on KMS** (xkbcommon) for text beyond the built-in US layout.

CC0.
