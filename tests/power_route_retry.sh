#!/bin/sh
# Run the production watchdog's verifier against isolated command return codes.
set -eu
session="$(dirname "$0")/../device/session/kindle-session.sh"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
sed -n '/^power_route() {/,/^}/p; /^verify_power_route() {/,/^}/p' "$session" > "$tmp/functions"
. "$tmp/functions"
STATE=$tmp
POWER_TOOL=$tmp/tool
PORTABLE_POWER_TOOL=$tmp/tool
cat > "$POWER_TOOL" <<'TOOL'
set -eu
test "$1" = verify
echo attempt >> "$2/attempts"
if [ "$(wc -l < "$2/attempts")" -eq 1 ]; then exit "$FIRST"; fi
exit "$SECOND"
TOOL
check() {
    export FIRST="$1" SECOND="$2"
    : > "$tmp/attempts"
    rc=0
    verify_power_route > "$tmp/log" || rc=$?
    test "$rc" = "$3"
    test "$(wc -l < "$tmp/attempts")" -eq "$4"
    if [ "$rc" -ne 0 ]; then grep -q 'restore reason=power-route status=' "$tmp/log"; fi
}
for mode in warm portable; do
    if [ "$mode" = portable ]; then touch "$STATE/portable.sleep"; fi
    check 0 1 0 1
    check 1 0 1 1
    check 3 0 1 1
    for code in 2 127 139; do
        check "$code" 0 0 2
        check "$code" "$code" 1 2
        check "$code" 1 1 2
    done
done
echo "Power route retry tests passed"

# Recovering the stock screensaver is independent of the KDB comparison.
# Mock the property service, while running the actual restore and readback.
sed -n '/^stock_timeout_setup() {/,/^}/p; /^stock_call() {/,/^}/p; /^wait_stock_screensaver() {/,/^}/p; /^restore_stock_screensaver() {/,/^}/p' \
    "$(dirname "$session")/power-session.sh" > "$tmp/stock"
. "$tmp/stock"
usleep() { :; }
GET="$tmp/read-modules"
SET="$tmp/load-module"
export STATE
cat > "$GET" <<'EOF'
#!/bin/sh
set -eu
test "$*" = '-s com.lab126.blanket load'
echo read >> "$STATE/reads"
if [ "$(wc -l < "$STATE/reads")" -le "$FAIL_READS" ]; then exit 1; fi
cat "$STATE/modules"
EOF
cat > "$SET" <<'EOF'
#!/bin/sh
set -eu
test "$*" = '-s com.lab126.blanket load screensaver'
echo write >> "$STATE/writes"
case "$DELIVERY" in
    lost) exit 1 ;;
    late) echo screensaver >> "$STATE/modules"; exit 1 ;;
    delayed) echo 'splash screensaver' > "$STATE/modules" ;;
esac
EOF
chmod +x "$GET" "$SET"
check_stock() {
    export FAIL_READS="$1" DELIVERY="$2"
    : > "$STATE/reads"
    : > "$STATE/writes"
    touch "$STATE/stock-screensaver.restore"
    echo "$3" > "$STATE/modules"
    rc=0
    restore_stock_screensaver > "$STATE/out" 2> "$STATE/err" || rc=$?
    test "$rc" = "$4"
    test "$(wc -l < "$STATE/reads")" -eq "$5"
    test "$(wc -l < "$STATE/writes")" -eq "$6"
    if [ "$rc" = 0 ]; then
        test ! -f "$STATE/stock-screensaver.restore"
    else
        test -f "$STATE/stock-screensaver.restore"
    fi
}
check_stock 0 delayed 'screensaver usb' 0 1 0
check_stock 3 delayed usb 0 5 1
check_stock 4 delayed usb 1 4 0
check_stock 0 late usb 0 2 1
check_stock 0 lost usb 1 5 1
echo "Stock screensaver retry and readback tests passed"
