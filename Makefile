# hxui -- nothing here is needed to use it: add include/ to your include
# path and compile src/hxu_core.c, src/hxu_record.c, src/hxu_text.c, src/hxu_path.c, one platform
# (src/plat_x11.c + src/gfx_gles2.c, or src/plat_null.c) and link
# -ldl -lpthread -lm. This builds the tests and the demo.
#
#   make            tests, then the demo
#   make test       core, text, shapes, media, audio and gl, shapes_gl, sanitized, run by hxci
#                   (HXCI=../hxci: built into build/hxci). No windows: the GL suites draw offscreen
#                   (src/plat_headless.c; on the GPU, or in software where there's none, as in CI).
#                   GL_PLAT=x11 draws them in real windows on this desktop instead.
#                   On Windows it runs under MSYS2 (MinGW gcc): no sanitizers, the GL suites in
#                   Win32 windows; HXUI_WINDOWS=1 CC=x86_64-w64-mingw32-gcc cross-builds the same.
#                   media and audio need hxmix (HXMIX=../hxmix). HXCI_ARGS adds options: --affected (only
#                   what changed files reach, from the compilers' depfiles), -j N, --junit FILE
#   make test-alone the same test binaries without hxci: each runs its tests in one process, in order.
#                   Any build/tests/run_tests_* also runs alone: --list, or test names to run just those
#   make tsan       core, media and audio under ThreadSanitizer
#   make demo       examples/demo on X11 + GLES2   (./build/demo)
#   make vector     examples/vector: shapes, paths and gradients, animated (./build/vector)
#   make shaped     examples/shaped: a round clock in a transparent window (./build/shaped)
#   make test-transparent  a transparent window on this desktop: what shows through, what
#                   clicks reach (needs a compositor and the ffmpeg command); by hxci
#   make kms        examples/demo full screen on DRM/KMS (./build/demo_kms, from a console)
#   make test-kms   the GPU tests through the KMS platform, offscreen on the render node
#   make win        the demo and the GPU test for Windows (MinGW-w64; from Linux it
#                   cross-compiles, on Windows under MSYS2 use: make win WIN_CC=gcc)
#   make test-desktop-gl  the GPU tests on desktop OpenGL here: the path Windows takes
#   make player     examples/player: hxu_media + FFmpeg + hxmix on X11 (./build/player file-or-url ...)
#   make player-kms the player full screen on DRM/KMS (./build/player_kms, from a console)
#   make test-gpu-kms  zero-copy video against copies through the KMS platform (a Pi: GPU_CLIPS=h264);
#                   runs alone, not through hxci
#   make player-win the player for Windows, in build/player-win/ with the FFmpeg DLLs it needs:
#                   copy the folder over. Needs an FFmpeg Windows shared build (with MinGW .dll.a
#                   import libs, e.g. FFmpeg-Builds' win64-lgpl-shared) at FFMPEG_WIN=../ffmpeg-win64
#   make test-ffmpeg  the FFmpeg adapter's timing on a generated flash/beep clip (by hxci), then the
#                   player's own self-test on it (needs the ffmpeg command and a display)
#   make test-gpu   zero-copy video: the hw pack's pictures from the GPU against copies (VAAPI); by hxci.
#                   Offscreen too (GL_PLAT), as is test-v4l2's drawing
#   make test-v4l2  the V4L2 pack (the Pi's decoder) against the kernel's vicodec test driver:
#                   copied and zero-copy pictures, seeking, a size change (sudo modprobe vicodec); by hxci
#   make size       code size per file at -Os
#   make test-sdl3  the GPU tests (gl, shapes_gl) on SDL 3 + SDL_GPU, and sdl3_embed: hxui inside an
#                   SDL program's own frame. Needs SDL 3 (pkg-config sdl3, or set SDL3_CFLAGS and
#                   SDL3_LIBS) and a GPU that takes SPIR-V (Vulkan). MinGW has no sanitizers: SAN=-g
#   make demo-sdl3  examples/demo on SDL 3 (./build/demo_sdl3), sound through HXMIX_OUT
#   make shaders-sdl3  rebuild src/hxu_sdlgpu_spv.h from shaders/ (needs glslc)
#   make dist       the release packages in build/dist/: libraries for Linux and Windows (MinGW-w64),
#                   headers and sources (tools/dist.sh; HXMIX for hxmix's headers)

