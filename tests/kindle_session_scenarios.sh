#!/bin/sh
# Run against a staged copy on a disposable Kindle guest.
set -eu
root=${1:?pass the disposable application root}
runtime=$root
case "$root" in
    /var/local/kindle-legado-*-test) ;;
    /mnt/us/kindle-legado-*-test) runtime=/var/run/kindle-legado-runtime ;;
    *) exit 2 ;;
esac
guard=/var/run/kindle-legado-session/pending
private=/var/local/kindle-legado
staged_decoder="$private/runtime-kindle-pages"
staged_binaries="$private/runtime-bin"
overflow=/dev/shm/kindle-legado-runtime-bin
target=kindlepw2
if [ -e /lib/ld-linux-armhf.so.3 ]; then target=kindlehf; fi
test ! -e "$guard"
before=$(lipc-get-prop com.lab126.powerd preventScreenSaver)

await_session() {
    wait_for_frame=$1
    count=0
    while [ "$count" -lt 22 ]; do
        if [ -f "$guard" ]; then
            state=$(cat "$guard")
            case "$state" in "$private/runs/"*) ;; *) return 1 ;; esac
            if [ "$wait_for_frame" = no ] ||
                { [ -f "$state/app.pid" ] && grep -q 'eink present' "$state/app.log"; }; then
                return 0
            fi
        fi
        sleep 1
        count=$((count + 1))
    done
    return 1
}

await_recovery() {
    count=0
    # Newer stock GUIs can take longer to finish screensaver and entry restoration.
    while [ "$count" -lt 60 ]; do
        if [ -f "$state/done" ] && [ ! -f "$guard" ] && runtime_unlocked; then
            test "$(lipc-get-prop com.lab126.powerd preventScreenSaver)" = "$before"
            initctl status lab126_gui | grep -q 'start/running'
            [ "$runtime" = "$root" ] || assert_storage_clean
            return
        fi
        sleep 1
        count=$((count + 1))
    done
    return 1
}

runtime_unlocked() {
    [ "$runtime" = "$root" ] || (exec 9>"$private/runtime.lock"; flock -n 9)
}

assert_storage_clean() {
    for path in "$runtime" "${runtime}.stage" "$staged_binaries" "$staged_decoder" "$overflow"; do
        test ! -e "$path" && test ! -L "$path" || return 1
    done
}

