#!/bin/sh
# Read-only cable state by default; --storage-safe also accepts a safely
# ejected classic gadget with local writable storage. Never detaches a LUN.
set -eu
SYS=${KL_CORE_USB_TEST_SYS:-/sys}
PROC=${KL_CORE_USB_TEST_PROC:-/proc}
FS=${KL_CORE_RELEASE_TEST_FS:-}
case "${1:-}" in ''|--path|--storage-safe|--local-storage) ;; *) exit 2;; esac
local_writable_storage() {
 awk '
  $2=="/mnt/us" {
   mounts++
   if($3!="fuse.fsp" && $3!="vfat") next
   n=split($4,opts,","); rw=0; ro=0
   for(i=1;i<=n;i++) {if(opts[i]=="rw") rw=1; if(opts[i]=="ro") ro=1}
   if(rw && !ro) writable=1
  }
  END {exit !(mounts==1 && writable)}' "$PROC/mounts"
}
read_storage_luns() {
 luns=0
 released=1
 for path in "$SYS"/devices/platform/*/gadget/gadget-lun*/file "$SYS"/devices/platform/*/gadget/lun*/file; do
  [ -f "$path" ] || continue
  luns=$((luns + 1))
  backing=$(cat "$path") || return 1
  [ -z "$backing" ] || released=0
 done
}
case "${1:-}" in
 --local-storage)
  # The watchdog already owns volumd. The cable flag alone is not an export.
  local_writable_storage && read_storage_luns && [ "$released" = 1 ]
  exit $? ;;
 --storage-safe)
  if ! local_writable_storage; then printf '1\n'; exit 0; fi
  read_storage_luns || exit 1
  if [ "$released" = 0 ]; then printf '1\n'; exit 0; fi ;;
esac
found=0
value=0
selected=
legacy_charger=0
pw1_network_storage_safe() {
 # The original UDC permits exactly one gadget driver. Prove the observed
 # Ethernet-only binding; absence of a mass-storage LUN alone proves nothing.
 if printf '0\n' | cmp -s "$charging" -; then :
 elif printf '1\n' | cmp -s "$charging" -; then :
 else return 1; fi
 udc="$SYS/devices/platform/fsl-usb2-udc"
 for directory in "$udc" "$udc/gadget" "$udc/gadget/net" "$SYS/module/arcotg_udc_yoshime/holders"; do
  [ -d "$directory" ] && [ ! -L "$directory" ] || return 1
 done
 [ "$(readlink "$udc/driver")" = ../../../bus/platform/drivers/fsl-usb2-udc ] || return 1
 for module in g_ether arcotg_udc_yoshime; do
  [ -d "$SYS/module/$module" ] && [ ! -L "$SYS/module/$module" ] || return 1
  [ -f "$SYS/module/$module/initstate" ] && [ ! -L "$SYS/module/$module/initstate" ] || return 1
  printf 'live\n' | cmp -s "$SYS/module/$module/initstate" - || return 1
 done
 holders=0
 for holder in "$SYS/module/arcotg_udc_yoshime/holders/"*; do
  [ -e "$holder" ] || [ -L "$holder" ] || continue
  holders=$((holders + 1))
  [ "$holder" = "$SYS/module/arcotg_udc_yoshime/holders/g_ether" ] || return 1
  [ "$(readlink "$holder")" = ../../g_ether ] || return 1
 done
 [ "$holders" = 1 ] || return 1
 [ -d "$udc/gadget/net/usb0" ] && [ ! -L "$udc/gadget/net/usb0" ] || return 1
 [ "$(readlink "$udc/gadget/net/usb0/device")" = ../../../gadget ] || return 1
 for interface in "$udc/gadget/net/"*; do
  [ "$interface" = "$udc/gadget/net/usb0" ] || return 1
 done
 for module in "$SYS/module/"g_* "$SYS/module/"usb_f_mass_storage; do
  [ -e "$module" ] || [ -L "$module" ] || continue
  [ "$module" = "$SYS/module/g_ether" ] || return 1
 done
 luns=$(find "$SYS/devices/platform" -name '*lun*') || return 1
 [ -z "$luns" ] || return 1
 awk '
  $2=="/mnt/us" || $2=="/mnt/base-us" {
   n=split($4,opts,","); rw=0; ro=0
   for(i=1;i<=n;i++) {if(opts[i]=="rw") rw=1; if(opts[i]=="ro") ro=1}
   if($2=="/mnt/us") {us++; if($3=="fuse.fsp" && rw && !ro) usok=1}
   else {base++; if($3=="vfat" && rw && !ro) baseok=1}
  }
  END {exit !(us==1 && base==1 && usok && baseok)}' "$PROC/mounts"
}
for path in "$SYS"/devices/platform/*/gadget/connected "$SYS"/class/udc/*/state; do
 [ -f "$path" ] || continue
 state=$(cat "$path")
 case "$state" in 0|'not attached'|disconnected) current=0;; 1|configured|attached|powered|default|addressed|suspended) current=1;; *) exit 1;; esac
 found=1
 if [ "$current" = 1 ]; then
  value=1; selected=$path
  [ "${1:-}" = --storage-safe ] || break
 elif [ "$value" = 0 ]; then selected=$path; fi
