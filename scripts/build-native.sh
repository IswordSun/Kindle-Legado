#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
core="$root/native/core"
target="${1:-host}"
output="$root/.build/native/$target"
mkdir -p "$output"

sources=("$root/native/reader.c" "$root/native/reader_chrome.c" "$root/native/book.c" "$root/native/worker.c"
         "$root/native/fixed_pages.c" "$root/native/epub.c" "$root/native/epub_document.c" "$root/native/image.c"
         "$root/native/chapter_images.c"
         "$root/native/text_projection.c" "$root/native/reader_script.c"
         "$core/chapter/document.c" "$core/protocol/json_util.c")
for source in reader/{reader,font,fontcatalog,settings,footnotes,layout,epub_hyphen}.c \
              vendor/liblinebreak/{linebreak,linebreakdata,linebreakdef}.c; do
    sources+=("$core/$source")
done

flags=(-O2 -I "$core" -I "$root/native")
link_flags=()
case "$target" in
    host)
        compiler=("${CC:-cc}")
        read -r -a freetype_cflags <<< "$(pkg-config --cflags freetype2)"
        read -r -a freetype_libs <<< "$(pkg-config --libs freetype2)"
        flags+=("${freetype_cflags[@]}")
        output_name=kindle-legado-preview
        ;;
    kindlepw2|kindlehf)
        source "$root/scripts/device-target.sh" "$target"
        export ZIG_GLOBAL_CACHE_DIR="${ZIG_GLOBAL_CACHE_DIR:-$root/.build/zig-cache}"
        compiler=(zig cc -target "$KL_ARM_TRIPLE" -mcpu=cortex_a9 -static)
        if [ "${KL_STRIP_SYMBOLS:-0}" = 1 ]; then
            compiler+=(-s "-ffile-prefix-map=$root=/kindle-legado")
        fi
        assets=$(bash "$root/scripts/build-native-deps.sh" "$target")
        deps="$assets/portable-$target"
        flags+=(-flto=thin -DKL_DEVICE -I "$core/eink" -I "$core/ui" -I "$deps/include/freetype2")
        freetype_libs=("$deps/lib/libfreetype.a")
        for source in eink/{eink,draw}.c input/{input,input_events}.c \
                      device/{lipc,network,profile,power,frontlight,warmth,wifi_task,status}.c \
                      ui/{text_input,text_keyboard,status_view,clipboard}.c reader/selection.c; do
            sources+=("$core/$source")
        done
        sources+=("$root/native/library.c" "$root/native/shelf_controls.c" "$root/native/wifi_networks.c" "$root/native/wifi_picker.c" "$root/native/downloads.c" "$root/native/reader_settings.c"
                  "$root/native/app_settings.c" "$root/native/power.c" "$root/native/wallpaper.c" "$root/native/reviews.c"
                  "$root/native/reader_find.c" "$root/native/annotations.c" "$root/native/dictionary.c")
        output_name=kindle-legado
        ;;
    *) echo "Usage: $0 [host|kindlepw2|kindlehf]" >&2; exit 2 ;;
esac

if [ "$target" != host ] && [ "${KL_CODE_OBFUSCATION:-0}" = 1 ]; then
    source_staging=$(mktemp -d "$output/obfuscation.XXXXXX")
    trap 'rm -rf "$source_staging"' EXIT
    llvm_config="${LLVM_CONFIG:-llvm-config}"
    llvm_bin=$("$llvm_config" --bindir)
    read -r -a llvm_cxx_flags <<< "$("$llvm_config" --cxxflags)"
    read -r -a llvm_link_flags <<< "$("$llvm_config" --link-shared --ldflags --libs --system-libs | tr '\n' ' ')"
    plugin="$source_staging/obfuscate-branches.so"
    "$llvm_bin/clang++" -O2 -shared -fPIC "${llvm_cxx_flags[@]}" "$root/scripts/obfuscate-branches.cpp" \
        "${llvm_link_flags[@]}" -o "$plugin"
    flags+=(-ffunction-sections)
    link_flags+=("-Wl,-T,$root/scripts/obfuscated-layout.ld")
    for index in "${!sources[@]}"; do
        source=${sources[$index]}
        case "$source" in
            "$root/native/library.c"|"$root/native/app_settings.c") ;;
            *) continue ;;
        esac
        object="$source_staging/$(basename "$source" .c)"
        "${compiler[@]}" "${flags[@]}" -emit-llvm -c "$source" -o "$object.bc"
        "$llvm_bin/opt" "-load-pass-plugin=$plugin" -passes=kindle-obfuscate-branches,verify \
            "$object.bc" -o "$object.obfuscated.bc"
        "${compiler[@]}" -O2 -Xclang -disable-llvm-passes -ffunction-sections -c "$object.obfuscated.bc" -o "$object.o"
        sources[$index]="$object.o"
    done
