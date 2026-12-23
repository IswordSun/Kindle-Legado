#!/bin/sh
set -eu

probe=${1:?pass the staged usb-state.sh}
fixture=$(mktemp -d)
trap 'rm -rf "$fixture"' EXIT
export KL_CORE_USB_TEST_SYS="$fixture/sys" KL_CORE_USB_TEST_PROC="$fixture/proc"
cable="$KL_CORE_USB_TEST_SYS/class/udc/test/state"
lun="$KL_CORE_USB_TEST_SYS/devices/platform/test/gadget/lun0/file"
mounts="$KL_CORE_USB_TEST_PROC/mounts"
mkdir -p "$(dirname "$cable")" "$(dirname "$lun")" "$KL_CORE_USB_TEST_PROC"

launch_state() { sh "$probe" --storage-safe; }
owned_storage() { sh "$probe" --local-storage; }
expect_unavailable() {
    if owned_storage; then
        printf '%s\n' 'exported or unavailable storage passed the runtime check' >&2
        return 1
    fi
}

printf 'not attached\n' > "$cable"
printf 'fsp /mnt/us fuse.fsp rw,nosuid 0 0\n' > "$mounts"
test "$(launch_state)" = 0
owned_storage

# During reading, an attached cable without a storage gadget can be safe.
printf 'configured\n' > "$cable"
test "$(launch_state)" = 1
owned_storage

# A host-ejected classic gadget is also safe at launch.
: > "$lun"
test "$(launch_state)" = 0
owned_storage

printf '/dev/mmcblk0p4\n' > "$lun"
test "$(launch_state)" = 1
expect_unavailable
printf 'not attached\n' > "$cable"
test "$(launch_state)" = 1
expect_unavailable

: > "$lun"
printf 'fsp /mnt/us fuse.fsp ro,nosuid 0 0\n' > "$mounts"
test "$(launch_state)" = 1
expect_unavailable
: > "$mounts"
test "$(launch_state)" = 1
expect_unavailable
printf 'fsp /mnt/us fuse.fsp rw,nosuid 0 0\nfsp /mnt/us fuse.fsp ro,nosuid 0 0\n' > "$mounts"
test "$(launch_state)" = 1
expect_unavailable

printf 'USB preflight and runtime storage ownership passed\n'
