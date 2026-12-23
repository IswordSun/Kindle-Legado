#!/usr/bin/env bash
set -eu

if [ -n "${CARGO_MANIFEST_DIR:-}" ]; then
    set -- "$@" "--remap-path-prefix=$KL_WORKER_SOURCE_DIR=/kindle-legado/source" \
        "--remap-path-prefix=$KL_WORKER_TARGET_DIR=/cargo/target"

    # Cargo gives local and remote registries different extraction directory names.
    case "$CARGO_MANIFEST_DIR" in
        */registry/src/*/*)
            registry="${CARGO_MANIFEST_DIR%/*}"
            set -- "$@" "--remap-path-prefix=$registry=/cargo/registry"
            ;;
    esac
fi

if [ -n "${KL_WORKER_RUSTC_WRAPPER:-}" ]; then
    exec "$KL_WORKER_RUSTC_WRAPPER" "$@"
fi
exec "$@"