assert_worker_helpers() {
    bin="$runtime/bin/$target"
    test "$runtime" != "$root" && test -L "$bin/kindle-worker" || return 0
    worker=$(readlink -f "$bin/kindle-worker") || return 1
    helper_dir=${worker%/*}
    case "$helper_dir" in "$staged_binaries"|"$overflow") ;; *) return 1 ;; esac
    for helper in kindle-mobi kindle-pages; do
        if [ -x "$bin/$helper" ]; then
            test "$bin/$helper" -ef "$helper_dir/$helper" || return 1
        fi
    done
}

(
    launch_log="$private/launch.log"
    lines=0
    if [ -f "$launch_log" ]; then lines=$(wc -l < "$launch_log"); fi
    initctl stop volumd
    trap 'initctl start volumd >/dev/null' EXIT
    if sh "$root/start.sh" --smoke-test; then exit 1; fi
    tail -n "+$((lines + 1))" "$launch_log" | grep -Fq 'stock USB service (volumd) is not running'
    test ! -e "$guard"
    test "$(lipc-get-prop com.lab126.powerd preventScreenSaver)" = "$before"
    initctl status lab126_gui | grep -q 'start/running'
    [ "$runtime" = "$root" ] || assert_storage_clean
)
echo MISSING_USB_SERVICE_REJECTED_BEFORE_HANDOFF

chapter="$root/inbox/chapter.txt"
backup=$(mktemp "$root/inbox/chapter.backup.XXXXXX")
cp "$chapter" "$backup"
trap 'mv -f "$backup" "$chapter"' EXIT
printf '\000test\n' > "$chapter"
sh "$root/start.sh" --smoke-test
await_session no
await_recovery
test "$(cat "$state/app.exit")" = 1
echo STARTUP_FAILURE_RESTORED
mv -f "$backup" "$chapter"
trap - EXIT

if grep -q 'event=power_prepared ' "$state/session.log"; then
    check_power_query() (
        export KL_TEST_QUERY_STATUS="$1"
        fixture=$(mktemp -d "$private/power-query-test.XXXXXX")
        trap 'rm -rf "$fixture"' EXIT
        cat > "$fixture/lipc-get-prop" <<'EOF'
#!/bin/sh
set -eu
if [ "$*" = '-i com.isword.legado.power frameworkStarted' ]; then
    cat /var/run/kindle-legado-session/pending > "$KL_TEST_POWER_QUERY/session"
    printf '%s\n' attempt >> "$KL_TEST_POWER_QUERY/attempts"
    if [ -f "$KL_TEST_POWER_QUERY/persistent" ] || [ ! -f "$KL_TEST_POWER_QUERY/failed" ]; then
        touch "$KL_TEST_POWER_QUERY/failed"
        exit "$KL_TEST_QUERY_STATUS"
    fi
fi
exec lipc-get-prop "$@"
EOF
        chmod 700 "$fixture/lipc-get-prop"
        KL_TEST_POWER_QUERY="$fixture" KL_CORE_LIPC_GET="$fixture/lipc-get-prop" sh "$root/start.sh" --smoke-test
        await_session yes
        test "$(wc -l < "$fixture/attempts")" -eq 2
        grep -q "power_query_retry=publisher-framework status=$KL_TEST_QUERY_STATUS" "$state/session.log"
        grep -q 'event=power_prepared ' "$state/session.log"
        kill -TERM "$(cat "$state/app.pid")"
        await_recovery
        echo POWER_QUERY_CRASH_RETRIED

        : > "$fixture/attempts"
        : > "$fixture/session"
        touch "$fixture/persistent"
        KL_TEST_POWER_QUERY="$fixture" KL_CORE_LIPC_GET="$fixture/lipc-get-prop" sh "$root/start.sh" --smoke-test
        count=0
        while [ "$count" -lt 22 ] && [ ! -s "$fixture/session" ]; do
            sleep 1
            count=$((count + 1))
        done
        state=$(cat "$fixture/session")
        case "$state" in "$private/runs/"*) ;; *) exit 1;; esac
        await_recovery
        test "$(wc -l < "$fixture/attempts")" -eq 2
        grep -q "power_query_failed=publisher-framework status=$KL_TEST_QUERY_STATUS" "$state/session.log"
        test ! -e "$state/app.launch"
        echo POWER_QUERY_CRASH_RESTORED
    )
    check_power_query 139
    check_power_query 127
fi

(
    fixture=$(mktemp -d "$private/watchdog-test.XXXXXX")
    trap 'rm -rf "$fixture"' EXIT
    cat > "$fixture/setsid" <<'EOF'
#!/bin/sh
set -eu
[ "$3" = --watchdog ] || exec setsid "$@"
printf '%s\n' "$4" >> "$KL_TEST_WATCHDOG/attempts"
if [ -f "$KL_TEST_WATCHDOG/permanent" ] || [ ! -f "$KL_TEST_WATCHDOG/first" ]; then
    touch "$KL_TEST_WATCHDOG/first"
    echo 'injected watchdog starter failure' >&2
    exit 75
fi
exec setsid "$@"
EOF
    chmod 700 "$fixture/setsid"
    KL_TEST_WATCHDOG="$fixture" KL_CORE_SETSID="$fixture/setsid" sh "$root/start.sh" --smoke-test
    await_session yes
    test "$(wc -l < "$fixture/attempts")" -eq 2
    grep -q 'watchdog startup exited attempt=1 status=75' "$state/session.log"
    kill -TERM "$(cat "$state/app.pid")"
    await_recovery
    echo WATCHDOG_START_RETRIED

    : > "$fixture/attempts"
    touch "$fixture/permanent"
    KL_TEST_WATCHDOG="$fixture" KL_CORE_SETSID="$fixture/setsid" sh "$root/start.sh" --smoke-test
    count=0
    while [ "$count" -lt 22 ]; do
        state=$(head -n 1 "$fixture/attempts")
        if [ -n "$state" ] && [ -d "$state/lock.unused" ] &&
           [ ! -e "$guard" ] && runtime_unlocked; then break; fi
        sleep 1
        count=$((count + 1))
    done
    test "$count" -lt 22
    test "$(wc -l < "$fixture/attempts")" -eq 2
    grep -q 'watchdog startup exited attempt=2 status=75' "$state/session.log"
    grep -q 'watchdog failed to start; framework untouched' "$state/session.log"
    test ! -e "$state/usb.active" && test ! -e "$state/app.launch"
    test "$(lipc-get-prop com.lab126.powerd preventScreenSaver)" = "$before"
    initctl status volumd | grep -q 'start/running'
    initctl status lab126_gui | grep -q 'start/running'
    [ "$runtime" = "$root" ] || assert_storage_clean
    echo WATCHDOG_START_FAILURE_LEFT_STOCK_RUNNING
)

for owner in app runner; do
    sh "$root/start.sh" --smoke-test
    await_session yes
    assert_worker_helpers
    if sh "$root/start.sh" --smoke-test; then exit 1; fi
    echo CONCURRENT_LAUNCH_REJECTED
    if KL_DOCUMENT_LAUNCH=1 sh "$root/start.sh" --smoke-test; then exit 1; fi
    echo CONCURRENT_DOCUMENT_LAUNCH_REJECTED
    "$runtime/bin/$target/framework-session" owner-kill "$state/$owner.owner"
    await_recovery
    if [ "$owner" = app ]; then
        test "$(cat "$state/app.exit")" = 137
    else
        grep -Eq 'runner_check=(gone|dead) attempt=1 ' "$state/session.log"
        grep -q 'watchdog restore reason=runner-owner-unavailable status=1' "$state/session.log"
    fi
    printf 'KILL_%s_RESTORED\n' "$owner"
done

if [ "$runtime" != "$root" ]; then
    /bin/sh "$root/start.sh" --recover
    test ! -e "$guard" && assert_storage_clean
    echo USB_RECOVERY_MENU_RESTORED
fi
