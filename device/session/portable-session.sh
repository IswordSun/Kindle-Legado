#!/bin/sh
# KOReader-style GUI teardown + KAF readiness, guarded by our strict UI journal.
# Initial cross-platform probe deliberately keeps native sleep inhibited.
set -eu
umask 077
MODE=${1:?}; STATE=${2:?}
INITCTL=${KL_CORE_INITCTL:-/sbin/initctl}
GET=${KL_CORE_LIPC_GET:-lipc-get-prop}
SETSID=${KL_CORE_SETSID:-setsid}
TOOL=${KL_CORE_FRAMEWORK_TOOL:?}
LUA=${KL_CORE_PORTABLE_LUA:-}
PUBLISHER=${KL_CORE_POWER_PUBLISHER:?}
BOOT=${KL_CORE_PORTABLE_BOOT:-/proc/sys/kernel/random/boot_id}
PROC=${KL_CORE_PORTABLE_PROC:-/proc}
case "$STATE" in /*) ;; *) exit 2;; esac
[ -d "$STATE" ] && [ ! -L "$STATE" ] || exit 1
exec 9>"$STATE/cold.lock"
flock -x 9
jobs='lab126_gui framework pillow statusbar'
status() {
 RESULT=$("$INITCTL" status "$1" 2>/dev/null) || { echo absent; return; }
 case "$RESULT" in "$1 start/running"*) echo running;; "$1 stop/waiting") echo stopped;; *) return 1;; esac
}
owned() {
 [ -f "$STATE/power-route.pid" ] || return 1
 read -r PID START < "$STATE/power-route.pid"
 case "$PID:$START" in *[!0-9:]*|:*|*:) return 1;; esac
 [ "$PID" -gt 1 ] && [ "$(awk '{print $22}' "$PROC/$PID/stat" 2>/dev/null)" = "$START" ] &&
 [ "$(awk '{print $3}' "$PROC/$PID/stat" 2>/dev/null)" != Z ] && kill -0 "$PID" 2>/dev/null
}
case "$MODE" in
prepare)
 [ ! -e "$STATE/cold.request" ] && [ ! -e "$STATE/recovering" ] || exit 1
 cat "$BOOT" > "$STATE/cold.boot"
 for job in $jobs; do status "$job" > "$STATE/cold.$job"; done
 [ "$(cat "$STATE/cold.lab126_gui")" = running ] || exit 1
 touch "$STATE/cold.request"
 for job in $jobs; do
  if [ "$(cat "$STATE/cold.$job")" = running ]; then
   "$INITCTL" stop "$job" || case "$(status "$job")" in stopped|absent) ;; *) exit 1;; esac
  fi
 done
 [ ! -e "$STATE/recovering" ] || exit 1
 "$TOOL" cold-prepare "$STATE/cold.before"
 # KAF is optional. On devices with a system Lua runtime, publishing
 # frameworkStarted keeps powerd's sleep queries from timing out. KPP/HF
 # firmware may not ship Lua; native sleep is inhibited in portable mode, so
 # the reader can run without this compatibility shim.
 if [ -n "$LUA" ] && [ -x "$LUA" ] && [ -f "$PUBLISHER" ]; then
  KL_CORE_READINESS_NAME=com.lab126.kaf "$SETSID" "$LUA" "$PUBLISHER" "$STATE" 9>&- > "$STATE/cold-publisher.log" 2>&1 </dev/null &
  n=0
  while [ ! -f "$STATE/power-route.ready" ]; do
   [ "$n" -lt 5 ] && [ ! -e "$STATE/recovering" ] || { echo 'KAF readiness publisher did not start; continuing without it'; break; }
   sleep 1; n=$((n+1))
  done
  if [ -f "$STATE/power-route.ready" ] && owned; then
   touch "$STATE/cold.kaf"
   [ "$("$GET" -i com.lab126.kaf frameworkStarted)" = 1 ] || echo 'KAF property not confirmed; continuing'
  fi
 fi
 touch "$STATE/cold.active"
 echo 'portable GUI isolated; native sleep inhibited'
 ;;
verify)
 [ -f "$STATE/cold.active" ] && "$TOOL" --equal-bytes "$BOOT" "$STATE/cold.boot" || exit 1
 [ ! -f "$STATE/cold.kaf" ] || owned || exit 1
 "$TOOL" cold-verify "$STATE/cold.before"
 ;;
restore)
 [ -f "$STATE/cold.request" ] || exit 0
 echo "portable restore step=boot-check"
 "$TOOL" --equal-bytes "$BOOT" "$STATE/cold.boot" || { echo "portable restore step=boot-check result=failed"; exit 1; }
 if [ -f "$STATE/cold.kaf" ] && owned; then
  echo "portable restore step=publisher-stop"
  kill -TERM "$PID"
  n=0
  while owned; do [ "$n" -lt 5 ] || exit 1; sleep 1; n=$((n+1)); done
 fi
 if [ -f "$STATE/cold.before" ]; then
  echo "portable restore step=cold-restore result=begin"
  if "$TOOL" cold-restore "$STATE/cold.before"; then
   echo "portable restore step=cold-restore result=ok"
  else
   echo "portable restore step=cold-restore result=failed"; exit 1
  fi
 fi
 for job in $jobs; do
  if [ "$(cat "$STATE/cold.$job")" = running ]; then
   echo "portable restore job=$job step=start"
   rc=0
   "$INITCTL" start "$job" || rc=$?
   echo "portable restore job=$job step=start rc=$rc"
   # Upstart may still be transitioning, even after a successful start.
   # Observe immediately, then twice more; never clear protection on failure.
   attempt=1
   while :; do
    observed=$(status "$job") || observed=unknown
    echo "portable restore job=$job step=status attempt=$attempt state=$observed"
    [ "$observed" != running ] || break
    [ "$attempt" -lt 3 ] || { echo "portable restore job=$job result=failed"; exit 1; }
    sleep 1; attempt=$((attempt+1))
   done
  fi
 done
 rm -f "$STATE/cold.active"
 echo 'portable GUI services restored'
 ;;
*) exit 2;;
esac
