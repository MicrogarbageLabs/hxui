# packs/Makefile -- codec packs built from a trimmed FFmpeg (see media/hxc_pack.h)
#
#   make                      pack 1 (basic) for this machine, into ../build/packs/linux-x86_64
#   make TARGET=linux-armv6   for the Pi Zero (ARM1176, 32-bit)   needs gcc-arm-linux-gnueabihf
#   make TARGET=linux-aarch64 for the Pi Zero 2 (Cortex-A53)      needs gcc-aarch64-linux-gnu
#   make TARGET=win64         a .dll                              needs mingw-w64
#   make PACK=hw              the hardware pack: VAAPI + NVDEC on Linux (needs libva-dev),
#                             D3D11VA + NVDEC on Windows (TARGET=win64); NVDEC needs nothing
#                             but NVIDIA's headers (NVHDR) to build
#   make PACK=v4l2            the board's own decoder through V4L2 (Raspberry Pi and other
#                             stateful decoders): hxc_v4l2.c, no FFmpeg, Linux only
#   make bench FILE=x.mp4     the pack against the same decoders linked in statically
#                             without PIC: speed, and that both give the same output
#
# FFmpeg source: FFSRC (default ../../ffmpeg-src/ffmpeg-8.1). Each pack holds
# its own static libavcodec + libavutil; the library exports only hxc_pack.

.DEFAULT_GOAL := all

FFSRC  ?= $(abspath ../../ffmpeg-src/ffmpeg-8.1)
TARGET ?= linux-x86_64
PACK   ?= basic
OUT     = $(abspath ../build/packs/$(TARGET))
WORK    = $(abspath ../build/packs/ff-$(TARGET)-$(PACK))
HXUI    = $(abspath ..)

# ---- what each pack holds, most needed first -------------------------------
DEC_basic = h264,aac,mp3,flac,pcm_s16le,pcm_s16be,pcm_s24le,pcm_s32le,pcm_f32le,pcm_u8,pcm_alaw,pcm_mulaw
# the hardware pack: FFmpeg's hwaccels sit on its software decoders, which also
# take over for streams the GPU can't (AV1's decoder is hardware-only)
DEC_hw    = h264,hevc,vp9,av1
HWDEC     = h264 hevc vp9 av1
NVHDR    ?= $(abspath ../../ffmpeg-src/nvhdr)

# ---- targets ---------------------------------------------------------------
ifeq ($(TARGET),linux-x86_64)
CROSS   =
FFCROSS =
endif
ifeq ($(TARGET),linux-armv6)
CROSS   = arm-linux-gnueabihf-
# Ubuntu's armhf compiler defaults to ARMv7 + Thumb-2 + NEON, none of which the Zero's ARM1176 has:
# say the CPU outright, and keep FFmpeg's configure from finding them
TFLAGS  = -marm -mcpu=arm1176jzf-s -mfpu=vfp -mfloat-abi=hard
FFCROSS = --enable-cross-compile --cross-prefix=$(CROSS) --arch=arm --cpu=arm1176jzf-s --target-os=linux \
          --disable-neon --disable-armv6t2 --disable-vfpv3 --extra-cflags="$(TFLAGS)" --extra-ldflags="$(TFLAGS)"
endif
ifeq ($(TARGET),linux-aarch64)
CROSS   = aarch64-linux-gnu-
FFCROSS = --enable-cross-compile --cross-prefix=$(CROSS) --arch=aarch64 --cpu=cortex-a53 --target-os=linux
endif
ifeq ($(TARGET),win64)
CROSS   = x86_64-w64-mingw32-
FFCROSS = --enable-cross-compile --cross-prefix=$(CROSS) --arch=x86_64 --target-os=mingw32
endif
CC = $(CROSS)gcc
DATASECT ?= -fdata-sections
ifeq ($(TARGET),win64)
# no -fdata-sections: MinGW's GCC then puts zero-filled tables in .data$name, taking
# 2.3 MB of the file (FFT tables, film grain), instead of .bss, which costs nothing
DATASECT =
LIBEXT  = .dll
PACKLD  = -static-libgcc
else
LIBEXT  = .so
PACKLD  = -fPIC -Wl,--version-script=pack.map -Wl,-Bsymbolic -Wl,-z,noexecstack
endif

# per target: which GPU APIs the hw pack uses. These options come after
# --disable-everything, which would switch the hwaccels off again. Cross builds
# have no pkg-config of their own: the system's finds NVIDIA's headers (NVHDR).
HWAPI_linux-x86_64 = vaapi nvdec
HWAPI_win64        = d3d11va nvdec
HWAPI = $(HWAPI_$(TARGET))
PACKDEFS = $(if $(and $(filter hw,$(PACK)),$(filter vaapi,$(HWAPI))),-DHXC_VAAPI=1)
ifeq ($(PACK),hw)
FFHW = $(foreach a,$(HWAPI),--enable-$(a)) $(if $(filter nvdec,$(HWAPI)),--enable-ffnvcodec --enable-cuda) \
       $(if $(CROSS),--pkg-config=pkg-config) --enable-hwaccel=$(subst $(space),$(comma),$(strip $(foreach a,$(HWAPI),$(foreach d,$(HWDEC),$(d)_$(a)))))
export PKG_CONFIG_PATH := $(NVHDR)/lib/pkgconfig:$(PKG_CONFIG_PATH)
endif
comma := ,
empty :=
space := $(empty) $(empty)

