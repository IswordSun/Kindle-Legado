#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
revision=d9f1890a160055bb95739a13a010e800966aeadd
archive_sha=ed10248d1088ecf6c69401ddbd55567765d06212be78baabbf99518c4219064c
mobi_version=0.12
mobi_sha=9a6fb2c56b916f8fa8b15e0c71008d908109508c944ea1d297881d4e277bf7e7
build_dir="${LEGADO_BUILD_DIR:-$root/.build}"
archive="$build_dir/legado-$revision.tar.gz"
checkout="$build_dir/legado-$revision"
target="${1:-host}"
cargo_flags=()
worker_link=()
mobi_link=()
cover_cc=("${CC:-cc}")
cover_ar=("${AR:-ar}")

case "$target" in
    host) ;;
    armv7-unknown-linux-musleabi|armv7-unknown-linux-musleabihf)
        cargo_flags+=(--target "$target")
        mobi_link=(-static -Wl,--gc-sections -s)
        case "$target" in
            *hf) export LEGADO_ZIG_TARGET=arm-linux-musleabihf; stage=kindlehf ;;
            *) export LEGADO_ZIG_TARGET=arm-linux-musleabi; stage=kindlepw2 ;;
        esac
        zig_lib=$(zig env | sed -n 's/^    \.lib_dir = "\(.*\)",$/\1/p')
        if [ ! -d "$zig_lib/libc/include/arm-linux-musl" ]; then
            echo "Zig ARM musl headers unavailable" >&2
            exit 1
        fi
        export ZIG_GLOBAL_CACHE_DIR="${ZIG_GLOBAL_CACHE_DIR:-$build_dir/zig-cache}"
        bindgen_args="${BINDGEN_EXTRA_CLANG_ARGS:-}"
        for dir in include libc/include/{arm-linux-musl,generic-musl,arm-linux-any,any-linux-any}; do
            bindgen_args+=" -isystem \"$zig_lib/$dir\""
        done
        export BINDGEN_EXTRA_CLANG_ARGS="$bindgen_args"
        cargo_target=$(printf '%s' "$target" | tr '[:lower:]-' '[:upper:]_')
        export "CARGO_TARGET_${cargo_target}_LINKER=$root/scripts/zig-cc.sh"
        export "CC_${target//-/_}=$root/scripts/zig-cc.sh"
        cover_cc=("$root/scripts/zig-cc.sh")
        cover_ar=(zig ar)
        ;;
    *) echo "Usage: $0 [host|armv7-unknown-linux-musleabi|armv7-unknown-linux-musleabihf]" >&2; exit 2 ;;
esac

mkdir -p "$build_dir"
if [ ! -f "$archive" ]; then
    curl --fail --location --retry 2 --output "$archive.part" \
        "https://codeload.github.com/FanhuaAwA/legado/tar.gz/$revision"
    mv "$archive.part" "$archive"
fi
printf '%s  %s\n' "$archive_sha" "$archive" | shasum -a 256 -c
pagination_patch="$root/engine/reader-core-pagination.patch"
epub_patch="$root/engine/reader-core-epub-deps.patch"
webdav_patch="$root/engine/reader-core-webdav.patch"
session_patch="$root/engine/reader-core-session.patch"
if [ ! -f "$checkout/Cargo.lock" ] ||
   ! patch -f -s --fuzz=0 --dry-run -R -p1 -d "$checkout" < "$pagination_patch" >/dev/null 2>&1 ||
   ! patch -f -s --fuzz=0 --dry-run -R -p1 -d "$checkout" < "$epub_patch" >/dev/null 2>&1 ||
   ! patch -f -s --fuzz=0 --dry-run -R -p1 -d "$checkout" < "$webdav_patch" >/dev/null 2>&1 ||
   ! patch -f -s --fuzz=0 --dry-run -R -p1 -d "$checkout" < "$session_patch" >/dev/null 2>&1; then
    mkdir -p "$checkout"
    # Restore the pinned sources before replacing an older patch in this build cache.
    # The archive cannot overwrite the module added by the Kindle patch.
    rm -f "$checkout/crates/reader-core/src/kindle_toc_pages.rs"
    tar -xzf "$archive" --strip-components 1 -C "$checkout"
    patch -f -s --fuzz=0 -p1 -d "$checkout" < "$pagination_patch"
    patch -f -s --fuzz=0 -p1 -d "$checkout" < "$epub_patch"
    patch -f -s --fuzz=0 -p1 -d "$checkout" < "$webdav_patch"
    patch -f -s --fuzz=0 -p1 -d "$checkout" < "$session_patch"
