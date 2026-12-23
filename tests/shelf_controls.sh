#!/usr/bin/env bash
set -euo pipefail
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cat > "$work/get" <<'GET'
#!/bin/sh
echo "$@" >> reads
if test "$2" = BTstate && test -e unreadable; then exit 1; fi
if test -e stall; then touch blocked; exec sleep 10; fi
case "$1:$2" in
  com.lab126.cmd:wirelessEnable|com.lab126.wifid:enable|com.lab126.btfd:BTstate|com.lab126.powerd:flIntensity|com.lab126.powerd:battLevel|com.lab126.powerd:isCharging) test -f "$2" && read -r n < "$2" && echo "$n";;
  com.lab126.btfd:isAudibleAvailable) echo 1;;
  com.lab126.powerd:flMaxIntensity) echo 24;;
  com.lab126.wifid:scanState) echo idle;;
  com.lab126.wifid:cmState) echo CONNECTED;;
  *) exit 1;;
esac
GET
cat > "$work/set" <<'SET'
#!/bin/sh
echo "$@" >> writes
test ! -f ignore || exit 0
case "$1:$2:$3" in
  -s:com.lab126.wifid:scan) test -z "$4" && echo scan >> scans;;
  -s:com.lab126.cmd:ensureConnection) echo "${4#wifi:}" > current;;
  -i:com.lab126.wifid:enable)
    echo "$4" > enable
    rm -f wlan
    if [ "$4" = 1 ]; then
        python3 -c 'import socket; socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM).bind("wlan")'
        echo 00:11:22:33:44:55 > address
    else
        rm -f address
    fi;;
  -i:com.lab126.cmd:wirelessEnable|-i:com.lab126.powerd:flIntensity)
    echo "$4" > "$3"
    if test "$3:$4" = wirelessEnable:1 && test -e hold_enable; then
        touch enabling
        while test -e hold_enable; do sleep 0.01; done
    fi;;
  -s:com.lab126.btfd:BTenable)
    if test -e late; then
        (sleep 1 && echo 1 > BTstate) </dev/null >/dev/null 2>&1 &
        exit 1
    fi
    if test "$4" = true; then echo 1; else echo 0; fi > BTstate;;
  *) exit 1;;
esac
SET
cat > "$work/initctl" <<'INIT'
#!/bin/sh
test "$1" = status || exit 1
if [ -S wlan ]; then echo "$2 start/running"; else echo "$2 stop/waiting"; fi
INIT
cat > "$work/wpa" <<'WPA'
#!/bin/sh
test -e use_wpa || exit 1
case "$3" in
  status) test -e switched && printf 'ssid=Test AP\n';;
  scan_results)
    printf '00:11:22:33:44:55\t5180\t-52\t[WPA2-PSK-CCMP][ESS]\tTest\\x20AP\n'
    printf '00:11:22:33:44:56\t2412\t-51\t[ESS]\tGuest\n'
    printf '00:11:22:33:44:57\t2412\t-50\t[ESS][UTF-8]\tCafe\n'
    printf '00:11:22:33:44:58\t2412\t-56\t[WPS][ESS][UTF-8]\tLobby\n'
    printf '00:11:22:33:44:59\t2412\t-59\t[WPA2-EAP-CCMP][ESS][UTF-8]\tOffice\n'
    printf '00:11:22:33:44:60\t2412\t-60\t[UNKNOWN][ESS]\tOther\n';;
  list_networks)
    printf 'network id / ssid / bssid / flags\n0\tTest AP\tany\t\n1\tGuest\tany\t[CURRENT]\n2\tDistant\tany\t\n';;
  *) exit 1;;
