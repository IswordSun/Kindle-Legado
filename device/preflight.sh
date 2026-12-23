#!/bin/sh
# Inspect the launch contract while the stock UI still owns display and input.
set -eu
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH
ROOT=$(cd "$(dirname "$0")" && pwd)

fail() {
    printf 'kindle-legado preflight: %s\n' "$1" >&2
    exit 1
}

# This matches the hard-float loader probe used by KOReader.
target=kindlepw2
if [ -e /lib/ld-linux-armhf.so.3 ]; then target=kindlehf; fi
probe="$ROOT/bin/$target/device-info"
[ -x "$probe" ] || fail "missing $target device-info"
[ -r "$ROOT/bin/usb-state.sh" ] || fail "missing USB state probe"

case "$(lipc-get-prop com.lab126.powerd state 2>/dev/null)" in
    active) ;;
    *) fail "Kindle is not awake" ;;
esac
case "$(initctl status lab126_gui 2>/dev/null)" in
    'lab126_gui start/running'*) ;;
    *) fail "stock GUI is not ready" ;;
esac
setup=$(initctl status framework_setup 2>&1) || :
case "$setup" in
    'framework_setup stop/waiting'|'initctl: Unknown job: framework_setup'|'Unknown job: framework_setup') ;;
    *) fail "stock framework setup is still pending" ;;
esac
# The session must be able to journal and pause the stock USB service before
# it takes over the display. Fail here while the stock UI still owns it.
pidof volumd >/dev/null 2>&1 || fail "stock USB service (volumd) is not running"
[ "$(sh "$ROOT/bin/usb-state.sh" --storage-safe)" = 0 ] || fail "user storage is exported or unavailable"
if report=$("$probe" --check); then
    printf '%s\ntarget=%s\n' "$report" "$target"
else
    printf '%s\n' "$report"
    fail "unsupported Kindle display or input profile"
fi
