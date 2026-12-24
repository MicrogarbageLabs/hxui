#!/usr/bin/env bash
# tools/dist.sh [linux|windows|all] -- the release packages, in build/dist/:
#   hxui-linux-x86_64/ and .tar.gz    (CC, default cc)
#   hxui-windows-x86_64/ and .zip     (WIN_CC, default x86_64-w64-mingw32-gcc)
# Each holds the libraries below in release, the headers, and the sources to
# compile in instead (src/, media/). Each platform library is complete (the
# core and that platform), so a program links one of them, after the
# optional audio and media libraries:
#
#   libhxui-x11.a       X11 + EGL + GLES2        (Linux; link -ldl -lpthread -lm)
#   libhxui-kms.a       DRM/KMS full screen      (Linux; link -ldl -lpthread -lm)
#   libhxui-headless.a  offscreen GLES2          (Linux; link -ldl -lpthread -lm)
#   libhxui-win32.a     Win32 + WGL              (Windows; link -lgdi32 -luser32 -lm)
#   libhxui-null.a      no drawing, for tests    (both; link -lpthread -lm)
#   libhxui-audio.a     hxu_audio: sound through hxmix (link hxmix's libraries after hxui's)
#   libhxui-media.a     hxu_media: audio and video players (before libhxui-audio.a)
#
#   cc app.c -Iinclude libhxui-audio.a libhxui-x11.a libhxmix-out-alsa.a libhxmix.a -ldl -lpthread -lm
#
# The audio libraries are compiled against hxmix's headers: HXMIX is a folder
# with hxmix's include/, a checkout or its release package (default ../hxmix).
# SDL 3 isn't built here (it needs SDL's headers): its sources are in src/.
set -euo pipefail
cd "$(dirname "$0")/.."

which=${1:-all}
HXMIX=${HXMIX:-../hxmix}
CC=${CC:-cc}
WIN_CC=${WIN_CC:-x86_64-w64-mingw32-gcc}
test -f "$HXMIX/include/hxmix.h" || { echo "dist.sh: no hxmix headers in $HXMIX/include (set HXMIX)" >&2; exit 1; }

FLAGS="-std=c11 -O2 -Wall -Wextra -Wshadow -Iinclude -Isrc"
CORE="src/hxu_core.c src/hxu_record.c src/hxu_text.c src/hxu_path.c"
OUT=build/dist

# lib CC OBJDIR NAME.a [-flags...] SOURCES...
lib() {
    local cc=$1 obj=$2 name=$3; shift 3
    local flags=() srcs=() objs=()
    for a in "$@"; do case $a in -*) flags+=("$a") ;; *) srcs+=("$a") ;; esac; done
    mkdir -p "$obj/${name%.a}"
    for s in "${srcs[@]}"; do
        local o="$obj/${name%.a}/$(basename "${s%.c}").o"
        $cc $FLAGS "${flags[@]}" -c "$s" -o "$o"
        objs+=("$o")
    done
    local ar=ar
    case $cc in *-gcc|*-clang) ar=${cc%-*}-ar ;; esac
    command -v "$ar" > /dev/null || ar=ar
    rm -f "$PKG/$name"
    "$ar" rcs "$PKG/$name" "${objs[@]}"
    echo "  $name"
}

common_files() {
    cp -r include src media LICENSE README.md "$PKG/"
}

linux() {
    PKG=$OUT/hxui-linux-x86_64
    rm -rf "$PKG" "$PKG.tar.gz" build/dist-obj/linux && mkdir -p "$PKG"
    echo "== $PKG ($CC)"
    local o=build/dist-obj/linux
    lib "$CC" $o libhxui-x11.a      -fPIC $CORE src/plat_x11.c src/gfx_gles2.c
    lib "$CC" $o libhxui-kms.a      -fPIC $CORE src/plat_kms.c src/gfx_gles2.c
    lib "$CC" $o libhxui-headless.a -fPIC $CORE src/plat_headless.c src/gfx_gles2.c
    lib "$CC" $o libhxui-null.a     -fPIC $CORE src/plat_null.c
    lib "$CC" $o libhxui-audio.a    -fPIC -I"$HXMIX/include" src/hxu_audio.c
    lib "$CC" $o libhxui-media.a    -fPIC -I"$HXMIX/include" src/hxu_media.c
    common_files
    tar czf "$PKG.tar.gz" -C "$OUT" "$(basename "$PKG")"
    echo "$PKG.tar.gz"
}

windows() {
    PKG=$OUT/hxui-windows-x86_64
    rm -rf "$PKG" "$PKG.zip" build/dist-obj/windows && mkdir -p "$PKG"
    echo "== $PKG ($WIN_CC)"
    local o=build/dist-obj/windows
    lib "$WIN_CC" $o libhxui-win32.a $CORE src/plat_win32.c src/gfx_gles2.c
    lib "$WIN_CC" $o libhxui-null.a  $CORE src/plat_null.c
    lib "$WIN_CC" $o libhxui-audio.a -I"$HXMIX/include" src/hxu_audio.c
    lib "$WIN_CC" $o libhxui-media.a -I"$HXMIX/include" src/hxu_media.c
    common_files
    (cd "$OUT" && rm -f "$(basename "$PKG").zip" && zip -qr "$(basename "$PKG").zip" "$(basename "$PKG")")
    echo "$PKG.zip"
}

case $which in
    linux)   linux ;;
    windows) windows ;;
    all)     linux; windows ;;
    *)       sed -n '2,26p' "$0"; exit 2 ;;
esac
