# Codec packs

Decoders in small shared libraries, loaded when a stream needs them. Each pack has its own trimmed copy of FFmpeg's libavcodec and libavutil, linked in statically, and exports a single symbol, `hxc_pack`. The interface is in [../media/hxc_pack.h](../media/hxc_pack.h) and the loader is [../media/hxc_load.c](../media/hxc_load.c). Packets, pictures (8-bit I420) and sound (int16) cross it as plain C structs, so packs built from different FFmpeg versions, or from something else entirely, can be mixed.

```
make                        pack 1 for this machine     -> ../build/packs/linux-x86_64/hxc_basic.so + packs.txt
make TARGET=linux-aarch64   Pi Zero 2 (Cortex-A53, 64-bit)
make TARGET=linux-armv6     Pi Zero (ARM1176)           -- see the toolchain note below
make TARGET=win64           hxc_basic.dll
make bench FILE=clip.mp4    the pack against the same decoders linked in statically, without PIC
```

The FFmpeg source is expected at `../../ffmpeg-src/ffmpeg-8.1`; set `FFSRC` to use another location. `packs.txt` is the master list mapping each codec to its pack. It is generated from what the packs themselves report, so the list can't disagree with the packs.

## The packs, most needed first

| Pack | Codecs | Covers |
|---|---|---|
| 1 basic | H.264, AAC, MP3, FLAC, PCM | Most MP4 files, HLS and web streams, music |
| 2 web | VP8, VP9, Opus, Vorbis | WebM |
| 3 broadcast | MPEG-1/2, MPEG-4 part 2, H.263, MP2, AC-3/E-AC-3 | TV, DVD, DivX/Xvid |
| 4 modern | HEVC, AV1 | Newer files. Too heavy for the Zero to decode in software |
| 5 legacy | the rest | |

Only pack 1 is built so far. Codecs that share code inside FFmpeg go in the same pack, so the shared code isn't duplicated. For example, MPEG-1/2, MPEG-4 part 2 and H.263 all use the mpegvideo code.

## Pack 1, measured (FFmpeg 8.1)

Stripped size, including the pack's own copy of libavutil:

| Target | Size |
|---|---|
| x86-64 | 2.85 MB |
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

## Toolchain note: Pi Zero (ARMv6)

FFmpeg is configured for the ARM1176 with NEON, Thumb-2 and VFPv3 turned off. The flags are in the Makefile because Ubuntu's `arm-linux-gnueabihf` compiler targets ARMv7 by default. That compiler's own startup files and libgcc helpers are still ARMv7 Thumb-2 code, though, and each pack links some of them in. **So a `linux-armv6` pack from Ubuntu's toolchain is good for measuring size but won't run on a real Zero.** To get one that runs:
- build on the Zero itself under Pi OS, or with a Raspberry Pi ARMv6 cross toolchain; or
- for Circle, use the ARM GNU toolchain (`arm-none-eabi`) that Circle already uses. Its libraries are built for older ARM cores and run on the ARM1176.

The Zero 2 (`linux-aarch64`) has no such problem.
