# hxui -- nothing here is needed to use it: add include/ to your include
# path and compile src/hxu_core.c, src/hxu_record.c, one platform
# (src/plat_x11.c + src/gfx_gles2.c, or src/plat_null.c) and link
# -ldl -lpthread. This builds the tests and the demo.
#
#   make            tests, then the demo
#   make test       core (headless, sanitized) + gl (needs a display)
#   make tsan       core under ThreadSanitizer
#   make demo       examples/demo on X11 + GLES2   (./build/demo)
#   make size       code size per file at -Os

CC     ?= cc
CFLAGS ?= -O2
WARN   := -std=c11 -Wall -Wextra -Wshadow
INC    := -Iinclude -Isrc
B      := build
CORE   := src/hxu_core.c src/hxu_record.c
X11    := src/plat_x11.c src/gfx_gles2.c
SAN    := -O1 -g -fsanitize=address,undefined

all: test demo

$(B):
	mkdir -p $(B)

$(B)/core: tests/core.c $(CORE) src/plat_null.c src/*.h include/hxui.h | $(B)
	$(CC) $(WARN) $(SAN) $(INC) tests/core.c $(CORE) src/plat_null.c -lpthread -o $@

$(B)/gl: tests/gl.c $(CORE) $(X11) src/*.h include/hxui.h | $(B)
	$(CC) $(WARN) $(SAN) $(INC) tests/gl.c $(CORE) $(X11) -ldl -lpthread -o $@

test: $(B)/core $(B)/gl
	$(B)/core
	ASAN_OPTIONS=detect_leaks=0 $(B)/gl      # the GL driver's own allocations aren't ours

# setarch -R: newer kernels randomise mmap more than TSan accepts
tsan: | $(B)
	$(CC) $(WARN) -O1 -g -fsanitize=thread $(INC) tests/core.c $(CORE) src/plat_null.c -lpthread -o $(B)/core_tsan
	setarch -R $(B)/core_tsan

demo: | $(B)
	$(CC) $(WARN) $(CFLAGS) $(INC) examples/demo.c $(CORE) $(X11) -ldl -lpthread -o $(B)/demo
	$(B)/demo --selftest

size: | $(B)
	@for f in hxu_core hxu_record gfx_gles2 plat_x11 plat_null; do \
		$(CC) $(WARN) -Os $(INC) -c src/$$f.c -o $(B)/$$f.os; done
	size $(B)/*.os

clean:
	rm -rf $(B)

.PHONY: all test tsan demo size clean
