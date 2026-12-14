#!/bin/sh
# Builds gfx_sdlgpu.c's shaders: shaders/*.vert and *.frag to SPIR-V with
# glslc (the Vulkan SDK's, or shaderc's), written as byte arrays into
# src/hxu_sdlgpu_spv.h. That header is committed, so building hxui never
# needs glslc: run this after changing a shader.
#
#   tools/sdlgpu_shaders.sh          (GLSLC=/path/to/glslc to choose one)
#
# Public domain (CC0). No warranty.
set -e
cd "$(dirname "$0")/.."
GLSLC=${GLSLC:-glslc}
out=src/hxu_sdlgpu_spv.h
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
{
    echo "/* hxu_sdlgpu_spv.h -- gfx_sdlgpu.c's shaders as SPIR-V, made from shaders/"
    echo "   by tools/sdlgpu_shaders.sh. Do not edit; run the tool again. */"
    echo "#ifndef HXU_SDLGPU_SPV_H"
    echo "#define HXU_SDLGPU_SPV_H"
    for f in shaders/sdlgpu.vert shaders/sdlgpu.frag shaders/sdlgpu_comp.vert shaders/sdlgpu_comp.frag; do
        name=$(basename "$f" | tr '.' '_' | tr 'a-z' 'A-Z')
        "$GLSLC" -O --target-env=vulkan1.0 -o "$tmp/s.spv" "$f"
        echo ""
        echo "static const unsigned char SPV_$name[] = {"
        od -An -v -tx1 "$tmp/s.spv" | sed -e 's/  */ /g' -e 's/^ //' -e 's/ $//' -e 's/\([0-9a-f][0-9a-f]\)/0x\1,/g'
        echo "};"
    done
    echo ""
    echo "#endif"
} > "$out"
echo "wrote $out"
