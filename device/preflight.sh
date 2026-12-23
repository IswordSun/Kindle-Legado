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

. "$ROOT/bin/platform.sh"
target=$(select_platform)
probe="$ROOT/bin/$target/device-info"
[ -x "$probe" ] || fail "missing $target device-info"
[ -r "$ROOT/bin/usb-state.sh" ] || fail "missing USB state probe"

# The desktop can accept a tap while the one-shot setup job is finishing.
# Wait under the launcher's lock, before creating a session or pausing services.
# Revalidate the full gate after each sleep, including the final attempt.
waits=0
while :; do
    power=$(lipc-get-prop com.lab126.powerd state 2>/dev/null) || fail "cannot check power state"
    [ "$power" = active ] || fail "Kindle is not awake"
    gui=$(initctl status lab126_gui 2>/dev/null) || fail "stock GUI is not ready"
    case "$gui" in
        'lab126_gui start/running'*) ;;
        *) fail "stock GUI is not ready" ;;
    esac
    pidof volumd >/dev/null 2>&1 || fail "stock USB service (volumd) is not running"
    storage=$(sh "$ROOT/bin/usb-state.sh" --storage-safe) || fail "user storage is exported or unavailable"
    [ "$storage" = 0 ] || fail "user storage is exported or unavailable"
    if [ "$waits" -gt 0 ]; then
        # Don't honor a stale tap after a long suspend or a stalled boot.
        read -r now idle < /proc/uptime || fail "cannot check boot time"
        [ "${now%%.*}" -le "$deadline" ] || fail "framework setup timeout"
    fi
    if check_gui_setup; then break; fi
    [ "$GUI_SETUP_REASON" = framework-setup-in-progress ] || fail "$GUI_SETUP_REASON"
    if [ "$waits" -eq 0 ]; then
        read -r now idle < /proc/uptime || fail "cannot check boot time"
        deadline=$((${now%%.*} + 15))
        printf 'kindle-legado preflight: waiting for %s\n' "$GUI_SETUP_STATUS"
    fi
    [ "$waits" -lt 12 ] || fail "framework setup timeout"
    sleep 1
    waits=$((waits + 1))
done
if [ "$waits" -gt 0 ]; then
    printf 'kindle-legado preflight: %s after %s retries\n' "$GUI_SETUP_REASON" "$waits"
fi
if report=$("$probe" --check); then
    printf '%s\ntarget=%s\n' "$report" "$target"
else
    printf '%s\n' "$report"
    fail "unsupported Kindle display or input profile"
fi
