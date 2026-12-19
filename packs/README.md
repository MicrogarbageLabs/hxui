# Codec packs

Decoders in small shared libraries, loaded when a stream needs them. Each pack has its own trimmed copy of FFmpeg's libavcodec and libavutil, linked in statically, and exports a single symbol, `hxc_pack`. The interface is in [../media/hxc_pack.h](../media/hxc_pack.h) and the loader is [../media/hxc_load.c](../media/hxc_load.c). Packets, pictures (8-bit I420) and sound (int16) cross it as plain C structs, so packs built from different FFmpeg versions, or from something else entirely, can be mixed.

```
make                        pack 1 for this machine     -> ../build/packs/linux-x86_64/hxc_basic.so + packs.txt
make TARGET=linux-aarch64   Pi Zero 2 (Cortex-A53, 64-bit)
make TARGET=linux-armv6     Pi Zero (ARM1176)           -- see the toolchain note below
make TARGET=win64           hxc_basic.dll
make PACK=v4l2              the board's own decoder through V4L2 (no FFmpeg; Linux)
make bench FILE=clip.mp4    the pack against the same decoders linked in statically, without PIC
```

The FFmpeg source is expected at `../../ffmpeg-src/ffmpeg-8.1`; set `FFSRC` to use another location. `packs.txt` is the master list mapping each codec to its pack. It is generated from what the packs themselves report, so the list can't disagree with the packs.

## Using them

The FFmpeg adapter takes a packs folder: `hxu_ffmpeg_opts.packs = "packs"`. FFmpeg then only opens and demuxes, and each stream is decoded by the pack `packs.txt` names for its codec. A codec with no pack is left out, and the reason goes to stderr. The player does the same with `--packs DIR`:

```
make -C packs packs.txt && make player
build/player --packs build/packs/linux-x86_64 movie.mp4
make player-win            # copies build/packs/win64/*.dll and packs.txt into build/player-win/packs
```

`make test-ffmpeg` runs the adapter test and the player's self-test (A/V sync, pause, seek) both with FFmpeg's decoders and with the packs. All pass on Linux and, through Wine, on Windows. For now the player still links FFmpeg's full libavcodec, because libavformat depends on it. A trimmed core build (demuxers, parsers and swscale, no decoders) is the next step for size.

## The packs, most needed first

| Pack | Codecs | Covers |
|---|---|---|
| 1 basic | H.264, AAC, MP3, FLAC, PCM | Most MP4 files, HLS and web streams, music |
| 2 web | VP8, VP9, Opus, Vorbis | WebM |
| 3 broadcast | MPEG-1/2, MPEG-4 part 2, H.263, MP2, AC-3/E-AC-3 | TV, DVD, DivX/Xvid |
| 4 modern | HEVC, AV1 | Newer files. Too heavy for the Zero to decode in software |
| 5 legacy | the rest | |