CC     ?= cc
CFLAGS ?= -O2
WARN   := -std=c11 -Wall -Wextra -Wshadow
INC    := -Iinclude -Isrc
B      := build
CORE   := src/hxu_core.c src/hxu_record.c src/hxu_text.c src/hxu_path.c
X11    := src/plat_x11.c src/gfx_gles2.c
KMS    := src/plat_kms.c src/gfx_gles2.c
HEADLESS := src/plat_headless.c src/gfx_gles2.c
# the GL test suites (gl, shapes_gl, gpu, v4l2): headless (no window: Mesa's surfaceless EGL,
# on the GPU or in software) unless GL_PLAT=x11 (real windows on this desktop)
GL_PLAT ?= headless
GLP    := $(if $(filter x11,$(GL_PLAT)),$(X11),$(if $(filter headless,$(GL_PLAT)),$(HEADLESS),$(error GL_PLAT is headless or x11)))
WIN    := src/plat_win32.c src/gfx_gles2.c
WIN_CC ?= x86_64-w64-mingw32-gcc
SAN    := -O1 -g -fsanitize=address,undefined
GLLIBS := -ldl -lpthread -lm
# make test natively on Windows (MSYS2's MinGW gcc), or cross-compiled with HXUI_WINDOWS=1:
# .exe names, no sanitizers (MinGW has none), the GL suites in Win32 windows through WGL
HXUI_WINDOWS ?= $(if $(filter Windows_NT,$(OS)),1)
ifeq ($(HXUI_WINDOWS),1)
EXE    := .exe
SAN    := -O1 -g
GLP    := $(WIN)
GLLIBS := -lgdi32 -luser32 -lpthread -lm
TSTATIC := -static
endif
HXMIX  ?= ../hxmix
HXMIX_OUT ?= $(HXMIX)/out/hxm_out_alsa.c
SDL3_CFLAGS ?= $(shell pkg-config --cflags sdl3 2>/dev/null)
SDL3_LIBS   ?= $(shell pkg-config --libs sdl3 2>/dev/null)
SDL3   := src/plat_sdl3.c src/gfx_sdlgpu.c
MIX    := -I$(HXMIX)/include $(HXMIX)/src/hxmix.c $(HXMIX)/src/hxm_wav.c src/hxu_audio.c
HXCI   ?= ../hxci
TINC   := $(INC) -I$(HXCI)/include
PACKDIR ?= $(B)/packs/linux-$(shell uname -m)

all: test demo

$(B):
	mkdir -p $(B)

# ---- the tests: hxtests binaries (hxci's harness), build/tests/run_tests_<suite> -------------
# Each suite's objects go in build/tests/obj/<suite>/ (a source from ../ as _up/), compiled with
# -MD: each depfile names its object and its test binary, so `hxci run --affected` knows which
# sources reach which binary, and make which objects to rebuild.
T        := $(B)/tests
MIXSRC   := $(HXMIX)/src/hxmix.c $(HXMIX)/src/hxm_wav.c src/hxu_audio.c $(HXMIX)/out/hxm_out_null.c
FFMPEG   := -lavformat -lavcodec -lswresample -lswscale -lavutil
TEST_SUITES := core text shapes media audio gl shapes_gl    # make test
MORE_SUITES := gpu ffmpeg v4l2 transparent                  # their own targets: clips, packs, a driver, a compositor

SRC_core        := tests/core.c $(CORE) src/plat_null.c
SRC_text        := tests/text.c $(CORE) src/plat_null.c
SRC_shapes      := tests/shapes.c $(CORE) src/plat_null.c
SRC_media       := tests/media.c src/hxu_media.c $(CORE) src/plat_null.c $(MIXSRC)
SRC_audio       := tests/audio.c src/hxu_media.c $(CORE) src/plat_null.c $(MIXSRC)
SRC_gl          := tests/gl.c $(CORE) $(GLP)
SRC_shapes_gl   := tests/shapes_gl.c $(CORE) $(GLP)
SRC_gpu         := tests/gpu.c media/hxc_load.c $(CORE) $(GLP)
SRC_ffmpeg      := tests/ffmpeg.c media/hxu_ffmpeg.c media/hxc_load.c
SRC_v4l2        := tests/v4l2.c media/hxc_load.c $(CORE) $(GLP)
SRC_transparent := tests/transparent.c $(CORE) $(X11)

TFLAGS_media    := -I$(HXMIX)/include
TFLAGS_audio    := -I$(HXMIX)/include
TFLAGS_gpu      = -Imedia -DTEST_PACKS='"$(PACKDIR)"'
TFLAGS_ffmpeg   = -Imedia -I$(HXMIX)/include -DTEST_PACKS='"$(PACKDIR)"'
TFLAGS_v4l2     = -Imedia -DWITH_HXUI -DTEST_PACKS='"$(PACKDIR)"'

