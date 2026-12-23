#!/bin/sh
# Sourceable, read-only platform selection matching KOReader's hardfp probe.
PLATFORM_FS=${KL_CORE_RELEASE_TEST_FS:-}
select_platform() {
 if [ -e "$PLATFORM_FS/lib/ld-linux-armhf.so.3" ]; then echo kindlehf; else echo kindlepw2; fi
}
check_gui_setup() {
 GUI_SETUP_REASON=framework-setup-query-failed
 if GUI_SETUP_STATUS=$(initctl status framework_setup 2>&1); then
  case "$GUI_SETUP_STATUS" in
   'framework_setup stop/waiting') GUI_SETUP_REASON=ready; return 0;;
   'framework_setup start/starting'|'framework_setup start/pre-start'|'framework_setup start/spawned'|\
   'framework_setup start/post-start'|'framework_setup start/running'|'framework_setup start/running, process '[0-9]*|\
   'framework_setup stop/pre-stop'|'framework_setup stop/stopping'|'framework_setup stop/killed'|\
   'framework_setup stop/post-stop') GUI_SETUP_REASON=framework-setup-in-progress;;
   *) GUI_SETUP_REASON=framework-setup-unknown-status;;
  esac
 else
  GUI_SETUP_STATUS_RC=$?
  case "$GUI_SETUP_STATUS_RC:$GUI_SETUP_STATUS" in
   '1:initctl: Unknown job: framework_setup'|'1:Unknown job: framework_setup') GUI_SETUP_REASON=framework-setup-absent; return 0;;
  esac
 fi
 return 1
}
check_portable() {
 PORTABLE_REASON=system-tools
 # PW1's shipped BusyBox hush has type but no command builtin.
 for tool in lipc-get-prop lipc-set-prop lipc-wait-event initctl setsid flock; do type "$tool" >/dev/null 2>&1 || return 1; done
 if ! type nohup >/dev/null 2>&1; then
  # PW1 ships setsid without nohup. Its launcher ignores HUP before exec.
  [ "${MODEL:-}" = Paperwhite1 ] || return 1
 fi
 if ! check_gui_setup; then PORTABLE_REASON=$GUI_SETUP_REASON; return 1; fi
 # KOReader stops the Upstart GUI job as a unit. This works for both the
 # X11/awesome stack used by PW2/PW3 and the KPP stack used by newer HF
 # firmware; process names such as Xorg/cvm are not a stable contract.
 PORTABLE_REASON=gui-job-lab126_gui
 state=$(initctl status lab126_gui 2>/dev/null) || return 1
 case "$state" in "lab126_gui start/running"*) ;; *) return 1;; esac
 if [ "${MODEL:-}" = Paperwhite1 ]; then
  PORTABLE_REASON=framework-not-ready
  [ "$(lipc-get-prop com.lab126.kaf frameworkStarted 2>/dev/null)" = 1 ] || return 1
 fi
 # The framework job is deliberately not a gate: KPP/HF may not expose it,
 # and X11-era firmware may expose it as a child of lab126_gui. Stopping the
 # GUI unit (above) is the stable contract used by KOReader.
 # KAF readiness publishing is only needed by powerd on some firmware. Keep
 # it optional so HF devices without a system Lua runtime can still start.
 KL_CORE_PORTABLE_LUA=
 [ -x "$PLATFORM_FS/usr/bin/lua" ] && KL_CORE_PORTABLE_LUA="$PLATFORM_FS/usr/bin/lua"
 PORTABLE_REASON=passcode-enabled
 [ ! -f "$PLATFORM_FS/var/local/system/userpasswdenabled" ] || return 1
 PORTABLE_REASON=usb-storage-exported-or-unknown
 [ "$("$ROOT/bin/usb-state.sh" --storage-safe)" = 0 ] || return 1
 PORTABLE_REASON=ready
 return 0
}
