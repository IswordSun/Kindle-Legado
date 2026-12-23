#!/bin/sh
# Exercise the launcher's actual transaction with disposable application trees.
set -eu
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
source_file=$(dirname "$0")/../device/start.sh
sed -n '/^# Application update transaction/,/^# End application update transaction/p' "$source_file" > "$work/transaction"
[ -s "$work/transaction" ]
# The re-exec'd launcher records which version was selected.
make_tree() {
    tree=$1
    mkdir -p "$tree/bin" "$tree/assets" "$tree/licenses"
    printf '%s\n' "$2" > "$tree/VERSION"
    printf 'echo 0\n' > "$tree/bin/usb-state.sh"
    printf '%s\n' "$2" > "$tree/bin/kindle-worker"
    printf 'echo "%s" > "$ROOT/selected"\n' "$2" > "$tree/start.sh"
    echo 'exit 0' > "$tree/preflight.sh"
}

prepare() {
    ROOT="$work/$1"
    PRIVATE="$work/private-$1"
    export ROOT PRIVATE
    mkdir -p "$PRIVATE" "$ROOT/data" "$ROOT/inbox"
    echo notes > "$ROOT/data/progress"
    echo book > "$ROOT/inbox/sample"
    make_tree "$ROOT" 0.7.0
    make_tree "$ROOT/.app-update/ready" 0.7.1
    (cd "$ROOT/.app-update/ready"; sha256sum ../../VERSION VERSION start.sh preflight.sh bin/*) > "$PRIVATE/update.ready"
}
launch() {
    sh -ec 'recovering=0; . "$0"' "$work/transaction"
    [ "$(cat "$ROOT/data/progress")" = notes ]
    [ "$(cat "$ROOT/inbox/sample")" = book ]
}
check() {
    [ "$(cat "$ROOT/VERSION")" = "$1" ]
    [ "$(cat "$ROOT/bin/kindle-worker")" = "$1" ]
}
prepare success
sh -ec 'recovering=1; . "$0"' "$work/transaction"
check 0.7.0
launch
check 0.7.1
[ "$(cat "$ROOT/selected")" = 0.7.1 ]
mv "$PRIVATE/update.testing" "$PRIVATE/update.passed"
launch
check 0.7.1
[ ! -d "$ROOT/.app-update/previous" ]
prepare failed_launch
launch
check 0.7.1
launch
check 0.7.0
[ "$(cat "$ROOT/selected")" = 0.7.0 ]
prepare interrupted
mv "$PRIVATE/update.ready" "$PRIVATE/update.applying"
mkdir "$ROOT/.app-update/previous"
cp "$ROOT/start.sh" "$ROOT/.app-update/previous/"
mv "$ROOT/bin" "$ROOT/.app-update/previous/"
mv "$ROOT/.app-update/ready/bin" "$ROOT/"
mv "$ROOT/assets" "$ROOT/.app-update/previous/"
launch
check 0.7.0
[ -d "$ROOT/assets" ]
prepare changed_file
echo modified >> "$ROOT/.app-update/ready/bin/kindle-worker"
launch
check 0.7.0
[ ! -e "$PRIVATE/update.ready" ]
prepare additional_file
touch "$ROOT/.app-update/ready/bin/untrusted"
launch
check 0.7.0
prepare manual_upgrade
echo 0.9.0 > "$ROOT/VERSION"
launch
[ "$(cat "$ROOT/VERSION")" = 0.9.0 ]
echo 'Application swap, interrupted update, integrity checks and rollback passed.'
