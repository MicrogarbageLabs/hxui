#!/usr/bin/env bash
# ci/get-hxmix.sh [DIR] -- downloads hxmix's Linux release package into DIR
# (default: hxmix) and checks it against the release's sha256 list. Its
# include/ is what tools/dist.sh compiles hxu_audio and hxu_media against
# (HXMIX=DIR). The release workflow runs this; it works the same anywhere else.
#
# HXMIX_VERSION picks the release (default below).
set -euo pipefail

ver=${HXMIX_VERSION:-v0.1.0}
dir=${1:-hxmix}
url=https://github.com/MicrogarbageLabs/hxmix/releases/download/$ver
name=hxmix-linux-x86_64.tar.gz

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
curl -sSfL --retry 3 -o "$tmp/$name" "$url/$name"
curl -sSfL --retry 3 -o "$tmp/sha256.txt" "$url/hxmix-sha256.txt"
(cd "$tmp" && grep " $name\$" sha256.txt | sha256sum -c --quiet -)

mkdir -p "$dir"
tar xzf "$tmp/$name" -C "$dir" --strip-components=1
echo "hxmix $ver in $dir"