FFOPTS = --disable-everything --disable-programs --disable-doc --disable-avdevice --disable-avformat \
         --disable-avfilter --disable-swscale --disable-swresample --disable-network --disable-autodetect \
         --disable-debug --enable-static --disable-shared --enable-decoder=$(DEC_$(PACK)) $(FFCROSS) $(FFHW)

# $(1): pic or nopic
define ffbuild
$(WORK)-$(1)/inst/lib/libavcodec.a:
	mkdir -p $(WORK)-$(1)
	cd $(WORK)-$(1) && $(FFSRC)/configure --prefix=$(WORK)-$(1)/inst $(FFOPTS) \
		$(if $(filter pic,$(1)),--enable-pic --extra-cflags="-ffunction-sections $(DATASECT) -fvisibility=hidden", \
		     --disable-pic --extra-cflags="-ffunction-sections $(DATASECT) -fno-pic -fno-pie" --extra-ldflags=-no-pie) \
		> configure.log
	$(MAKE) -C $(WORK)-$(1) -j$$(nproc) install > $(WORK)-$(1)/make.log
endef
$(eval $(call ffbuild,pic))
$(eval $(call ffbuild,nopic))

FFLIBS = $(1)/inst/lib/libavcodec.a $(1)/inst/lib/libavutil.a \
         $$(PKG_CONFIG_PATH=$(1)/inst/lib/pkgconfig pkg-config --static --libs-only-l --libs-only-other libavcodec | \
            tr ' ' '\n' | grep -v -e '^-lavcodec' -e '^-lavutil' | tr '\n' ' ')

PACKLIB = $(OUT)/hxc_$(PACK)$(LIBEXT)

all: $(PACKLIB)

ifeq ($(PACK),v4l2)
$(PACKLIB): hxc_v4l2.c $(HXUI)/media/hxc_pack.h pack.map
	mkdir -p $(OUT)
	$(CC) $(TFLAGS) -std=c11 -Wall -Wextra -shared -O2 -fvisibility=hidden -I$(HXUI)/media hxc_v4l2.c \
		-lpthread $(PACKLD) -Wl,-z,max-page-size=4096 -s -o $@
	@ls -l $@ | awk '{ print "  $(notdir $@): " $$5 " bytes" }'
else
$(PACKLIB): hxc_ffpack.c $(HXUI)/media/hxc_pack.h pack.map $(WORK)-pic/inst/lib/libavcodec.a
	mkdir -p $(OUT)
	$(CC) $(TFLAGS) -shared -O2 -fvisibility=hidden -DHXC_PACK_NAME='"$(PACK)"' $(PACKDEFS) -I$(HXUI)/media -I$(WORK)-pic/inst/include \
		hxc_ffpack.c $(call FFLIBS,$(WORK)-pic) -Wl,--gc-sections $(PACKLD) -s -o $@
	@ls -l $@ | awk '{ print "  $(notdir $@): " $$5 " bytes" }'
endif

# ---- tools: list, dump, bench (this machine only) ---------------------------
B = $(abspath ../build)
$(B)/hxcinfo: $(HXUI)/tools/hxcinfo.c $(HXUI)/media/hxc_load.c $(HXUI)/media/hxc_pack.h
	gcc -O2 -I$(HXUI)/media $(filter %.c,$^) -ldl -lpthread -o $@
$(B)/hxcdump: $(HXUI)/tools/hxcdump.c
	gcc -O2 $^ -lavformat -lavcodec -lavutil -o $@
$(B)/hxcbench: $(HXUI)/tools/hxcbench.c $(HXUI)/media/hxc_load.c
	gcc -O2 -I$(HXUI)/media $^ -ldl -lpthread -lm -o $@
# the same decoders and wrapper, linked in, no PIC anywhere
$(B)/hxcbench-static: $(HXUI)/tools/hxcbench.c hxc_ffpack.c $(WORK)-nopic/inst/lib/libavcodec.a
	gcc -O2 -fno-pic -no-pie -DHXC_STATIC -DHXC_PACK_NAME='"$(PACK)"' -I$(HXUI)/media -I$(WORK)-nopic/inst/include \
		$(HXUI)/tools/hxcbench.c hxc_ffpack.c $(call FFLIBS,$(WORK)-nopic) -Wl,--gc-sections -lm -lpthread -o $@

# packs.txt, the master list, from the packs built for this machine: the hardware
# packs first (the GPU's, then the board's V4L2 decoder), so its codecs are tried there before falling back to software packs
ORDER = hw v4l2 basic
packs.txt: $(B)/hxcinfo $(PACKLIB)
	$(B)/hxcinfo $(OUT) $(foreach p,$(ORDER),$(if $(wildcard $(OUT)/hxc_$(p)$(LIBEXT)),$(p))) > $(OUT)/packs.txt
	@cat $(OUT)/packs.txt

FILE ?=
bench: $(PACKLIB) packs.txt $(B)/hxcdump $(B)/hxcbench $(B)/hxcbench-static
	@test -n "$(FILE)" || { echo "make bench FILE=some.mp4"; exit 1; }
	$(B)/hxcdump "$(FILE)" video $(B)/bench-video.pkt
	-$(B)/hxcdump "$(FILE)" audio $(B)/bench-audio.pkt
	for k in video audio; do test -f $(B)/bench-$$k.pkt || continue; \
		$(B)/hxcbench $(OUT) $(B)/bench-$$k.pkt; $(B)/hxcbench-static - $(B)/bench-$$k.pkt; done

clean:
	rm -rf $(WORK)-pic $(WORK)-nopic $(PACKLIB)

.PHONY: all bench clean packs.txt