Each platform also gets a hardware pack: `hxc_hw` for a PC's GPU, and `hxc_v4l2` for a board's own decoder (the Raspberry Pi's); see below. Only pack 1 and the two hardware packs are built so far. Codecs that share code inside FFmpeg go in the same pack, so the shared code isn't duplicated. For example, MPEG-1/2, MPEG-4 part 2 and H.263 all use the mpegvideo code.

## Pack 1, measured (FFmpeg 8.1)

Stripped size, including the pack's own copy of libavutil:

| Target | Size |
|---|---|
| x86-64 | 2.85 MB |
| Windows x64 (.dll) | 3.05 MB |

The hw pack is 5.8 MB on Linux and 6.0 MB on Windows. It holds HEVC, VP9 and AV1 as well as H.264, plus the hwaccels.
| Pi Zero 2 (aarch64) | 2.36 MB |
| Pi Zero (ARMv6) | 2.08 MB |

Decode speed, single-threaded, on a Ryzen 3 2200G. The two builds use the same decoders and the same wrapper, and give byte-identical output:

| Stream | Pack (PIC, loaded with dlopen) | Static, no PIC | Cost of PIC |
|---|---|---|---|
| H.264 1080p, 35 Mbit/s | 51.2 fps | 53.3 fps | 3.9% |
| H.264 480p | 338 fps | 348 fps | 2.8% |
| MP3 192k | 597x real time | 601x | noise |
| AAC 128k | 1486x real time | 1482x | noise |

The whole H.264 cost comes from PIC code generation, not from loading a library. The same PIC code linked into a PIE executable is just as slow. Ubuntu builds programs as PIE by default, so a normal FFmpeg build there pays this too. If it ever matters, packs can be linked as non-PIC code with their relocation records kept and relocated at load time, the way Windows DLLs work. Loading the pack takes 0.3 ms.

Correctness:
- **H.264:** 4:2:0, 10-bit 4:2:0, 10-bit 4:2:2 and 4:4:4 are bit-exact across x86-64, ARMv6 and AArch64 (ARM run under qemu). After conversion to 8-bit 4:2:0 they match FFmpeg's area-averaging scaler within one level.
- **MP3:** bit-exact across architectures.
- **AAC:** decoded in floating point, so the last bit can differ by architecture; within one level of FFmpeg's int16 output.
- **Priming:** audio starts and ends exactly where FFmpeg's does, with encoder priming trimmed (`hxc_packet.skip_start`).

## The hardware pack (`make PACK=hw`)

H.264, HEVC, VP9 and AV1 decoded on the GPU:

| Platform | APIs | Needs |
|---|---|---|
| Linux | VAAPI (Intel, AMD), then NVDEC | `libva-dev` to build; `libva`, `libva-drm` and a VA driver to run |
| Windows | D3D11VA (any vendor), then NVDEC | nothing beyond Windows itself |

NVDEC builds from NVIDIA's header-only `nv-codec-headers` (`NVHDR`, default `../../ffmpeg-src/nvhdr`) and loads NVIDIA's driver libraries at run time.

**How it decides.** Each video decoder opens the first GPU decoder that works. Pictures are copied back from the GPU (NV12, or P010 for 10-bit) and converted to I420. FFmpeg's hwaccels are built on its software decoders, so the same pack decodes in software in two cases: when no GPU decoder opens, and when the GPU turns a stream down (a profile it lacks). AV1 is the exception, because FFmpeg's own AV1 decoder is hardware-only. With no GPU AV1, the pack refuses to open it, so the next pack listed for `av1` gets a turn; a software AV1 pack (dav1d) doesn't exist yet. In `packs.txt` the hw pack comes first, then the V4L2 pack, and pack 1 follows as the fallback for H.264 if the hw pack won't load at all (no libva, for instance).

**Settings.**
- `HXC_HW=0` keeps the pack to software.
- `HXC_VERBOSE=1` lets FFmpeg report what it's doing.
- `HXU_VERBOSE=1` makes the player print which pack and backend each stream uses.

**Results on a Ryzen 3 2200G (Vega 8, Mesa radeonsi), 1080p, one thread:**

| Stream | GPU (VAAPI) | Software (same pack) |
|---|---|---|
| H.264 35 Mbit/s | 230 fps, 2.7 ms CPU a frame | 51 fps, 20 ms CPU a frame |
| HEVC 8-bit | 151 fps, 4.2 ms | 146 fps, 6.8 ms |
| HEVC 10-bit | 87 fps | 74 fps |
| VP9 | 128 fps, 3.4 ms | 140 fps, 7.1 ms |

- **Output is bit-identical** to the software decoders for all four streams, 10-bit HEVC included.
- **What hardware decoding buys is CPU time, not speed.** At 30 fps, the 35 Mbit/s H.264 clip takes about 8% of one core on the GPU against 60% in software.
- **The pack maps the GPU's image and converts straight from it.** `av_hwframe_transfer_data` first copies the whole frame once more, and switching away from it halved the CPU cost.
- **On Windows under Wine** there's no D3D11 video decoder, so the pack runs in software, and the player's self-tests pass that way. D3D11VA and NVDEC still need checking on real hardware.

### Zero-copy (Linux)

By default the player leaves the GPU's pictures on the GPU (`--copy` turns this off):
1. The hw pack exports each VAAPI surface as DMA-BUFs (`hxc_frame.gpu`, asked for with `hxc_params.gpu`).
2. `hxu_media` queues the picture as it is (`hxu_media_emit_gpu`).
3. hxui imports the two planes through EGL (`EGL_EXT_image_dma_buf_import`) into textures and draws them with an NV12 shader (`hxu_image_update_gpu`).

The decoder keeps its surface until hxui replaces the picture and releases it.

**Fallbacks to copies:**
- **Per frame:** RGBA mode, or a failed export.
- **For the whole window:** an EGL that can't import DMA-BUFs (`hxu_gpu_pictures` returns 0). Windows is in this case for now.

**Measured:** `make test-gpu` draws every 10th frame both ways and reads the window back:
- **8-bit H.264:** identical to the copied frames.
- **10-bit HEVC:** within 2 levels, mean 0.09. The copied frames are rounded to 8 bits first; zero-copy keeps all 10.
- **Cleanup:** every picture is released and no file descriptor is left open.
- **CPU:** the player's self-test on the 1080p H.264 clip (6.3 s of playback, with sound and UI) used:

| Decoding | CPU |
|---|---|
| Software | 6.3 s |
| GPU, frames copied back | 1.5 s |
| GPU, zero-copy | 0.6 s |

**If the window won't import them** (an EGL that turns down a format, a pitch or a buffer it can't reach), hxu_media notes it once on stderr, and the adapter maps each later picture's DMA-BUF and passes it on as a copy. It can only do that for linear pictures; tiled ones are dropped. `HXU_MEDIA_REFUSE_GPU=1` forces this, and `make test-ffmpeg` runs the player's self-test that way.

**Next steps:**
- **Windows zero-copy:** D3D11 textures into GL through `WGL_NV_DX_interop2`.
- **Rockchip:** its decoders are stateless V4L2 (the request API, `hantro`/`rkvdec`), which this V4L2 pack doesn't speak, or rkmpp. Either produces DMA-BUFs, so the zero-copy path carries over.