fi
if [ -n "${LEGADO_EXPECTED_CARGO_LOCK:-}" ] &&
   ! cmp -s "$LEGADO_EXPECTED_CARGO_LOCK" "$checkout/Cargo.lock"; then
    echo "Patched Cargo.lock differs from the source package lockfile" >&2
    exit 1
fi

mkdir -p "$checkout/crates/reader-core/examples"
cp "$root/engine/worker.rs" "$checkout/crates/reader-core/examples/kindle-worker.rs"
cp "$root/engine/reviews.rs" "$checkout/crates/reader-core/examples/kindle_reviews.rs"
cp "$root/engine/covers.rs" "$checkout/crates/reader-core/examples/kindle_covers.rs"
cp "$root/engine/local_books.rs" "$checkout/crates/reader-core/examples/kindle_local_books.rs"
cp "$root/engine/txt_import.rs" "$checkout/crates/reader-core/examples/kindle_txt_import.rs"
cp "$root/engine/epub.rs" "$checkout/crates/reader-core/examples/kindle_epub.rs"
cp "$root/engine/epub_sections.rs" "$checkout/crates/reader-core/examples/kindle_epub_sections.rs"
for module in import html docx rtf; do
    cp "$root/engine/document_$module.rs" "$checkout/crates/reader-core/examples/kindle_document_$module.rs"
done
cp "$root/engine/fb2.rs" "$checkout/crates/reader-core/examples/kindle_fb2.rs"
cp "$root/engine/mobi.rs" "$checkout/crates/reader-core/examples/kindle_mobi.rs"
cp "$root/engine/fixed_pages.rs" "$checkout/crates/reader-core/examples/kindle_fixed_pages.rs"
cp "$root/engine/fixed_epub.rs" "$checkout/crates/reader-core/examples/kindle_fixed_epub.rs"
cp "$root/engine/imported-epub.css" "$checkout/crates/reader-core/examples/"
cp "$root/engine/update-key.hex" "$checkout/crates/reader-core/examples/"
for module in source_tools app_update maintenance dictionaries source_reviews; do
    cp "$root/engine/$module.rs" "$checkout/crates/reader-core/examples/kindle_$module.rs"
