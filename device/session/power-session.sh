#!/bin/sh
# Temporary bind mount only: firmware bytes and persistent KDB remain unchanged.
set -eu
umask 077
MODE=${1:?}; STATE=${2:?}
KAF_TARGET=${KL_CORE_POWER_KAF_FILE:-/etc/kdb.src/wario/system/daemon/powerd/KAF_NAME}
BLANKET_TARGET=${KL_CORE_POWER_BLANKET_FILE:-/etc/kdb.src/wario/system/daemon/powerd/BLANKET_NAME}
USB_IN_TARGET=${KL_CORE_POWER_USB_IN_FILE:-/etc/kdb.src/wario/system/daemon/powerd/USB_CONFIGURED_EVENT}
USB_OUT_TARGET=${KL_CORE_POWER_USB_OUT_FILE:-/etc/kdb.src/wario/system/daemon/powerd/USB_UNCONFIGURED_EVENT}
USB_IGNORE=${KL_CORE_POWER_USB_IGNORE:-/tmp/ignore_usb_sysfs}
MOUNTS=${KL_CORE_POWER_MOUNTS:-/proc/mounts}
PROC=${KL_CORE_POWER_PROC:-/proc}
MOUNT=${KL_CORE_POWER_MOUNT:-mount}
UMOUNT=${KL_CORE_POWER_UMOUNT:-umount}
LUA=${KL_CORE_POWER_LUA:-/usr/bin/lua}
PUBLISHER=${KL_CORE_POWER_PUBLISHER:-/mnt/us/kindle-legado/bin/power-ready.lua}
GET=${KL_CORE_LIPC_GET:-lipc-get-prop}
SET=${KL_CORE_LIPC_SET:-lipc-set-prop}
PROBE=${KL_CORE_LIPC_PROBE:-lipc-probe}
INITCTL=${KL_CORE_INITCTL:-/sbin/initctl}
KDB=${KL_CORE_POWER_KDB:-kdb}
SIGNAL=${KL_CORE_POWER_SIGNAL:-kill}
SETSID=${KL_CORE_SETSID:-setsid}
PRIVATE=${KL_CORE_POWER_ROUTE_ROOT:-/var/local/kindle-legado/power-routes}
ROUTE=com.isword.legado.power
case "$STATE" in /*) ;; *) exit 2;; esac
[ -d "$STATE" ] && [ ! -L "$STATE" ] || exit 1
NAME=${STATE##*/}
case "$NAME" in ''|.|..|*[!a-zA-Z0-9_-]*) exit 2;; esac
SOURCE="$PRIVATE/$NAME.kdb"
KEYS='KAF BLANKET USB_IN USB_OUT'
key_config() {
    KEY=$1
    KEY_SOURCE="$SOURCE"
    case "$KEY" in
        KAF) TARGET=$KAF_TARGET; ORIGINAL=com.lab126.kaf; VALUE=$ROUTE;;
        BLANKET) TARGET=$BLANKET_TARGET; ORIGINAL=com.lab126.blanket; VALUE=$ROUTE;;
        USB_IN) TARGET=$USB_IN_TARGET; ORIGINAL=usbConfigured; VALUE=legadoUsbConfiguredDisabled; KEY_SOURCE="$SOURCE.usb-in";;
        USB_OUT) TARGET=$USB_OUT_TARGET; ORIGINAL=usbUnconfigured; VALUE=legadoUsbUnconfiguredDisabled; KEY_SOURCE="$SOURCE.usb-out";;
        *) return 1;;
    esac
}
exec 9>"$STATE/power-route.lock"
flock -x 9
verify_failed() { printf 'power_route_verify_failed=%s\n' "$1" >&2; exit 1; }
mounted() {
    "${KL_CORE_FRAMEWORK_TOOL:?}" --mounted "$MOUNTS" "$@" 8>&- 9>&- && return 0
    [ "$?" = 1 ] || verify_failed mount-table
    return 1
}
equal_bytes() { "${KL_CORE_FRAMEWORK_TOOL:?}" --equal-bytes "$@" 8>&- 9>&-; }

# PW6 stock tools can fail before reading a property (loader exit 127 or
# SIGSEGV). Retry only the query, never a mount, signal or property change.
power_query() {
    query_name=$1; shift
    for query_attempt in 1 2; do
        if query_value=$("$@" 8>&- 9>&-); then
            printf '%s\n' "$query_value"
            return 0
        else
            query_status=$?
        fi
        [ "$query_attempt" = 1 ] || break
        case "$query_status" in 127|139) ;; *) break;; esac
        printf 'power_query_retry=%s status=%s\n' "$query_name" "$query_status" >&2
    done
    printf 'power_query_failed=%s status=%s\n' "$query_name" "$query_status" >&2
    return "$query_status"
}

