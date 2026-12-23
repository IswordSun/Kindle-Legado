#!/bin/sh
# Run the launch gate without taking ownership of a real display or USB service.
set -eu
device=$(cd "$(dirname "$0")/../device" && pwd)
fixture=$(mktemp -d)
trap 'rm -rf "$fixture"' EXIT
export fixture KL_CORE_RELEASE_TEST_FS="$fixture" KL_CORE_USB_TEST_PROC="$fixture/proc" KL_CORE_USB_TEST_SYS="$fixture/sys"
mkdir -p "$fixture/bin/kindlepw2" "$fixture/bin/kindlehf" "$fixture/lib" "$fixture/proc" \
    "$fixture/sys/class/udc/cable" "$fixture/sys/devices/platform/controller/gadget/lun0"
export lun="$fixture/sys/devices/platform/controller/gadget/lun0/file"
echo configured > "$fixture/sys/class/udc/cable/state"
echo '/dev/mock /mnt/us vfat rw 0 0' > "$fixture/proc/mounts"
cp "$device/session/platform.sh" "$device/session/usb-state.sh" "$fixture/bin/"
# Some firmware shells use built-in applets before looking at PATH.
{
    echo 'sleep() { "$fixture/bin/sleep" "$@"; }'
    echo 'pidof() { "$fixture/bin/pidof" "$@"; }'
    sed 's|^PATH=.*|PATH="$fixture/bin:$PATH"|;s|/proc/uptime|"$fixture/proc/uptime"|' \
        "${1:-$device/preflight.sh}"
} > "$fixture/preflight.sh"

cat > "$fixture/bin/mock" <<'MOCK'
#!/bin/sh
set -eu
step=$(cat "$fixture/step")
case "${0##*/}:$1" in
    sleep:1)
        test "$step" -lt 20 || exit 2
        echo $((step+1)) > "$fixture/step"
        if [ "$scenario" = export ]; then echo backing-store > "$lun"; fi
        if [ "$scenario" = suspend ]; then echo '800.40 0' > "$fixture/proc/uptime"; fi ;;
    lipc-get-prop:com.lab126.powerd)
        test "$2" = state
        if [ "$scenario:$step" = asleep:1 ]; then echo screenSaver; else echo active; fi ;;
    pidof:volumd) test "$scenario:$step" != no-volume:1 ;;
    initctl:status)
        if [ "$2" = lab126_gui ]; then
            test "$scenario:$step" != gui-lost:1 || exit 1
            echo 'lab126_gui start/running'
            exit 0
        fi
        test "$2" = framework_setup
        case "$scenario" in
            absent) echo 'initctl: Unknown job: framework_setup' >&2; exit 1 ;;
            absent-short) echo 'Unknown job: framework_setup' >&2; exit 1 ;;
            failed) echo 'Unknown job: framework_setup' >&2; exit 2 ;;
            bad-status) echo 'framework_setup start/unknown'; exit 0 ;;
            query-error) echo 'framework_setup stop/waiting'; exit 1 ;;
            ready|unsupported) echo 'framework_setup stop/waiting'; exit 0 ;;
        esac
        if [ "$scenario" = timeout ] || [ "$step" -lt 1 ] || [ "$scenario:$step" = transient:1 ]; then
            echo 'framework_setup start/running, process 4925'
        else
            echo 'framework_setup stop/waiting'
        fi ;;
    device-info:--check)
        echo probe >> "$fixture/probes"
        test "$scenario" != unsupported ;;
    *) exit 2 ;;
esac
MOCK
chmod +x "$fixture/bin/mock"
for name in sleep lipc-get-prop initctl pidof kindlehf/device-info kindlepw2/device-info; do
    ln -s "$fixture/bin/mock" "$fixture/bin/$name"
done

check() {
    export scenario=$1
    echo 0 > "$fixture/step"
    echo '94.50 43.95' > "$fixture/proc/uptime"
    : > "$lun"
    : > "$fixture/probes"
    result=0
    sh "$fixture/preflight.sh" > "$fixture/log" 2>&1 || result=$?
    waits=$(cat "$fixture/step")
    probes=$(grep -c '^probe$' "$fixture/probes" || :)
    if [ "$result/$waits/$probes" != "$2/$3/$4" ] || ! grep -Fq "$5" "$fixture/log"; then
        echo "$abi $scenario: exit/waits/probes=$result/$waits/$probes, expected $2/$3/$4" >&2
        cat "$fixture/log" >&2
        exit 1
    fi
    echo "$abi $scenario: exit=$result waits=$waits probes=$probes"
}
for abi in kindlepw2 kindlehf; do
    if [ "$abi" = kindlehf ]; then touch "$fixture/lib/ld-linux-armhf.so.3"; fi
    check ready 0 0 1 "target=$abi"
    check transient 0 2 1 "target=$abi"
    check absent 0 0 1 "target=$abi"
    check absent-short 0 0 1 "target=$abi"
    check timeout 1 12 0 'timeout'
    check failed 1 0 0 'query-failed'
    check query-error 1 0 0 'query-failed'
    check bad-status 1 0 0 'unknown-status'
    check suspend 1 1 0 'timeout'
    check asleep 1 1 0 'not awake'
    check gui-lost 1 1 0 'GUI is not ready'
    check no-volume 1 1 0 'volumd'
    check export 1 1 0 'storage is exported'
    check unsupported 1 0 1 'unsupported Kindle'
done