done
cp "$root/engine/upload.rs" "$checkout/crates/reader-core/examples/kindle_upload.rs"
cp "$root/engine/upload.html" "$checkout/crates/reader-core/examples/"
cp "$root/engine/sync_edits.rs" "$checkout/crates/reader-core/examples/kindle_sync_edits.rs"
cp "$root/engine/sync.rs" "$checkout/crates/reader-core/examples/kindle_sync.rs"
cp "$root/engine/shelf_groups.rs" "$checkout/crates/reader-core/examples/kindle_shelf_groups.rs"
cp "$root/engine/shelf_exchange.rs" "$checkout/crates/reader-core/examples/kindle_shelf_exchange.rs"
cp "$root/engine/shelf_catalog.rs" "$checkout/crates/reader-core/examples/kindle_shelf_catalog.rs"
cp "$root/engine/book_export.rs" "$checkout/crates/reader-core/examples/kindle_book_export.rs"
cp "$root/engine/book_link.rs" "$checkout/crates/reader-core/examples/kindle_book_link.rs"
cp "$root/engine/android_sync.rs" "$checkout/crates/reader-core/examples/kindle_android_sync.rs"
cp "$root/engine/review_rules.rs" "$checkout/crates/reader-core/src/kindle_review_rules.rs"
cp "$root/engine/android_chinese.rs" "$checkout/crates/reader-core/src/kindle_android_chinese.rs"
mkdir -p "$checkout/crates/reader-core/src/data"
cp "$root/engine/data/"android-{s2t,t2s,t2s-exclude}.txt "$checkout/crates/reader-core/src/data/"
cp "$root/engine/android_books.rs" "$checkout/crates/reader-core/examples/kindle_android_books.rs"
cp "$root/engine/android_annotations.rs" "$checkout/crates/reader-core/examples/kindle_android_annotations.rs"
cp "$root/engine/sync_annotations.rs" "$checkout/crates/reader-core/examples/kindle_sync_annotations.rs"
cp "$root/engine/reading_stats.rs" "$checkout/crates/reader-core/examples/kindle_reading_stats.rs"
cp "$root/engine/android_epub.rs" "$checkout/crates/reader-core/examples/kindle_android_epub.rs"
cp "$root/engine/android_history.rs" "$checkout/crates/reader-core/examples/kindle_android_history.rs"
cp "$root/engine/android_typography.rs" "$checkout/crates/reader-core/examples/kindle_android_typography.rs"
cp "$root/engine/android_replacements.rs" "$checkout/crates/reader-core/examples/kindle_android_replacements.rs"
cp "$root/engine/footnotes.rs" "$checkout/crates/reader-core/src/kindle_footnotes.rs"
cp "$root/engine/illustrations.rs" "$checkout/crates/reader-core/src/kindle_illustrations.rs"
cp "$root/engine/java_regex.rs" "$checkout/crates/reader-core/src/kindle_java_regex.rs"
cp "$root/engine/source_session.rs" "$checkout/crates/reader-core/src/kindle_source_session.rs"
cp "$root/engine/login_headers.rs" "$checkout/crates/reader-core/src/kindle_login_headers.rs"
cp "$root/engine/script_cookies.rs" "$checkout/crates/reader-core/src/kindle_script_cookies.rs"
cp "$root/engine/script_cache.rs" "$checkout/crates/reader-core/src/kindle_script_cache.rs"
cp "$root/engine/rule_variables.rs" "$checkout/crates/reader-core/src/parser/kindle_rule_variables.rs"
cp "$root/engine/list_rules.rs" "$checkout/crates/reader-core/src/parser/kindle_list_rules.rs"
cp "$root/engine/catalog_update.rs" "$checkout/crates/reader-core/src/service/kindle_catalog_update.rs"
cp "$root/engine/chapter_boundaries.rs" "$checkout/crates/reader-core/src/service/kindle_chapter_boundaries.rs"
cp "$root/engine/script_selectors.rs" "$checkout/crates/reader-core/src/parser/kindle_script_selectors.rs"
cp "$root/engine/jsoup.rs" "$checkout/crates/reader-core/src/parser/kindle_jsoup.rs"
cp "$root/engine/script_selectors.js" "$checkout/crates/reader-core/src/parser/kindle_script_selectors.js"
cp "$root/engine/script_aes.rs" "$checkout/crates/reader-core/src/parser/kindle_script_aes.rs"
cp "$root/engine/script_aes.js" "$checkout/crates/reader-core/src/parser/kindle_script_aes.js"
cp "$root/engine/script_dates.rs" "$checkout/crates/reader-core/src/parser/kindle_script_dates.rs"
cp "$root/engine/source_charset.rs" "$checkout/crates/reader-core/src/crawler/kindle_source_charset.rs"
cp "$root/engine/search_template.rs" "$checkout/crates/reader-core/src/crawler/kindle_search_template.rs"
cp "$root/engine/script_http.rs" "$checkout/crates/reader-core/src/parser/kindle_script_http.rs"
cp "$root/engine/script_http.js" "$checkout/crates/reader-core/src/parser/kindle_script_http.js"
cp "$root/engine/script_login.rs" "$checkout/crates/reader-core/src/parser/kindle_script_login.rs"
cp "$root/engine/script_request.rs" "$checkout/crates/reader-core/src/parser/kindle_script_request.rs"
cp "$root/engine/script_request.js" "$checkout/crates/reader-core/src/parser/kindle_script_request.js"

# Decode candidate covers with the same JPEG and PNG decoder used by the bookshelf.
core="$root/native/core"
cover_dir="$(mkdir -p "$build_dir/cover-image/$target" && cd "$build_dir/cover-image/$target" && pwd)"
cover_hash=$(cat "$root/native/image.c" "$core/vendor/stb_image.h" | shasum -a 256 | cut -c1-16)
cover_lib="kindle_cover_$cover_hash"
"${cover_cc[@]}" -O2 -I "$core" -ffile-prefix-map="$core=/kindle-legado/native/core" \
    -c "$root/native/image.c" -o "$cover_dir/image.o"
"${cover_ar[@]}" rcs "$cover_dir/lib$cover_lib.a" "$cover_dir/image.o"

# Use the same EPUB document projection for bookmarks and for the reader.
projection_dir=$(mktemp -d "$cover_dir/epub.XXXXXX")
trap 'rm -rf "$projection_dir"' EXIT

# The file-format converter runs as a separate process, with libmobi's encryption code disabled.
mobi_archive="$build_dir/libmobi-$mobi_version.tar.gz"
if [ ! -f "$mobi_archive" ]; then
    curl --fail --location --retry 2 --output "$mobi_archive.part" \
        "https://github.com/bfabiszewski/libmobi/releases/download/v$mobi_version/libmobi-$mobi_version.tar.gz"
    printf '%s  %s\n' "$mobi_sha" "$mobi_archive.part" | shasum -a 256 -c
    mv "$mobi_archive.part" "$mobi_archive"