## The V4L2 pack (`make PACK=v4l2`): the board's own decoder

`hxc_v4l2.c` drives a Linux memory-to-memory video decoder directly: the Raspberry Pi's `bcm2835-codec` (`/dev/video10`, H.264 on the Zero 2), and the other *stateful* decoders (Amlogic, Qualcomm Venus, Samsung MFC, i.MX). It has no FFmpeg in it: 27 KB on x86-64, 23 KB for the Zero 2 (`make TARGET=linux-aarch64 PACK=v4l2`).

- **Codecs:** it lists H.264, HEVC, VP8, VP9, MPEG-2, MPEG-4 part 2 and MJPEG, and opens a stream only if a device takes it. Otherwise the next pack in `packs.txt` gets it: the Zero 2 has no HEVC decoder, so HEVC goes to software.
- **Packets:** MP4's length-prefixed NAL units are rewritten as Annex B, with the parameter sets from `avcC`/`hvcC` sent first and again after each seek.
- **Zero-copy:** the device writes NV12 into its own buffers. Each picture is exported as a DMA-BUF (`VIDIOC_EXPBUF`) and goes back to the device when hxui releases it. There are 6 buffers beyond the device's minimum, for the player's queue and the picture on screen.
- **Copies:** when the window can't take GPU pictures, the device writes I420 (the Pi's can), and the planes are handed over without conversion. Otherwise NV12 is split here. On a Pi these buffers are uncached, so reading them back is slow. Zero-copy is the path meant for it.
- **Timing:** times travel through the device as sequence numbers in the buffers' timestamps and are looked up on the way out. Any pts comes back exactly, negative or unknown ones included.
- **The stream protocol:** the picture buffers are set up when the device reports the stream's size, and set up again at a new size mid-stream. Pictures the caller holds from before stay valid: their buffers are orphaned and kept alive by their DMA-BUFs. A seek restarts both queues. Draining is `V4L2_DEC_CMD_STOP`, until the picture marked last.
- **Settings:** `HXC_V4L2_DEVICE=/dev/videoN` picks the device; `HXC_VERBOSE=1` says which device, the format and size, and why a stream won't go.

**Tested without a Pi.** `make test-v4l2` runs the pack against the kernel's `vicodec` driver (`sudo modprobe vicodec`), a virtual stateful encoder and decoder for its own FWHT codec, which the pack also accepts for this purpose. The test encodes generated pictures with vicodec, decodes them through the pack and checks:
- both modes;
- times, draining and seeking;
- a size change with pictures held across it;
- closing the decoder while pictures are still held;
- file descriptors;
- drawing through hxui's EGL import, which matches the copies exactly.

It passes with vicodec loaded both ways: single-planar, as the Pi's decoder is, and `multiplanar=1`, as most other boards' decoders are.

Two findings from this machine's AMD GPU:
- **EGL rejects linear planes whose pitch isn't a multiple of 256 bytes.** vicodec's 640-pixel rows weren't accepted until the test used 768.
- **The player then falls back to copies** (see above).

The Pi's decoder pads its rows to 32 bytes. Whether vc4's EGL takes its R8/GR88 planes is the first thing to check on the Zero 2.

**On the Zero 2:**
```
make -C packs TARGET=linux-aarch64 PACK=v4l2     # or natively on the Pi: make -C packs PACK=v4l2
make -C packs packs.txt                          # natively: v4l2 first, basic as the fallback
make test-gpu GPU_CLIPS=h264                     # zero-copy against copies, read back from the window
HXU_VERBOSE=1 HXC_VERBOSE=1 build/player --packs build/packs/linux-aarch64 movie.mp4
```
- Unverified until then: vc4 importing R8/GR88 planes; the CMA memory for 1080p (about 3 MB a picture, 10 to 14 pictures); and that `bcm2835-codec` reports the stream's size before its first picture, as the protocol says.
- If vc4 won't import the planes, the player falls back to copies, which are slow there. The next step would then be importing NV12 as one external image (`samplerExternalOES`), which vc4 is known to take.

## Toolchain note: Windows

The Windows build leaves out `-fdata-sections`. With it, MinGW's GCC puts FFmpeg's zero-filled tables (FFT tables and a film-grain table) in `.data$name` sections instead of `.bss`, which makes the DLL 2.3 MB larger.

## Toolchain note: Pi Zero (ARMv6)

FFmpeg is configured for the ARM1176 with NEON, Thumb-2 and VFPv3 turned off. The flags are in the Makefile because Ubuntu's `arm-linux-gnueabihf` compiler targets ARMv7 by default. That compiler's own startup files and libgcc helpers are still ARMv7 Thumb-2 code, though, and each pack links some of them in. **So a `linux-armv6` pack from Ubuntu's toolchain is good for measuring size but won't run on a real Zero.** To get one that runs:
- build on the Zero itself under Pi OS, or with a Raspberry Pi ARMv6 cross toolchain; or
- for Circle, use the ARM GNU toolchain (`arm-none-eabi`) that Circle already uses. Its libraries are built for older ARM cores and run on the ARM1176.

The Zero 2 (`linux-aarch64`) has no such problem.
