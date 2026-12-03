# packs/Makefile -- codec packs built from a trimmed FFmpeg (see media/hxc_pack.h)
#
#   make                      pack 1 (basic) for this machine, into ../build/packs/linux-x86_64
#   make TARGET=linux-armv6   for the Pi Zero (ARM1176, 32-bit)   needs gcc-arm-linux-gnueabihf
#   make TARGET=linux-aarch64 for the Pi Zero 2 (Cortex-A53)      needs gcc-aarch64-linux-gnu
#   make TARGET=win64         a .dll                              needs mingw-w64
#   make bench FILE=x.mp4     the pack against the same decoders linked in statically
#                             without PIC: speed, and that both give the same output
#
# FFmpeg source: FFSRC (default ../../ffmpeg-src/ffmpeg-8.1). Each pack holds
# its own static libavcodec + libavutil; the library exports only hxc_pack.

FFSRC  ?= $(abspath ../../ffmpeg-src/ffmpeg-8.1)
TARGET ?= linux-x86_64
PACK   ?= basic
OUT     = $(abspath ../build/packs/$(TARGET))
WORK    = $(abspath ../build/packs/ff-$(TARGET)-$(PACK))
HXUI    = $(abspath ..)

# ---- what each pack holds, most needed first -------------------------------
DEC_basic = h264,aac,mp3,flac,pcm_s16le,pcm_s16be,pcm_s24le,pcm_s32le,pcm_f32le,pcm_u8,pcm_alaw,pcm_mulaw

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
ifeq ($(TARGET),win64)
LIBEXT  = .dll
PACKLD  = -static-libgcc
else
LIBEXT  = .so
PACKLD  = -fPIC -Wl,--version-script=pack.map -Wl,-Bsymbolic -Wl,-z,noexecstack
endif

FFOPTS = --disable-everything --disable-programs --disable-doc --disable-avdevice --disable-avformat \
         --disable-avfilter --disable-swscale --disable-swresample --disable-network --disable-autodetect \
         --disable-debug --enable-static --disable-shared --enable-decoder=$(DEC_$(PACK)) $(FFCROSS)

# $(1): pic or nopic
define ffbuild
$(WORK)-$(1)/inst/lib/libavcodec.a:
	mkdir -p $(WORK)-$(1)
	cd $(WORK)-$(1) && $(FFSRC)/configure --prefix=$(WORK)-$(1)/inst $(FFOPTS) \
		$(if $(filter pic,$(1)),--enable-pic --extra-cflags="-ffunction-sections -fdata-sections -fvisibility=hidden", \
		     --disable-pic --extra-cflags="-ffunction-sections -fdata-sections -fno-pic -fno-pie" --extra-ldflags=-no-pie) \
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

$(PACKLIB): hxc_ffpack.c $(HXUI)/media/hxc_pack.h pack.map $(WORK)-pic/inst/lib/libavcodec.a
	mkdir -p $(OUT)
	$(CC) $(TFLAGS) -shared -O2 -fvisibility=hidden -DHXC_PACK_NAME='"$(PACK)"' -I$(HXUI)/media -I$(WORK)-pic/inst/include \
		hxc_ffpack.c $(call FFLIBS,$(WORK)-pic) -Wl,--gc-sections $(PACKLD) -s -o $@
	@ls -l $@ | awk '{ print "  $(notdir $@): " $$5 " bytes" }'

# ---- tools: list, dump, bench (this machine only) ---------------------------
B = $(abspath ../build)
$(B)/hxcinfo: $(HXUI)/tools/hxcinfo.c $(HXUI)/media/hxc_load.c
	gcc -O2 -I$(HXUI)/media $^ -ldl -lpthread -o $@
$(B)/hxcdump: $(HXUI)/tools/hxcdump.c
	gcc -O2 $^ -lavformat -lavcodec -lavutil -o $@
$(B)/hxcbench: $(HXUI)/tools/hxcbench.c $(HXUI)/media/hxc_load.c
	gcc -O2 -I$(HXUI)/media $^ -ldl -lpthread -lm -o $@
# the same decoders and wrapper, linked in, no PIC anywhere
$(B)/hxcbench-static: $(HXUI)/tools/hxcbench.c hxc_ffpack.c $(WORK)-nopic/inst/lib/libavcodec.a
	gcc -O2 -fno-pic -no-pie -DHXC_STATIC -DHXC_PACK_NAME='"$(PACK)"' -I$(HXUI)/media -I$(WORK)-nopic/inst/include \
		$(HXUI)/tools/hxcbench.c hxc_ffpack.c $(call FFLIBS,$(WORK)-nopic) -Wl,--gc-sections -lm -lpthread -o $@

# packs.txt, the master list, from the packs built for this machine
packs.txt: $(B)/hxcinfo $(PACKLIB)
	$(B)/hxcinfo $(OUT) $(PACK) > $(OUT)/packs.txt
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