LIBS_core        := -lpthread -lm
LIBS_text        := -lpthread -lm
LIBS_shapes      := -lpthread -lm
LIBS_media       := -lpthread -lm
LIBS_audio       := -lpthread -lm
LIBS_gl          := $(GLLIBS)
LIBS_shapes_gl   := $(GLLIBS)
LIBS_gpu         := -lavformat -lavcodec -lavutil -ldl -lpthread -lm
LIBS_ffmpeg      := $(FFMPEG) -ldl -lpthread
LIBS_v4l2        := $(GLLIBS)
LIBS_transparent := $(GLLIBS)

test_objs  = $(patsubst %.c,$(T)/obj/$1/%.o,$(subst ../,_up/,$(SRC_$1)))
obj_suite  = $(firstword $(subst /, ,$(patsubst $(T)/obj/%,%,$1)))
obj_source = $(subst _up/,../,$(patsubst $(T)/obj/$(call obj_suite,$1)/%.o,%.c,$1))

$(foreach t,$(TEST_SUITES) $(MORE_SUITES),$(eval $(T)/run_tests_$(t)$(EXE): $(call test_objs,$(t))))
# the GL suites relink when GL_PLAT changes: the stamp's date moves only then
$(foreach t,gl shapes_gl gpu v4l2,$(eval $(T)/run_tests_$(t)$(EXE): $(T)/gl_plat))
$(T)/gl_plat: FORCE
	@mkdir -p $(@D)
	@echo $(GL_PLAT) | cmp -s - $@ 2>/dev/null || echo $(GL_PLAT) > $@
$(T)/run_tests_%$(EXE):
	$(CC) $(SAN) $(filter %.o,$^) $(TSTATIC) $(LIBS_$*) -o $@

.SECONDEXPANSION:
$(T)/obj/%.o: $$(call obj_source,$$@)
	@mkdir -p $(@D)
	$(CC) $(WARN) $(SAN) $(TINC) $(TFLAGS_$(call obj_suite,$@)) -MD -MP -MT $@ -MT $(T)/run_tests_$(call obj_suite,$@)$(EXE) -c $< -o $@

-include $(foreach t,$(TEST_SUITES) $(MORE_SUITES),$(patsubst %.o,%.d,$(call test_objs,$(t))))