daemon_name_ok() {
    # Existing comm files never fall back on an empty or unreadable result.
    # The native reader distinguishes ENOENT from every other open/read error.
    if [ -e "$PROC/$1/comm" ] || [ -L "$PROC/$1/comm" ]; then
        [ "$(cat "$PROC/$1/comm")" = powerd ]
    else
        [ -n "${KL_CORE_FRAMEWORK_TOOL:-}" ] && [ -x "$KL_CORE_FRAMEWORK_TOOL" ] || return 1
        [ "$("$KL_CORE_FRAMEWORK_TOOL" --process-name "$1")" = powerd ]
    fi
}
owned() {
    [ -f "$STATE/power-route.pid" ] || return 1
    read -r PID START < "$STATE/power-route.pid"
    case "$PID:$START" in *[!0-9:]*|:*|*:) return 1;; esac
    kill -0 "$PID" 2>/dev/null && [ "$(awk '{print $22}' "$PROC/$PID/stat" 2>/dev/null)" = "$START" ]
}
reload_powerd() {
    if [ "${KL_CORE_HAS_FRONTLIGHT:-1}" = 1 ]; then
        LEVEL=$(power_query frontlight "$GET" com.lab126.powerd flIntensity) || return 1
        case "$LEVEL" in ''|*[!0-9]*) return 1;; esac
        [ "$LEVEL" -le 24 ] || return 1
    fi
    # Voyage's HUP handler reloads its KDB keyset without frontlight_init or
    # replacing the daemon. Restarting powerd explicitly turns the lamp off.
    SERVICE=$(power_query powerd-status "$INITCTL" status powerd) || return 1
    case "$SERVICE" in 'powerd start/running, process '*) ;; *) return 1;; esac
    DAEMON_PID=${SERVICE##* }
    case "$DAEMON_PID" in ''|*[!0-9]*) return 1;; esac
    [ "$DAEMON_PID" -gt 1 ] && daemon_name_ok "$DAEMON_PID" || return 1
    DAEMON_START=$(awk '{print $22}' "$PROC/$DAEMON_PID/stat") || return 1
    case "$DAEMON_START" in ''|*[!0-9]*) return 1;; esac
    "$SIGNAL" -HUP "$DAEMON_PID" || return 1
    # Wait for the signal handler, with the live stock UI still answering LIPC.
    sleep 1
    [ "$(awk '{print $22}' "$PROC/$DAEMON_PID/stat")" = "$DAEMON_START" ] || return 1
    daemon_name_ok "$DAEMON_PID" || return 1
    n=0
    while ! "$SET" -i com.lab126.powerd preventScreenSaver 1; do
        [ "$n" -lt 5 ] || return 1
        sleep 1; n=$((n+1))
    done
    if [ "${KL_CORE_HAS_FRONTLIGHT:-1}" = 1 ]; then
        ACTUAL=$(power_query frontlight-after-reload "$GET" com.lab126.powerd flIntensity) || return 1
        [ "$ACTUAL" = "$LEVEL" ] || "$SET" -i com.lab126.powerd flIntensity "$LEVEL"
    fi
}
stock_timeout_setup() {
    stock_timeout=
    if timeout 1 true >/dev/null 2>&1; then
        stock_timeout=modern
    elif timeout -t 1 true >/dev/null 2>&1; then
        stock_timeout=legacy
    fi
}
stock_call() {
    case "${stock_timeout:-}" in
        modern) timeout 1 "$@" 8>&- 9>&- ;;
        legacy) timeout -t 1 "$@" 8>&- 9>&- ;;
        *) "$@" 8>&- 9>&- ;;
    esac
}
wait_stock_screensaver() {
    # Blanket acknowledges the write before its module list has caught up.
    for attempt in 1 2 3 4; do
        if MODULES=$(stock_call "$GET" -s com.lab126.blanket load); then
            case " $MODULES " in *[[:space:]]screensaver[[:space:]]*) LOADED=1;; *) LOADED=0;; esac
            [ "$LOADED" != "$1" ] || return 0
        elif [ "$1" = 0 ]; then
            # Detach is optional. Do not extend startup on an unresponsive GUI.
            return 1
        fi
        [ "$attempt" != 4 ] || return 1
        usleep 100000 9>&- 2>/dev/null || sleep 1
    done
}
# Paused Kindle UI services can replay sleep events after returning the display.
# Detach only a manageable stock module while the unlocked GUI is still live.
prepare_stock_screensaver() {
    PASSCODE="${KL_CORE_RELEASE_TEST_FS:-}/var/local/system/userpasswdenabled"
    [ ! -e "$PASSCODE" ] && [ ! -L "$PASSCODE" ] || return 0
    # Screensaver detach is optional. A stalled stock service must not hold up
    # the reader for the LIPC default timeout on each optional request.
    stock_timeout_setup
    for PROP in isScreenSaverLayerWindowActive passwordDialogEnabled; do
        ACTIVE=$(stock_call "$GET" -i com.lab126.winmgr "$PROP") || return 0
        [ "$ACTIVE" = 0 ] || return 0
    done
    PROPS=$(stock_call "$PROBE" com.lab126.blanket) || return 0
    printf '%s\n' "$PROPS" | awk '
        $1=="rw" && $2=="Str" && $3=="load" {load=1}
        ($1=="rw" || $1=="w") && $2=="Str" && $3=="unload" {unload=1}
        END {exit !(load && unload)}' || return 0
    MODULES=$(stock_call "$GET" -s com.lab126.blanket load) || return 0
    case " $MODULES " in
        *[[:space:]]ad_screensaver[[:space:]]*) return 0;;
        *[[:space:]]screensaver[[:space:]]*) ;;
        *) return 0;;
    esac
    touch "$STATE/stock-screensaver.restore" || return 1
    if stock_call "$SET" -s com.lab126.blanket unload screensaver && wait_stock_screensaver 0; then
        echo 'stock screensaver detached for native sleep'
    else
        echo 'stock screensaver detach unconfirmed; restoration still scheduled'
    fi
}
restore_stock_screensaver() {
    [ -f "$STATE/stock-screensaver.restore" ] || return 0
    # Restore runs in a new shell. Resumed threads can precede the stock
    # blanket service becoming reachable. Retry reads, not the load command.
    stock_timeout_setup
    for attempt in 1 2 3 4; do
        if MODULES=$(stock_call "$GET" -s com.lab126.blanket load); then break; fi
        echo "stock_screensaver_query_failed attempt=$attempt" >&2
        [ "$attempt" != 4 ] || return 1
        usleep 100000 9>&- 2>/dev/null || sleep 1
    done
    case " $MODULES " in
        *[[:space:]]screensaver[[:space:]]*) ;;
        *)
            # A timeout can occur after delivery. Confirm the actual state.
            stock_call "$SET" -s com.lab126.blanket load screensaver ||
                echo 'stock_screensaver_load_unconfirmed' >&2
            wait_stock_screensaver 1 || { echo 'stock_screensaver_not_loaded' >&2; return 1; }
            ;;
    esac
    rm "$STATE/stock-screensaver.restore" || return 1
    echo 'stock screensaver restored'
}
case "$MODE" in
prepare)
    [ ! -e "$STATE/recovering" ] && [ ! -e "$STATE/power-route.request" ] || exit 1
    for KEY in $KEYS; do
        key_config "$KEY"
        mounted "$TARGET" && exit 1
        printf 'RG002\n40\n<DATA>\n%s' "$ORIGINAL" > "$STATE/power-route.$KEY.original"
        equal_bytes "$TARGET" "$STATE/power-route.$KEY.original" || exit 1
    done
    # libpowerutil also probes the USB gadget directly on wake. The firmware's
    # own override suppresses that fallback without hiding charger status.
    [ ! -L "$USB_IGNORE" ] || exit 1
    if [ -e "$USB_IGNORE" ]; then [ -f "$USB_IGNORE" ] || exit 1; fi
    [ -f "$PUBLISHER" ] && [ -x "$LUA" ] || exit 1
    printf 'RG002\n40\n<DATA>\n%s' "$ROUTE" > "$STATE/power-route.kdb"
    touch "$STATE/power-route.request"
    if [ ! -e "$USB_IGNORE" ]; then
        printf '%s\n' "$NAME" > "$STATE/usb-ignore.token"
        touch "$STATE/usb-ignore.request"
        (set -C; cat "$STATE/usb-ignore.token" > "$USB_IGNORE")
    fi
    # libkdb maps the file; /mnt/us FUSE does not support the required mmap.
    # Keep only the journal on USB storage, the mounted source on native FS.
    [ ! -L "$PRIVATE" ] || exit 1
    mkdir -p "$PRIVATE"; chmod 700 "$PRIVATE"
    (set -C; cat "$STATE/power-route.kdb" > "$SOURCE")
    for KEY in USB_IN USB_OUT; do
        key_config "$KEY"
        printf 'RG002\n40\n<DATA>\n%s' "$VALUE" > "$STATE/power-route.$KEY.kdb"
        (set -C; cat "$STATE/power-route.$KEY.kdb" > "$KEY_SOURCE")
    done
    "$SETSID" "$LUA" "$PUBLISHER" "$STATE" 9>&- >"$STATE/power-route.log" 2>&1 </dev/null &
    # Do not wait a whole second when the publisher becomes ready immediately.
    # Count tenths of a second, with the original one-second fallback.
    n=0
    while [ ! -f "$STATE/power-route.ready" ]; do
        [ "$n" -lt 50 ] && [ ! -e "$STATE/recovering" ] || exit 1
        if usleep 100000 9>&- 2>/dev/null; then
            n=$((n+1))
        else
            sleep 1; n=$((n+10))
        fi
    done
    owned || verify_failed publisher
    READY=$(power_query publisher-framework "$GET" -i "$ROUTE" frameworkStarted) || exit 1
    [ "$READY" = 1 ] || verify_failed publisher-framework
    MODULES=$(power_query publisher-modules "$GET" -s "$ROUTE" load) || exit 1
    [ -z "$MODULES" ] || verify_failed publisher-modules
    [ ! -e "$STATE/recovering" ] || exit 1
    for KEY in $KEYS; do
        key_config "$KEY"
        "$MOUNT" --bind "$KEY_SOURCE" "$TARGET"
        mounted "$TARGET" && equal_bytes "$TARGET" "$KEY_SOURCE" || exit 1
    done
    for KEY in $KEYS; do
        key_config "$KEY"
        ACTUAL=$(power_query "kdb-$KEY" "$KDB" get "system/daemon/powerd/${TARGET##*/}") || exit 1
        [ "$ACTUAL" = "$VALUE" ] || verify_failed "kdb-$KEY"
    done
    # USB callbacks compare these two event names against the current keyset.
    # Ignore USBMS UI transitions while volumd is paused. Charging monitoring,
    # physical keys and Hall events use separate sources and remain enabled.
    # powerd caches KAF_NAME at startup. Reload only before native screen/input
    # ownership, with the independent runner watchdog already armed.
    touch "$STATE/power-route.reload"
    reload_powerd
    prepare_stock_screensaver
    touch "$STATE/power-route.active"
    echo 'power readiness route active (temporary bind)'
    ;;