done
if [ "$found" = 0 ]; then
 # PW1 has no UDC cable attribute. Accept only its observed charger paired
 # with the original button driver/KDB identity, never an arbitrary supply.
 path="$SYS/devices/platform/aplite_charger.0/connected"
 device="$SYS/devices/virtual/misc/yoshibutton/dev"
 key="$FS/etc/kdb.src/yoshime3/system/daemon/powerd/POWERBUTTON"
 charging="$SYS/devices/platform/aplite_charger.0/charging"
 for file in "$device" "$key" "$charging"; do [ -f "$file" ] && [ ! -L "$file" ] || exit 1; done
 [ "$(readlink "$SYS/devices/platform/aplite_charger.0/driver")" = ../../../bus/platform/drivers/aplite_charger ] || exit 1
 printf '10:158\n' | cmp -s "$device" - || exit 1
 printf 'RG002\n40\n<DATA>\nyoshibutton' | cmp -s "$key" - || exit 1
 if [ -e "$path" ] || [ -L "$path" ]; then
  [ -f "$path" ] && [ ! -L "$path" ] || exit 1
  if printf '0\n' | cmp -s "$path" -; then value=0
  elif printf '1\n' | cmp -s "$path" -; then value=1
  else exit 1; fi
 else
  # The original PW1 driver removes only connected on unplug, retaining
  # charging=0 and its driver binding. Driver removal deletes both files.
  # Ask the native reader for ENOENT specifically; shell -e conflates errors.
  helper=${KL_CORE_FRAMEWORK_TOOL:-${KL_CORE_RELEASE_TEST_ROOT:-/mnt/us/kindle-legado}/bin/kindlepw2/framework-session}
  [ -f "$helper" ] && [ ! -L "$helper" ] && [ -x "$helper" ] || exit 1
  "$helper" --file-absent "$path" || exit 1
  printf '0\n' | cmp -s "$charging" - || exit 1
  value=0
 fi
 found=1;selected=$path;legacy_charger=1
fi
[ "$found" = 1 ] || exit 1
if [ "${1:-}" = --storage-safe ] && [ "$value" = 1 ] && [ "$legacy_charger" = 1 ]; then
 if pw1_network_storage_safe; then value=0; fi
fi
if [ "${1:-}" = --storage-safe ] && [ "$value" = 1 ] && [ "$legacy_charger" = 0 ]; then
 # Host eject releases the backing LUN and remounts /mnt/us without clearing
 # connected. Require both observations; a cable/charger flag is insufficient.
 if [ "$luns" -gt 0 ]; then value=0; fi
fi
case "${1:-}" in --path) printf '%s\n' "$selected";; ''|--storage-safe) printf '%s\n' "$value";; *) exit 2;; esac