# hxci itself, from its sources (its own ./build.sh also runs its self-tests)
HXCI_PLAT := $(if $(EXE),plat_posix.c,plat_win32.c)
HXCI_SRC := $(filter-out $(HXCI)/src/$(HXCI_PLAT),$(wildcard $(HXCI)/src/*.c))
$(B)/hxci$(EXE): $(HXCI_SRC) | $(B)
	@test -n "$(HXCI_SRC)" || { echo "hxci not found at $(HXCI): clone it there, or set HXCI=path (make test-alone runs without it)"; exit 1; }
	$(CC) -std=c99 -O2 -I$(HXCI)/include $(HXCI_SRC) $(if $(EXE),,-pthread) -o $@

test: $(TEST_SUITES:%=$(T)/run_tests_%$(EXE)) $(B)/hxci$(EXE)
	$(B)/hxci$(EXE) run $(TEST_SUITES:%=%/) $(HXCI_ARGS)

test-alone: $(TEST_SUITES:%=$(T)/run_tests_%$(EXE))
	@for t in $(TEST_SUITES); do echo "== $$t"; $(T)/run_tests_$$t || exit 1; done

# setarch -R: newer kernels randomise mmap more than TSan accepts. Each runs its tests in one process.
tsan: | $(B)
	$(CC) $(WARN) -O1 -g -fsanitize=thread $(TINC) tests/core.c $(CORE) src/plat_null.c -lpthread -lm -o $(B)/core_tsan
	setarch -R $(B)/core_tsan
	$(CC) $(WARN) -O1 -g -fsanitize=thread $(TINC) tests/media.c src/hxu_media.c $(CORE) src/plat_null.c $(MIX) $(HXMIX)/out/hxm_out_null.c -lpthread -lm -o $(B)/media_tsan
	setarch -R $(B)/media_tsan
	$(CC) $(WARN) -O1 -g -fsanitize=thread $(TINC) tests/audio.c src/hxu_media.c $(CORE) src/plat_null.c $(MIX) $(HXMIX)/out/hxm_out_null.c -lpthread -lm -o $(B)/audio_tsan
	setarch -R $(B)/audio_tsan

demo: | $(B)
	$(CC) $(WARN) $(CFLAGS) $(INC) examples/demo.c $(CORE) $(X11) $(MIX) $(HXMIX)/out/hxm_out_alsa.c -ldl -lpthread -lm -o $(B)/demo
	$(B)/demo --selftest

shaped: | $(B)
	$(CC) $(WARN) $(CFLAGS) $(INC) examples/shaped.c $(CORE) $(X11) -ldl -lpthread -lm -o $(B)/shaped

test-transparent: $(T)/run_tests_transparent $(B)/hxci
	$(B)/hxci run transparent/ $(HXCI_ARGS)

kms: | $(B)
	$(CC) $(WARN) $(CFLAGS) $(INC) examples/demo.c $(CORE) $(KMS) $(MIX) $(HXMIX)/out/hxm_out_alsa.c -ldl -lpthread -lm -o $(B)/demo_kms

# the same test sources on another platform: their binaries run alone (no hxci: its result cache
# would take them for the X11 builds' results)
test-kms: | $(B)
	$(CC) $(WARN) $(SAN) $(TINC) tests/gl.c $(CORE) $(KMS) -ldl -lpthread -lm -o $(B)/gl_kms
	HXU_KMS_OFFSCREEN=1 $(B)/gl_kms
	$(CC) $(WARN) $(SAN) $(TINC) tests/shapes_gl.c $(CORE) $(KMS) -ldl -lpthread -lm -o $(B)/shapes_kms
	HXU_KMS_OFFSCREEN=1 $(B)/shapes_kms

player: | $(B)
	$(CC) $(WARN) $(CFLAGS) $(INC) -Imedia examples/player.c media/hxu_ffmpeg.c media/hxc_load.c src/hxu_media.c $(CORE) $(X11) \
		$(MIX) $(HXMIX)/out/hxm_out_alsa.c $(FFMPEG) -ldl -lpthread -lm -o $(B)/player

# the same player full screen on DRM/KMS: run it from a text console (see README, "Full screen without X")
player-kms: | $(B)
	$(CC) $(WARN) $(CFLAGS) $(INC) -Imedia examples/player.c media/hxu_ffmpeg.c media/hxc_load.c src/hxu_media.c $(CORE) $(KMS) \
		$(MIX) $(HXMIX)/out/hxm_out_alsa.c $(FFMPEG) -ldl -lpthread -lm -o $(B)/player_kms

$(B)/sync.mp4: | $(B)
	ffmpeg -v error -y -f lavfi -i "color=c=black:s=640x360:r=30:d=4,format=yuv420p,geq=lum='if(gte(T\,0.5)*lt(mod(T-0.5\,1)\,0.03)\,235\,16)':cb=128:cr=128" \
		-f lavfi -i "aevalsrc='if(gte(t,0.5)*lt(mod(t-0.5,1),0.05),0.5*sin(2*PI*1000*t),0)':s=48000:d=4,aformat=channel_layouts=stereo" \
		-c:v libx264 -bf 3 -pix_fmt yuv420p -c:a aac -b:a 128k -shortest $@

# the adapter's four tests (FFmpeg and the packs, YUV and RGBA) by hxci, then the player's self-tests
test-ffmpeg: $(B)/sync.mp4 player $(T)/run_tests_ffmpeg $(B)/hxci
	$(B)/hxci run ffmpeg/ $(HXCI_ARGS)
	$(B)/player --selftest $(B)/sync.mp4
	$(B)/player --selftest --rgba $(B)/sync.mp4
	@test -f $(B)/packs/linux-x86_64/packs.txt || { echo "no packs built: make -C packs packs.txt, then the packs runs"; exit 1; }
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
# (a clip that isn't made is a test that passes with a note)
GPU_CLIPS ?= h264 hevc10
NEED_HW_PACK = @test -f $(PACKDIR)/hxc_hw.so -o -f $(PACKDIR)/hxc_v4l2.so || \
	{ echo "no hardware pack in $(PACKDIR): make -C packs PACK=hw (or PACK=v4l2) && make -C packs packs.txt"; exit 1; }
test-gpu: $(foreach c,$(GPU_CLIPS),$(B)/gpu-$(c).mp4) $(T)/run_tests_gpu $(B)/hxci
	$(NEED_HW_PACK)
	$(B)/hxci run gpu/ $(HXCI_ARGS)

# the same tests through the KMS platform, for a board with no X: from a text console it takes
# the screen; with HXU_KMS_OFFSCREEN=1 it renders on the render node. Its binary runs alone, as
# test-kms's do: under hxci its tests would have the X11 build's names (gpu/...)
test-gpu-kms: $(foreach c,$(GPU_CLIPS),$(B)/gpu-$(c).mp4)
	$(NEED_HW_PACK)
	$(CC) $(WARN) $(SAN) $(TINC) $(TFLAGS_gpu) tests/gpu.c media/hxc_load.c $(CORE) $(KMS) $(LIBS_gpu) -o $(B)/gpu_kms
	$(B)/gpu_kms

# the V4L2 pack on this PC: vicodec stands in for the Pi's decoder (skips if it isn't loaded)
test-v4l2: $(T)/run_tests_v4l2 $(B)/hxci
	$(MAKE) -C packs PACK=v4l2
	$(B)/hxci run v4l2/ $(HXCI_ARGS)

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
	$(WIN_CC) $(WARN) $(CFLAGS) $(TINC) tests/gl.c $(CORE) $(WIN) -static -lgdi32 -luser32 -o $(B)/gl.exe
	$(WIN_CC) $(WARN) $(CFLAGS) $(TINC) tests/shapes_gl.c $(CORE) $(WIN) -static -lgdi32 -luser32 -o $(B)/shapes_gl.exe
	$(WIN_CC) $(WARN) $(CFLAGS) $(INC) examples/vector.c $(CORE) $(WIN) -static -lgdi32 -luser32 -lm -o $(B)/vector.exe
	$(WIN_CC) $(WARN) $(CFLAGS) $(INC) examples/shaped.c $(CORE) $(WIN) -static -lgdi32 -luser32 -lm -o $(B)/shaped.exe
	$(WIN_CC) $(WARN) $(CFLAGS) $(TINC) tests/transparent.c $(CORE) $(WIN) -static -lgdi32 -luser32 -o $(B)/transparent.exe

vector: | $(B)
	$(CC) $(WARN) $(CFLAGS) $(INC) examples/vector.c $(CORE) $(X11) -ldl -lpthread -lm -o $(B)/vector

test-desktop-gl: $(T)/run_tests_gl $(T)/run_tests_shapes_gl
	HXU_GL=desktop $(T)/run_tests_gl
	HXU_GL=desktop $(T)/run_tests_shapes_gl

test-sdl3: | $(B)
	$(CC) $(WARN) $(SAN) $(TINC) $(SDL3_CFLAGS) tests/gl.c $(CORE) $(SDL3) $(SDL3_LIBS) -lm -o $(B)/gl_sdl3
	$(CC) $(WARN) $(SAN) $(TINC) $(SDL3_CFLAGS) tests/shapes_gl.c $(CORE) $(SDL3) $(SDL3_LIBS) -lm -o $(B)/shapes_sdl3
	$(CC) $(WARN) $(SAN) $(INC) $(SDL3_CFLAGS) tests/sdl3_embed.c $(CORE) $(SDL3) $(SDL3_LIBS) -lm -o $(B)/sdl3_embed
	$(B)/gl_sdl3
	$(B)/shapes_sdl3
	ASAN_OPTIONS=detect_leaks=0 $(B)/sdl3_embed

demo-sdl3: | $(B)
	$(CC) $(WARN) $(CFLAGS) $(INC) $(SDL3_CFLAGS) examples/demo.c $(CORE) $(SDL3) $(MIX) $(HXMIX_OUT) $(SDL3_LIBS) -lm -o $(B)/demo_sdl3
	$(B)/demo_sdl3 --selftest

shaders-sdl3:
	tools/sdlgpu_shaders.sh

dist:
	HXMIX=$(HXMIX) CC=$(CC) WIN_CC=$(WIN_CC) tools/dist.sh

size: | $(B)
	@for f in hxu_core hxu_record hxu_text hxu_path gfx_gles2 plat_x11 plat_kms plat_null; do \
		$(CC) $(WARN) -Os $(INC) -c src/$$f.c -o $(B)/$$f.os; done
	size $(B)/*.os

clean:
	rm -rf $(B) hxci_temp

.PHONY: dist player-kms test-gpu-kms test-sdl3 demo-sdl3 shaders-sdl3 vector test-gpu test-v4l2 shaped test-transparent player-win test-ffmpeg player all test test-alone tsan demo kms test-kms win test-desktop-gl size clean

FORCE:
