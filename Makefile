# hxui -- nothing here is needed to use it: add include/ to your include
# path and compile src/hxu_core.c, src/hxu_record.c, src/hxu_text.c, src/hxu_path.c, one platform
# (src/plat_x11.c + src/gfx_gles2.c, or src/plat_null.c) and link
# -ldl -lpthread -lm. This builds the tests and the demo.
#
#   make            tests, then the demo
#   make test       core, text, shapes (headless, sanitized), gl and shapes_gl (need a display),
#                   media (needs hxmix: HXMIX=../hxmix by default)
#   make tsan       core under ThreadSanitizer
#   make demo       examples/demo on X11 + GLES2   (./build/demo)
#   make vector     examples/vector: shapes, paths and gradients, animated (./build/vector)
#   make shaped     examples/shaped: a round clock in a transparent window (./build/shaped)
#   make test-transparent  a transparent window on this desktop: what shows through, what
#                   clicks reach (needs a compositor and the ffmpeg command)
#   make kms        examples/demo full screen on DRM/KMS (./build/demo_kms, from a console)
#   make test-kms   the GPU test through the KMS platform, offscreen on the render node
#   make win        the demo and the GPU test for Windows (MinGW-w64; from Linux it
#                   cross-compiles, on Windows under MSYS2 use: make win WIN_CC=gcc)
#   make test-desktop-gl  the GPU test on desktop OpenGL here: the path Windows takes
#   make player     examples/player: hxu_media + FFmpeg + hxmix on X11 (./build/player file-or-url ...)
#   make player-win the player for Windows, in build/player-win/ with the FFmpeg DLLs it needs:
#                   copy the folder over. Needs an FFmpeg Windows shared build (with MinGW .dll.a
#                   import libs, e.g. FFmpeg-Builds' win64-lgpl-shared) at FFMPEG_WIN=../ffmpeg-win64
#   make test-ffmpeg  the FFmpeg adapter's timing on a generated flash/beep clip, then the
#                   player's own self-test on it (needs the ffmpeg command and a display)
#   make test-v4l2  the V4L2 pack (the Pi's decoder) against the kernel's vicodec test driver:
#                   copied and zero-copy pictures, seeking, a size change (sudo modprobe vicodec)
#   make size       code size per file at -Os
#   make test-sdl3  the GPU tests (gl, shapes_gl) on SDL 3 + SDL_GPU, and sdl3_embed: hxui inside an
#                   SDL program's own frame. Needs SDL 3 (pkg-config sdl3, or set SDL3_CFLAGS and
#                   SDL3_LIBS) and a GPU that takes SPIR-V (Vulkan). MinGW has no sanitizers: SAN=-g
#   make demo-sdl3  examples/demo on SDL 3 (./build/demo_sdl3), sound through HXMIX_OUT
#   make shaders-sdl3  rebuild src/hxu_sdlgpu_spv.h from shaders/ (needs glslc)

CC     ?= cc
CFLAGS ?= -O2
WARN   := -std=c11 -Wall -Wextra -Wshadow
INC    := -Iinclude -Isrc
B      := build
CORE   := src/hxu_core.c src/hxu_record.c src/hxu_text.c src/hxu_path.c
X11    := src/plat_x11.c src/gfx_gles2.c
KMS    := src/plat_kms.c src/gfx_gles2.c
WIN    := src/plat_win32.c src/gfx_gles2.c
WIN_CC ?= x86_64-w64-mingw32-gcc
SAN    := -O1 -g -fsanitize=address,undefined
HXMIX  ?= ../hxmix
HXMIX_OUT ?= $(HXMIX)/out/hxm_out_alsa.c
SDL3_CFLAGS ?= $(shell pkg-config --cflags sdl3 2>/dev/null)
SDL3_LIBS   ?= $(shell pkg-config --libs sdl3 2>/dev/null)
SDL3   := src/plat_sdl3.c src/gfx_sdlgpu.c
MIX    := -I$(HXMIX)/include $(HXMIX)/src/hxmix.c $(HXMIX)/src/hxm_wav.c src/hxu_audio.c