fi
printf '%s  %s\n' "$mobi_sha" "$mobi_archive" | shasum -a 256 -c
mobi_source="$projection_dir/libmobi"
mkdir "$mobi_source"
tar -xzf "$mobi_archive" --strip-components 1 -C "$mobi_source" libmobi-$mobi_version/src libmobi-$mobi_version/tools
patch -f -s --fuzz=0 -p1 -d "$mobi_source" < "$root/engine/libmobi-reflow.patch"
cp "$root/engine/mobi_stream.h" "$mobi_source/tools/"
# Keep the read-back check after copying each text record, even at -Os.
"${cover_cc[@]}" -Os -std=gnu99 -fno-builtin-memcmp -DUSE_XMLWRITER -DUSE_MINIZ -ffunction-sections -fdata-sections \
    -ffile-prefix-map="$mobi_source=/libmobi" -I "$mobi_source/src" \
    "$mobi_source/tools/"{mobitool,common}.c \
    "$mobi_source/src/"{buffer,compression,debug,index,memory,meta,parse_rawml,read,structure,util,write,opf,xmlwriter,miniz}.c \
    ${mobi_link[@]+"${mobi_link[@]}"} -o "$projection_dir/kindle-mobi"

projection_sources=("$core/chapter/document.c" "$root/native/epub_document.c"
    "$core/reader/layout.c" "$core/reader/epub_hyphen.c"
    "$core/vendor/liblinebreak/linebreak.c" "$core/vendor/liblinebreak/linebreakdata.c"
    "$core/vendor/liblinebreak/linebreakdef.c")
projection_objects=()
for source in "${projection_sources[@]}"; do
    object="$projection_dir/$(basename "$source").o"
    "${cover_cc[@]}" -O2 -ffunction-sections -fdata-sections -I "$projection_dir" -I "$core" \
        -ffile-prefix-map="$core=/kindle-legado/native/core" -ffile-prefix-map="$projection_dir=/kindle-legado/epub" \
        -c "$source" -o "$object"
    projection_objects+=("$object")
done
projection_hash=$(cat "${projection_sources[@]}" "$root/native/epub_document.h" \
    "$core/chapter/document.h" "$core/reader/"{layout,epub_hyphen}.h \
    "$core/vendor/liblinebreak/"*.h | shasum -a 256 | cut -c1-16)
projection_lib="kindle_epub_document_$projection_hash"
"${cover_ar[@]}" rcs "$cover_dir/lib$projection_lib.a" "${projection_objects[@]}"

cd "$checkout"
if [ "$target" != host ]; then
    target_dir="${CARGO_TARGET_DIR:-target}"
    mkdir -p "$target_dir"
    export KL_WORKER_SOURCE_DIR="$(pwd -P)"
    export KL_WORKER_TARGET_DIR="$(cd "$target_dir" && pwd -P)"
    # Put path mapping in Cargo's fingerprints so older cached crates cannot bypass it.
    rust_flags=(-C link-self-contained=no -C target-feature=+crt-static
        "--remap-path-prefix=$KL_WORKER_SOURCE_DIR=/kindle-legado/source"
        "--remap-path-prefix=$KL_WORKER_TARGET_DIR=/cargo/target")
    export CARGO_ENCODED_RUSTFLAGS="$(IFS=$'\x1f'; printf '%s' "${rust_flags[*]}")"
    export KL_WORKER_RUSTC_WRAPPER="${RUSTC_WRAPPER-${CARGO_BUILD_RUSTC_WRAPPER:-}}"
    export RUSTC_WRAPPER="$root/scripts/remap-worker-rustc.sh"
    if [ "${KL_CODE_OBFUSCATION:-0}" = 1 ]; then
        worker_link+=(-C "link-arg=-Wl,-T,$root/scripts/obfuscated-layout.ld")
    fi
fi
cargo rustc --locked --release -p reader-core --example kindle-worker ${cargo_flags[@]+"${cargo_flags[@]}"} \
    -- -L "native=$cover_dir" -l "static=$cover_lib" -l "static=$projection_lib" ${worker_link[@]+"${worker_link[@]}"}
if [ "$target" != host ]; then
    dest="$root/.build/device/kindle-legado/bin/$stage"
    mkdir -p "$dest"
    cp "${CARGO_TARGET_DIR:-target}/$target/release/examples/kindle-worker" "$dest/"
else
    dest="${CARGO_TARGET_DIR:-target}/release/examples"
fi
cp "$projection_dir/kindle-mobi" "$dest/"
pages=$(LEGADO_BUILD_DIR="$build_dir" bash "$root/scripts/build-pages.sh" "$target")
cp "$pages" "$dest/"
