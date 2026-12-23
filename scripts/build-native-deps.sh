#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
target="${1:?pass a Kindle target}"
source "$root/scripts/device-target.sh" "$target"
cache="${KL_NATIVE_DEPS:-$root/.build/native-deps}"
mkdir -p "$cache"
cache="$(cd "$cache" && pwd -P)"
export LEGADO_ZIG_TARGET="$KL_ARM_TRIPLE"

fetch() {
    local filename=$1 sha=$2 url=$3 temporary
    local destination="$cache/$filename"
    if [ ! -f "$destination" ]; then
        temporary=$(mktemp "$cache/$filename.XXXXXX")
        if ! curl --fail --location --retry 2 --output "$temporary" "$url" ||
           ! printf '%s  %s\n' "$sha" "$temporary" | shasum -a 256 -c >&2; then
            rm -f "$temporary"
            return 1
        fi
        mv "$temporary" "$destination"
    fi
    printf '%s  %s\n' "$sha" "$destination" | shasum -a 256 -c >&2
}

font_revision=061398910b550e1c68a302b4641aaf0e20bbf3ae
fetch LXGWWenKai-Regular.ttf 39ad71264b588165b469e35e6afb162a378dacd1f95348160240ba9038ac3009 \
    "https://raw.githubusercontent.com/lxgw/LxgwWenKai/$font_revision/fonts/TTF/LXGWWenKai-Regular.ttf"
archive=freetype-2.14.3.tar.xz
fetch "$archive" 36bc4f1cc413335368ee656c42afca65c5a3987e8768cc28cf11ba775e785a5f \
    "https://download.savannah.gnu.org/releases/freetype/$archive"

output="$cache/portable-$target"
if [ ! -f "$output/lib/libfreetype.a" ] || [ ! -f "$output/include/freetype2/ft2build.h" ]; then
    work=$(mktemp -d "$cache/freetype-$target.XXXXXX")
    trap 'rm -rf "$work"' EXIT
    tar -xJf "$cache/$archive" -C "$work"
    printf '%s\n' '#!/bin/sh' 'exec zig ar "$@"' > "$work/ar"
    printf '%s\n' '#!/bin/sh' 'exec zig ranlib "$@"' > "$work/ranlib"
    chmod 755 "$work/ar" "$work/ranlib"
    cmake -S "$work/freetype-2.14.3" -B "$work/build" \
        -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=arm \
        -DCMAKE_C_COMPILER="$root/scripts/zig-cc.sh" -DCMAKE_AR="$work/ar" -DCMAKE_RANLIB="$work/ranlib" \
        "-DCMAKE_C_FLAGS=-ffile-prefix-map=$work=/freetype" \
        -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DCMAKE_INSTALL_LIBDIR=lib \
        -DFT_DISABLE_ZLIB=ON -DFT_DISABLE_BZIP2=ON -DFT_DISABLE_PNG=ON \
        -DFT_DISABLE_HARFBUZZ=ON -DFT_DISABLE_BROTLI=ON >&2
    cmake --build "$work/build" --parallel "${KL_BUILD_JOBS:-6}" >&2
    cmake --install "$work/build" --prefix "$work/install" >&2
    mkdir -p "$output/include" "$output/lib"
    cp -R "$work/install/include/freetype2" "$output/include/"
    cp "$work/install/lib/libfreetype.a" "$output/lib/"
fi
printf '%s\n' "$cache"