all: test demo

$(B):
	mkdir -p $(B)

$(B)/core: tests/core.c $(CORE) src/plat_null.c src/*.h include/hxui.h | $(B)
	$(CC) $(WARN) $(SAN) $(INC) tests/core.c $(CORE) src/plat_null.c -lpthread -lm -o $@

$(B)/text: tests/text.c $(CORE) src/plat_null.c src/*.h include/hxui.h | $(B)
	$(CC) $(WARN) $(SAN) $(INC) tests/text.c $(CORE) src/plat_null.c -lpthread -lm -o $@

$(B)/gl: tests/gl.c $(CORE) $(X11) src/*.h include/hxui.h | $(B)
	$(CC) $(WARN) $(SAN) $(INC) tests/gl.c $(CORE) $(X11) -ldl -lpthread -lm -o $@

$(B)/media: tests/media.c src/hxu_media.c include/hxu_media.h $(CORE) src/plat_null.c | $(B)
	$(CC) $(WARN) $(SAN) $(INC) tests/media.c src/hxu_media.c $(CORE) src/plat_null.c $(MIX) $(HXMIX)/out/hxm_out_null.c -lpthread -lm -o $@

$(B)/audio: tests/audio.c src/hxu_audio.c include/hxu_audio.h src/hxu_media.c $(CORE) src/plat_null.c | $(B)
	$(CC) $(WARN) $(SAN) $(INC) tests/audio.c src/hxu_media.c $(CORE) src/plat_null.c $(MIX) $(HXMIX)/out/hxm_out_null.c -lpthread -lm -o $@

$(B)/shapes: tests/shapes.c tests/shapes.h $(CORE) src/plat_null.c src/*.h include/hxui.h | $(B)
	$(CC) $(WARN) $(SAN) $(INC) tests/shapes.c $(CORE) src/plat_null.c -lpthread -lm -o $@

$(B)/shapes_gl: tests/shapes_gl.c tests/shapes.h $(CORE) $(X11) src/*.h include/hxui.h | $(B)
	$(CC) $(WARN) $(SAN) $(INC) tests/shapes_gl.c $(CORE) $(X11) -ldl -lpthread -lm -o $@

test: $(B)/core $(B)/text $(B)/shapes $(B)/gl $(B)/shapes_gl $(B)/media $(B)/audio
	$(B)/core
	$(B)/text
	$(B)/shapes
	$(B)/media
	$(B)/audio
	ASAN_OPTIONS=detect_leaks=0 $(B)/gl      # the GL driver's own allocations aren't ours
	ASAN_OPTIONS=detect_leaks=0 $(B)/shapes_gl

# setarch -R: newer kernels randomise mmap more than TSan accepts
tsan: | $(B)
	$(CC) $(WARN) -O1 -g -fsanitize=thread $(INC) tests/core.c $(CORE) src/plat_null.c -lpthread -lm -o $(B)/core_tsan
	setarch -R $(B)/core_tsan
	$(CC) $(WARN) -O1 -g -fsanitize=thread $(INC) tests/media.c src/hxu_media.c $(CORE) src/plat_null.c $(MIX) $(HXMIX)/out/hxm_out_null.c -lpthread -lm -o $(B)/media_tsan
	setarch -R $(B)/media_tsan
	$(CC) $(WARN) -O1 -g -fsanitize=thread $(INC) tests/audio.c src/hxu_media.c $(CORE) src/plat_null.c $(MIX) $(HXMIX)/out/hxm_out_null.c -lpthread -lm -o $(B)/audio_tsan
	setarch -R $(B)/audio_tsan

demo: | $(B)
	$(CC) $(WARN) $(CFLAGS) $(INC) examples/demo.c $(CORE) $(X11) $(MIX) $(HXMIX)/out/hxm_out_alsa.c -ldl -lpthread -lm -o $(B)/demo
	$(B)/demo --selftest

shaped: | $(B)
	$(CC) $(WARN) $(CFLAGS) $(INC) examples/shaped.c $(CORE) $(X11) -ldl -lpthread -lm -o $(B)/shaped

test-transparent: | $(B)
	$(CC) $(WARN) $(SAN) $(INC) tests/transparent.c $(CORE) $(X11) -ldl -lpthread -lm -o $(B)/transparent
	ASAN_OPTIONS=detect_leaks=0 $(B)/transparent

kms: | $(B)
	$(CC) $(WARN) $(CFLAGS) $(INC) examples/demo.c $(CORE) $(KMS) $(MIX) $(HXMIX)/out/hxm_out_alsa.c -ldl -lpthread -lm -o $(B)/demo_kms

test-kms: | $(B)
	$(CC) $(WARN) $(SAN) $(INC) tests/gl.c $(CORE) $(KMS) -ldl -lpthread -lm -o $(B)/gl_kms
	HXU_KMS_OFFSCREEN=1 ASAN_OPTIONS=detect_leaks=0 $(B)/gl_kms
	$(CC) $(WARN) $(SAN) $(INC) tests/shapes_gl.c $(CORE) $(KMS) -ldl -lpthread -lm -o $(B)/shapes_kms
	HXU_KMS_OFFSCREEN=1 ASAN_OPTIONS=detect_leaks=0 $(B)/shapes_kms

FFMPEG := -lavformat -lavcodec -lswresample -lswscale -lavutil
player: | $(B)
	$(CC) $(WARN) $(CFLAGS) $(INC) -Imedia examples/player.c media/hxu_ffmpeg.c media/hxc_load.c src/hxu_media.c $(CORE) $(X11) \
		$(MIX) $(HXMIX)/out/hxm_out_alsa.c $(FFMPEG) -ldl -lpthread -lm -o $(B)/player

$(B)/sync.mp4: | $(B)
	ffmpeg -v error -y -f lavfi -i "color=c=black:s=640x360:r=30:d=4,format=yuv420p,geq=lum='if(gte(T\,0.5)*lt(mod(T-0.5\,1)\,0.03)\,235\,16)':cb=128:cr=128" \
		-f lavfi -i "aevalsrc='if(gte(t,0.5)*lt(mod(t-0.5,1),0.05),0.5*sin(2*PI*1000*t),0)':s=48000:d=4,aformat=channel_layouts=stereo" \
		-c:v libx264 -bf 3 -pix_fmt yuv420p -c:a aac -b:a 128k -shortest $@

test-ffmpeg: $(B)/sync.mp4 player
	$(CC) $(WARN) $(SAN) $(INC) -Imedia -I$(HXMIX)/include tests/ffmpeg.c media/hxu_ffmpeg.c media/hxc_load.c $(FFMPEG) -ldl -lpthread -o $(B)/ffmpeg
	$(B)/ffmpeg $(B)/sync.mp4
	$(B)/ffmpeg $(B)/sync.mp4 rgba
	$(B)/player --selftest $(B)/sync.mp4
	$(B)/player --selftest --rgba $(B)/sync.mp4
	@test -f $(B)/packs/linux-x86_64/packs.txt || { echo "no packs built: make -C packs packs.txt, then the packs runs"; exit 1; }
	$(B)/ffmpeg $(B)/sync.mp4 $(B)/packs/linux-x86_64
	$(B)/ffmpeg $(B)/sync.mp4 rgba $(B)/packs/linux-x86_64
	$(B)/player --selftest --packs $(B)/packs/linux-x86_64 $(B)/sync.mp4
	$(B)/player --selftest --rgba --packs $(B)/packs/linux-x86_64 $(B)/sync.mp4
	@# the window turning the GPU's pictures down: the adapter reads them back and shows copies
	@if test -f $(B)/packs/linux-x86_64/hxc_hw.so; then echo "HXU_MEDIA_REFUSE_GPU=1 player --selftest --packs ..."; \
		HXU_MEDIA_REFUSE_GPU=1 $(B)/player --selftest --packs $(B)/packs/linux-x86_64 $(B)/sync.mp4; fi

# zero-copy video: the hw pack's pictures drawn from the GPU against copies (needs VAAPI)
$(B)/gpu-h264.mp4: | $(B)
	ffmpeg -v error -y -f lavfi -i "testsrc2=s=640x360:r=30:d=2" -c:v libx264 -pix_fmt yuv420p $@
$(B)/gpu-hevc10.mp4: | $(B)
	ffmpeg -v error -y -f lavfi -i "testsrc2=s=640x360:r=30:d=2" -c:v libx265 -x265-params log-level=error -pix_fmt yuv420p10le $@
# On a Pi, the V4L2 pack stands in for the hw pack, and only H.264 has a decoder: make test-gpu GPU_CLIPS=h264
PACKDIR   ?= $(B)/packs/linux-$(shell uname -m)
GPU_CLIPS ?= h264 hevc10
test-gpu: $(foreach c,$(GPU_CLIPS),$(B)/gpu-$(c).mp4)
	@test -f $(PACKDIR)/hxc_hw.so -o -f $(PACKDIR)/hxc_v4l2.so || \
		{ echo "no hardware pack in $(PACKDIR): make -C packs PACK=hw (or PACK=v4l2) && make -C packs packs.txt"; exit 1; }
	$(CC) $(WARN) $(SAN) $(INC) -Imedia tests/gpu.c media/hxc_load.c $(CORE) $(X11) -lavformat -lavcodec -lavutil \
		-ldl -lpthread -lm -o $(B)/gpu
	ASAN_OPTIONS=detect_leaks=0 $(B)/gpu $(PACKDIR) $(foreach c,$(GPU_CLIPS),$(B)/gpu-$(c).mp4)

# the V4L2 pack on this PC: vicodec stands in for the Pi's decoder (skips if it isn't loaded)
test-v4l2: | $(B)
	$(MAKE) -C packs PACK=v4l2
	$(CC) $(WARN) $(SAN) $(INC) -Imedia -DWITH_HXUI tests/v4l2.c media/hxc_load.c $(CORE) $(X11) -ldl -lpthread -lm -o $(B)/v4l2
	ASAN_OPTIONS=detect_leaks=0 $(B)/v4l2 $(B)/packs/linux-x86_64

FFMPEG_WIN ?= ../ffmpeg-win64
FFLIBS_WIN := $(foreach l,avformat avcodec swresample swscale avutil,$(FFMPEG_WIN)/lib/lib$(l).dll.a)
player-win: | $(B)
	$(WIN_CC) $(WARN) $(CFLAGS) $(INC) -Imedia -I$(HXMIX)/include -I$(FFMPEG_WIN)/include examples/player.c media/hxu_ffmpeg.c media/hxc_load.c \
		src/hxu_media.c $(CORE) $(WIN) $(HXMIX)/src/hxmix.c $(HXMIX)/src/hxm_wav.c src/hxu_audio.c $(HXMIX)/out/hxm_out_wasapi.c -static $(FFLIBS_WIN) \
		-lole32 -lgdi32 -luser32 -lpthread -lm -o $(B)/player.exe
	rm -rf $(B)/player-win && mkdir -p $(B)/player-win
	cp $(B)/player.exe $(B)/player-win/
	for d in avformat avcodec swresample swscale avutil; do cp $(FFMPEG_WIN)/bin/$$d-*.dll $(B)/player-win/; done
	if [ -f $(B)/packs/win64/hxc_basic.dll ]; then mkdir -p $(B)/player-win/packs && cp $(B)/packs/win64/*.dll $(B)/player-win/packs/ && \
		cp $(B)/packs/linux-x86_64/packs.txt $(B)/player-win/packs/; fi
	@du -sh $(B)/player-win

win: | $(B)
	$(WIN_CC) $(WARN) $(CFLAGS) $(INC) examples/demo.c $(CORE) $(WIN) $(MIX) $(HXMIX)/out/hxm_out_wasapi.c -static -lole32 -lgdi32 -luser32 -lm -o $(B)/demo.exe
	$(WIN_CC) $(WARN) $(CFLAGS) $(INC) tests/gl.c $(CORE) $(WIN) -static -lgdi32 -luser32 -o $(B)/gl.exe
	$(WIN_CC) $(WARN) $(CFLAGS) $(INC) tests/shapes_gl.c $(CORE) $(WIN) -static -lgdi32 -luser32 -o $(B)/shapes_gl.exe
	$(WIN_CC) $(WARN) $(CFLAGS) $(INC) examples/vector.c $(CORE) $(WIN) -static -lgdi32 -luser32 -lm -o $(B)/vector.exe
	$(WIN_CC) $(WARN) $(CFLAGS) $(INC) examples/shaped.c $(CORE) $(WIN) -static -lgdi32 -luser32 -lm -o $(B)/shaped.exe
	$(WIN_CC) $(WARN) $(CFLAGS) $(INC) tests/transparent.c $(CORE) $(WIN) -static -lgdi32 -luser32 -o $(B)/transparent.exe

vector: | $(B)
	$(CC) $(WARN) $(CFLAGS) $(INC) examples/vector.c $(CORE) $(X11) -ldl -lpthread -lm -o $(B)/vector

test-desktop-gl: $(B)/gl $(B)/shapes_gl
	HXU_GL=desktop ASAN_OPTIONS=detect_leaks=0 $(B)/gl
	HXU_GL=desktop ASAN_OPTIONS=detect_leaks=0 $(B)/shapes_gl

test-sdl3: | $(B)
	$(CC) $(WARN) $(SAN) $(INC) $(SDL3_CFLAGS) tests/gl.c $(CORE) $(SDL3) $(SDL3_LIBS) -lm -o $(B)/gl_sdl3
	$(CC) $(WARN) $(SAN) $(INC) $(SDL3_CFLAGS) tests/shapes_gl.c $(CORE) $(SDL3) $(SDL3_LIBS) -lm -o $(B)/shapes_sdl3
	$(CC) $(WARN) $(SAN) $(INC) $(SDL3_CFLAGS) tests/sdl3_embed.c $(CORE) $(SDL3) $(SDL3_LIBS) -lm -o $(B)/sdl3_embed
	ASAN_OPTIONS=detect_leaks=0 $(B)/gl_sdl3
	ASAN_OPTIONS=detect_leaks=0 $(B)/shapes_sdl3
	ASAN_OPTIONS=detect_leaks=0 $(B)/sdl3_embed

demo-sdl3: | $(B)
	$(CC) $(WARN) $(CFLAGS) $(INC) $(SDL3_CFLAGS) examples/demo.c $(CORE) $(SDL3) $(MIX) $(HXMIX_OUT) $(SDL3_LIBS) -lm -o $(B)/demo_sdl3
	$(B)/demo_sdl3 --selftest

shaders-sdl3:
	tools/sdlgpu_shaders.sh

size: | $(B)
	@for f in hxu_core hxu_record hxu_text hxu_path gfx_gles2 plat_x11 plat_kms plat_null; do \
		$(CC) $(WARN) -Os $(INC) -c src/$$f.c -o $(B)/$$f.os; done
	size $(B)/*.os

clean:
	rm -rf $(B)

.PHONY: test-sdl3 demo-sdl3 shaders-sdl3 vector test-gpu test-v4l2 shaped test-transparent player-win test-ffmpeg player all test tsan demo kms test-kms win test-desktop-gl size clean
