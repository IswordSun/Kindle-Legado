#!/usr/bin/env bash
set -eu
args=()
for arg in "$@"; do
    case "$arg" in
        --target=armv7-unknown-linux-musleabi|--target=armv7-unknown-linux-musleabihf)
            ;; # cc-rs supplies Rust's spelling, while Zig uses arm-linux-*.
        *) args+=("$arg") ;;
    esac
done
exec zig cc -target "${LEGADO_ZIG_TARGET:?missing Zig target}" -mcpu=cortex_a9 ${args[@]+"${args[@]}"}