esac
WPA
cat > "$work/hash" <<'HASH'
#!/bin/sh
case "$3" in
  currentEssid)
    test -e use_wpa && exit 1
    printf '{essid="%s", netid=(2)}\n' "$(cat current)";;
  scanList)
    if test -e empty_scan; then exit 0; fi
    if test -e stuck; then touch waiting; exec sleep 10; fi
    echo '{essid="Test AP", key_mgmt="WPA-PSK",netid=(2)}'
    echo '{essid="手机热点", key_mgmt="WPA-PSK",netid=(-1)}'
    echo '{essid="Guest", key_mgmt="NONE",netid=(-1)}'
    echo '{essid="Test AP", key_mgmt="WPA-PSK",netid=(2)}'
    echo '{essid="Saved", key_mgmt="WPA-PSK",netid=(-1)}';;
  profileData)
    echo '{essid="Saved",secured="yes"}'
    echo '{essid="Distant",secured="yes"}'
    echo '{essid="Test AP ",secured="yes"}';;
  *)
    test "$2" = createProfile && test "$#" = 2 || exit 1
    IFS= read -r line
    case "$line" in
      '{essid="手机热点", secured="yes", psk="qqqqqqqq", store_nw_user_pref=(0)}') touch secured;;
      '{essid="Guest", secured="no"}') touch guest;;
      *) exit 1;;
    esac;;
esac
HASH
chmod 700 "$work/get" "$work/set" "$work/initctl" "$work/hash" "$work/wpa"
flags=(-ffunction-sections -fdata-sections)
if [[ $(uname) == Darwin ]]; then flags+=(-Wl,-dead_strip); else flags+=(-Wl,--gc-sections); fi
read -r -a ft <<< "${FT_FLAGS:-$(pkg-config --cflags --libs freetype2)}"
"${CC:-cc}" -O1 -DKL_DEVICE -Inative -Inative/core -Inative/core/ui -Inative/core/eink "${flags[@]}" \
  "-DKL_CORE_LIPC_GET=\"$work/get\"" "-DKL_CORE_LIPC_SET=\"$work/set\"" \
  "-DKL_HASH_TOOL=\"$work/hash\"" "-DKL_WPA_TOOL=\"$work/wpa\"" \
  "-DKL_CORE_WIFI_GET=\"$work/get\"" "-DKL_CORE_WIFI_SET=\"$work/set\"" "-DKL_CORE_WIFI_INITCTL=\"$work/initctl\"" \
  '-DKL_CORE_WIFI_SOCKET="wlan"' '-DKL_CORE_WIFI_ADDRESS="address"' '-DKL_CORE_WIFI_OPERSTATE="operstate"' \
  -DKL_CORE_WIFI_TOTAL_MS=3600 -DKL_CORE_WIFI_OFF_MIN_MS=120 -DKL_CORE_WIFI_STABLE_MS=30 \
  native/reader_chrome.c native/shelf_controls.c native/wifi_picker.c native/wifi_networks.c tests/shelf_controls.c \
  native/core/ui/{status_view,text_keyboard,text_input,clipboard}.c \
  native/core/vendor/liblinebreak/{linebreak,linebreakdata,linebreakdef}.c native/core/reader/epub_hyphen.c \
  native/core/device/{frontlight,lipc,network,status}.c native/core/reader/{font,layout}.c \
  native/reader_script.c "${ft[@]}" -pthread -lm -o "$work/check"
font=${1:-"$PWD/.build/native-deps/LXGWWenKai-Regular.ttf"}
(cd "$work"
 # On macOS, the first launch of a new script can exceed the 800 ms
 # device deadline. Start the mocks once, keeping their logs separate.
 if [[ $(uname) == Darwin ]]; then
   mkdir preflight
   (cd preflight
    for mock in get set initctl wpa hash; do
      "../$mock" --probe >/dev/null || :
    done)
 fi
 echo "Test AP" > current
 python3 -c 'import socket; socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM).bind("wlan")'
 echo 00:11:22:33:44:55 > address
 TZ=UTC ./check "$font"
 test "$(grep -c 'btfd BTenable' writes)" = 3
 test "$(grep -c 'cmd wirelessEnable 0' writes)" -ge 2
 test "$(grep -c 'wifid enable 1' writes)" = 4
 test "$(grep -c 'wifid enable 0' writes)" -ge 2
 test -e secured && test -e guest
 ! grep -q qqqqqqqq writes
)
