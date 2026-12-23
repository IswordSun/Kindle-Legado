#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
revision=$(git -C "$root" rev-parse --verify --end-of-options "${1:-HEAD}^{commit}")
builds="$root/.build/test-builds"
mkdir -p "$builds"
build="$builds/$revision"
if ! mkdir "$build"; then
    echo "Build already exists at $build" >&2
    exit 1
fi
trap 'rm -rf "$build"' EXIT
app="$build/project"
mkdir "$app"
git -C "$root" archive "$revision" | tar -xf - -C "$app"
native_input="${KL_NATIVE_DEPS:-$root/.build/native-deps}"
export KL_NATIVE_DEPS="$build/native-inputs"
mkdir "$KL_NATIVE_DEPS"
for name in LXGWWenKai-Regular.ttf freetype-2.14.3.tar.xz; do
    if [ -f "$native_input/$name" ]; then
        cp "$native_input/$name" "$KL_NATIVE_DEPS/"
    fi
done
unset KL_DEV_MENU_FONT
engine_input="${LEGADO_BUILD_DIR:-$root/.build}"
engine_revision=$(sed -n 's/^revision=\([0-9a-f]\{40\}\)$/\1/p' "$app/scripts/build-worker.sh")
test -n "$engine_revision"
export LEGADO_BUILD_DIR="$build/engine-build"
export CARGO_TARGET_DIR="$LEGADO_BUILD_DIR/target"
mkdir "$LEGADO_BUILD_DIR"
engine_archive="legado-$engine_revision.tar.gz"
if [ -f "$engine_input/$engine_archive" ]; then
    cp "$engine_input/$engine_archive" "$LEGADO_BUILD_DIR/"
fi
mobi_version=$(sed -n 's/^mobi_version=\([0-9.]*\)$/\1/p' "$app/scripts/build-worker.sh")
if [ -n "$mobi_version" ] && [ -f "$engine_input/libmobi-$mobi_version.tar.gz" ]; then
    cp "$engine_input/libmobi-$mobi_version.tar.gz" "$LEGADO_BUILD_DIR/"
fi
if [ -f "$app/scripts/build-pages.sh" ]; then
    pdf_version=$(sed -n 's/^pdf_version=\([0-9.]*\)$/\1/p' "$app/scripts/build-pages.sh")
    pdf_archive="mupdf-$pdf_version-source.tar.gz"
    if [ -f "$engine_input/$pdf_archive" ]; then
        cp "$engine_input/$pdf_archive" "$LEGADO_BUILD_DIR/"
    fi
fi
if [ -f "$app/device/wifi-upload-firewall.sh" ]; then
    python3 "$root/scripts/package-test.py" --record-toolchain "$build/toolchain"
fi
bash "$app/scripts/build-native.sh" kindlepw2
bash "$app/scripts/build-native.sh" kindlehf
bash "$app/scripts/build-worker.sh" armv7-unknown-linux-musleabi
bash "$app/scripts/build-worker.sh" armv7-unknown-linux-musleabihf
printf '%s\n' "$revision" > "$build/project-revision"
printf '%s\n' "$LEGADO_BUILD_DIR" > "$build/engine-cache"
printf '%s\n' "$KL_NATIVE_DEPS" > "$build/native-cache"
trap - EXIT
printf '%s\n' "$build"