verify)
    [ -f "$STATE/power-route.active" ] || verify_failed inactive
    owned || verify_failed publisher
    [ -f "$USB_IGNORE" ] && [ ! -L "$USB_IGNORE" ] || verify_failed usb-ignore-file
    set -- "$MOUNTS" "$KAF_TARGET" "$BLANKET_TARGET" "$USB_IN_TARGET" "$USB_OUT_TARGET" \
        "$SOURCE" "$SOURCE.usb-in" "$SOURCE.usb-out"
    if [ -f "$STATE/usb-ignore.request" ]; then set -- "$@" "$USB_IGNORE" "$STATE/usb-ignore.token"; fi
    # Keep the route lock (fd 9) through the final comparison.
    exec "${KL_CORE_FRAMEWORK_TOOL:?}" --verify-power-files "$@" 8>&- ;;
restore)
    [ -f "$STATE/power-route.request" ] || exit 0
    # The stock GUI has resumed. Recover the module and power route independently.
    restore_stock_screensaver || echo 'stock screensaver restoration pending' >&2
    for KEY in $KEYS; do
        key_config "$KEY"
        if mounted "$TARGET"; then
            equal_bytes "$TARGET" "$KEY_SOURCE" || exit 1
            "$UMOUNT" "$TARGET"
        fi
        ! mounted "$TARGET" && equal_bytes "$TARGET" "$STATE/power-route.$KEY.original" || exit 1
    done
    if [ -f "$STATE/usb-ignore.request" ]; then
        if [ -e "$USB_IGNORE" ] || [ -L "$USB_IGNORE" ]; then
            [ ! -L "$USB_IGNORE" ] && equal_bytes "$USB_IGNORE" "$STATE/usb-ignore.token" || exit 1
            rm "$USB_IGNORE"
        fi
        rm "$STATE/usb-ignore.request"
    fi
    if [ -f "$STATE/power-route.reload" ]; then
        reload_powerd
        rm -f "$STATE/power-route.reload"
    fi
    if owned; then kill -TERM "$PID"; fi
    rm -f "$SOURCE" "$SOURCE.usb-in" "$SOURCE.usb-out"
    rm -f "$STATE/power-route.active"
    [ ! -f "$STATE/stock-screensaver.restore" ] || exit 1
    echo 'power readiness route restored'
    ;;
*) exit 2;;
esac
