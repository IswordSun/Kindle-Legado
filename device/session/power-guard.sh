#!/bin/sh
# Read-only firmware contract check, before any display/input/power takeover.
# ROOT is fixed on device; override only in the isolated host test harness.
ROOT=${KL_CORE_RELEASE_TEST_ROOT:-/mnt/us/kindle-legado}
DEVICE_FS=${KL_CORE_RELEASE_TEST_FS:-}
check_firmware() {
 type sha256sum >/dev/null 2>&1 || return 1
 power=$(sha256sum "$DEVICE_FS/usr/bin/powerd" 2>/dev/null | awk '{print $1}') || return 1
 library=$(sha256sum "$DEVICE_FS/usr/lib/libpowerutil.so.1.0" 2>/dev/null | awk '{print $1}') || return 1
 # Independently observed Voyage 5.13.6, 5.13.5, 5.12.2 and 5.10.3 implementations. Keep
 # daemon/library pairs together; matching either file alone is insufficient.
 case "$power:$library" in
  931e5c3332f51143e55ee9e06dfd727565448f530e59fe82684246d4bf3832c0:a60af093e8b976ab6cfe6452dc14492ecfd1f92f66e1d6607ec22a61e985bed8|\
  926fbfca08a736b3c6a8e622dc1ff160cdacda1544a32e17fc823255e0221dcf:1be8defbffbe30f0612322bab3aba41cd0a2916e850393c5d0a3cf715f5455c4|\
  6fc8f83e899a466b012f5ef48d2a140824645457e6946c3dfca8d88874854ad1:6892fae532a99d8506628bb7484658db2405fcf865697b3f8dfcc64dce202f4e|\
  ad87625e7db745bb255d4b4e7ce6a1a531029adee587684385e02ac12d7ca6b7:e04a644af7a897ea4f9ab4f84bec4ec3547e9dae7a3bdf1fe5afb6324f0fb6e8) ;;
  *) return 1;;
 esac
 [ ! -f "$DEVICE_FS/etc/upstart/statusbar.conf" ] || return 1
 for key in KAF_NAME BLANKET_NAME USB_CONFIGURED_EVENT USB_UNCONFIGURED_EVENT; do
  case "$key" in KAF_NAME) value=com.lab126.kaf;; BLANKET_NAME) value=com.lab126.blanket;; USB_CONFIGURED_EVENT) value=usbConfigured;; USB_UNCONFIGURED_EVENT) value=usbUnconfigured;; esac
  # Exact byte comparison without creating a firmware or temp file.
  actual=$(od -An -tx1 "$DEVICE_FS/etc/kdb.src/wario/system/daemon/powerd/$key" 2>/dev/null | tr -d ' \n') || return 1
  expected=$(printf 'RG002\n40\n<DATA>\n%s' "$value" | od -An -tx1 | tr -d ' \n')
  [ "$actual" = "$expected" ] || return 1
 done
 for command in lipc-get-prop lipc-set-prop lipc-wait-event initctl setsid nohup flock mount umount kdb; do
  type "$command" >/dev/null 2>&1 || return 1
 done
 [ -x "$DEVICE_FS/usr/bin/lua" ] || return 1
 return 0
}