fi
"${compiler[@]}" "${flags[@]}" ${link_flags[@]+"${link_flags[@]}"} "${sources[@]}" "${freetype_libs[@]}" -pthread -lm -o "$output/$output_name"
"${compiler[@]}" -std=c99 -Wall -Wextra -Werror -O2 "$root/native/worker.c" \
    "$root/native/worker_request.c" -o "$output/worker-request"
printf '%s\n' "$output/$output_name" "$output/worker-request"
if [ "$target" != host ]; then
    staging="$root/.build/device/kindle-legado"
    mkdir -p "$staging/bin/$target"
    "${compiler[@]}" -O2 -I "$core" "-DKL_CORE_BUILD_TARGET=\"$target\"" \
        "$core/device/preflight.c" "$core/device/profile.c" -o "$staging/bin/$target/device-info"
    "${compiler[@]}" -O2 -I "$core" "$core/input/framework_session.c" -o "$staging/bin/$target/framework-session"
    "${compiler[@]}" -O2 -I "$core" "$core/input/fsr_session.c" -o "$staging/bin/$target/fsr-session"
    "${compiler[@]}" -O2 -I "$core" "$core/eink/fb_session.c" -o "$staging/bin/$target/fb-session"
    "${compiler[@]}" -O2 -I "$core" "$core/eink/screen_refresh.c" "$core/eink/eink.c" \
        "$core/eink/draw.c" "$core/device/profile.c" -o "$staging/bin/$target/screen-refresh"
    cp "$output/kindle-legado" "$staging/bin/$target/"
    cp "$root/device/session/"{*.sh,power-ready.lua} "$staging/bin/"
    cp "$root/device/"{preflight.sh,start.sh} "$staging/"
    cp "$root/device/open-reader.sh" "$staging/bin/"
    cp "$root/device/wifi-upload-firewall.sh" "$staging/bin/"
    chmod 755 "$staging/start.sh" "$staging/bin/open-reader.sh"
    chmod 755 "$staging/bin/wifi-upload-firewall.sh"
    fonts="$root/.build/device/fonts"
    mkdir -p "$fonts/noto" "$staging/inbox" "$root/.build/device/extensions/kindle-legado"
    mkdir -p "$staging/assets" "$root/.build/device/apps/tech.isword.legado"
    cp "$root/device/assets/"*.png "$staging/assets/"
    gzip -dc "$root/device/data/cedict.tsv.gz" > "$staging/assets/cedict.tsv"
    cp "$root/device/data/cedict-NOTICE.txt" "$root/native/data/opencc-LICENSE.txt" "$staging/assets/"
    cp "$root/device/mesquito/"{manifest.json,index.html,start-store.sh} "$root/.build/device/apps/tech.isword.legado/"
    cp "$root/device/assets/launch-icon.png" "$root/.build/device/apps/tech.isword.legado/icon.png"
    cp "$assets/LXGWWenKai-Regular.ttf" "$fonts/"
    cp "$core/licenses/LXGW-WenKai-OFL.txt" "$fonts/"
    cp "$root/device/data/NotoEmoji-Regular.ttf" "$fonts/noto/NotoEmoji.ttf"
    cp "$root/device/data/NotoEmoji-OFL.txt" "$fonts/noto/"
    if [ -n "${KL_DEV_MENU_FONT:-}" ]; then
        cp "$KL_DEV_MENU_FONT" "$fonts/AlibabaPuHuiTi-3-55-Regular.ttf"
    fi
    cp "$root/device/kual/"{config.xml,menu.json} "$root/.build/device/extensions/kindle-legado/"
fi
