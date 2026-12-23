#!/bin/sh
# Independent Kindle launcher. The bundled runner owns the recovery journal.
set -eu
umask 077
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH
ROOT=$(cd "$(dirname "$0")" && pwd)
PRIVATE=/var/local/kindle-legado
GUARD=/var/run/kindle-legado-session

fail() {
    printf 'Kindle-Legado: %s\n' "$1" >&2
    exit 1
}

koreader_active() {
    pidof reader.lua >/dev/null 2>&1 && return 0
    # KOReader runs its USB wrapper first and then relocates it to /var/tmp.
    [ -f /mnt/us/koreader/koreader.sh ] || [ -f /var/tmp/koreader.sh ] || return 1
    for pid in $(pidof sh); do
        if tr '\000' '\n' 2>/dev/null <"/proc/$pid/cmdline" | awk '
            NR == 1 { shell = ($0 == "/bin/sh" || $0 == "sh") }
            NR == 2 {
                wrapper = shell && ($0 == "/mnt/us/koreader/koreader.sh" || $0 == "/var/tmp/koreader.sh")
                exit
            }
            END { exit !wrapper }
        '; then
            return 0
        fi
    done
    return 1
}

case "${1:-}" in
    '') limit=0 ;;
    --smoke-test) limit=45 ;;
    --recover) ;;
    --check-koreader)
        [ "$#" -eq 1 ] || fail 'too many arguments'
        if koreader_active; then fail 'another reading application is active'; fi
        exit 0
        ;;
    *) fail 'usage: start.sh [--smoke-test|--recover]' ;;
esac
[ "$#" -le 1 ] || fail 'too many arguments'
[ "$(id -u)" = 0 ] || fail 'KUAL root execution is required'
[ ! -L "$PRIVATE" ] && mkdir -p "$PRIVATE" && [ "$(stat -c %u "$PRIVATE")" = 0 ] && chmod 700 "$PRIVATE" ||
    fail 'cannot prepare private state'

type setsid >/dev/null 2>&1 && type flock >/dev/null 2>&1 ||
    fail 'missing session tools'

[ ! -L "$PRIVATE/runtime.lock" ] || fail 'invalid runtime lock'
# Reserve the session before waiting for Scriptlets. The callback inherits the
# same descriptor, which the runner and its watchdog keep until restoration.
if [ "${KL_DOCUMENT_LAUNCH:-}" = resume ]; then
    [ "$PRIVATE/runtime.lock" -ef "/proc/$$/fd/9" ] || fail 'missing inherited runtime lock'
else
    exec 9>"$PRIVATE/runtime.lock"
fi
flock -n 9 || fail 'another Kindle-Legado session is active'

if [ "${KL_DOCUMENT_LAUNCH:-}" = 1 ]; then
    # Scriptlets stops its host and refreshes stock after the document exits.
    setsid sh -c '
        trap "" HUP
        remaining=5
        while pidof sh_integration_launcher >/dev/null 2>&1; do
            if [ "$remaining" = 0 ]; then
                echo "Kindle-Legado: document launcher is still active"
                exit 1
            fi
            sleep 1
            remaining=$((remaining - 1))
        done
        echo "Kindle-Legado: document launcher released the screen"
        export KL_DOCUMENT_LAUNCH=resume
        exec /bin/sh "$@"
    ' sh "$ROOT/start.sh" "$@" >> "$PRIVATE/launch.log" 2>&1 </dev/null &
    exit 0
fi
unset KL_DOCUMENT_LAUNCH

target=kindlepw2
if [ -e /lib/ld-linux-armhf.so.3 ]; then target=kindlehf; fi
executables='kindle-legado device-info framework-session fb-session fsr-session screen-refresh'
scripts='kindle-session.sh portable-session.sh power-ready.lua usb-state.sh open-reader.sh wifi-upload-firewall.sh'
power_scripts='power-session.sh power-guard.sh portable-power-session.sh platform.sh'
RUNTIME="$ROOT"
KL_USB_STORAGE=0
case "$ROOT" in /mnt/us/*) RUNTIME=/var/run/kindle-legado-runtime; KL_USB_STORAGE=1 ;; esac
bin="$RUNTIME/bin/$target"
export ROOT RUNTIME KL_USB_STORAGE

if [ "$RUNTIME" != "$ROOT" ]; then
    [ ! -L "$RUNTIME" ] || fail 'invalid runtime path'
    if [ -e "$RUNTIME" ]; then
        [ -d "$RUNTIME" ] && [ "$(stat -c %u "$RUNTIME")" = 0 ] || fail 'invalid runtime owner'
    fi
fi

# A detached session can recover only its own journal.
export KL_CORE_GUARD_DIR="$GUARD"
export KL_CORE_RUN_ROOT="$PRIVATE/runs"
export KL_CORE_PRIVATE_DIR="$PRIVATE"
export KL_CORE_WARM_SNAPSHOT_ROOT="$PRIVATE/stock-frames"
export KL_STAGED_PAGE_DECODER="$PRIVATE/runtime-kindle-pages"
export KL_STAGED_BINARIES="$PRIVATE/runtime-bin"
export KL_RUNTIME_OVERFLOW=/dev/shm/kindle-legado-runtime-bin
if [ -L "$GUARD/pending" ]; then fail 'invalid shared recovery pointer'; fi
if [ -f "$GUARD/pending" ]; then
    pending=$(cat "$GUARD/pending") || fail 'cannot inspect pending recovery'
    case "$pending" in
        "$KL_CORE_RUN_ROOT"/*) ;;
        *) fail 'another reading application owns the recovery journal' ;;
    esac
fi
if [ -e /var/run/weread-session/pending ]; then
    fail 'another reading session requires recovery'
fi
# Avoid simultaneous display and input ownership on devices with another reader.
if koreader_active || pidof weread_ui > /dev/null 2>&1 ||
    [ -e /mnt/us/weread/runs/active ] || [ -e /mnt/us/wrdev/runs/active ]; then
    fail 'another reading application is active'
fi

stage_binary() {
    source="$ROOT/bin/$target/$1"
    staged="$temporary/bin/$target/$1"
    alternate=$2
    bytes=$(stat -Lc %s "$source") || return 1
    free_kib=$(df -Pk "$temporary" 2>/dev/null | awk 'NR == 2 { print $4 }')
    # Leave 1 MiB for the recovery journal and other users of /var.
    if { [ -z "$free_kib" ] || [ "$free_kib" -ge "$(( (bytes + 4095) / 4096 * 4 + 1024 ))" ]; } &&
        cp "$source" "$staged" 2>/dev/null; then
        chmod 700 "$staged"
        return $?
    fi
    rm -f "$staged" && mkdir -p "${alternate%/*}" &&
        cp "$source" "$alternate" && chmod 700 "$alternate" && ln -s "$alternate" "$staged"
}

stage_runtime() {
    [ "$RUNTIME" != "$ROOT" ] || return 0
    # The runtime lock also serializes cleanup of any unpublished copy.
    temporary="${RUNTIME}.stage"
    rm -rf "$RUNTIME" "$temporary" "$KL_STAGED_BINARIES" "$KL_RUNTIME_OVERFLOW" &&
        rm -f "$KL_STAGED_PAGE_DECODER" || return 1
    if (
        set -e
        staged_dir="$temporary/bin/$target"
        mkdir -p "$staged_dir" || exit 1
        set --
        for name in $scripts $power_scripts; do set -- "$@" "$ROOT/bin/$name"; done
        cp "$@" "$temporary/bin/" && chmod 700 "$temporary/bin/"* || exit 1
        cp "$ROOT/preflight.sh" "$ROOT/start.sh" "$temporary/" || exit 1
        # Most devices can fit the complete native runtime in /var. Copy it
        # in one pass, while keeping the reserved space for recovery records.
        binaries=$executables
        for name in kindle-worker kindle-mobi kindle-pages; do
            if [ -f "$ROOT/bin/$target/$name" ]; then binaries="$binaries $name"; fi
        done
        set --
        for name in $binaries; do set -- "$@" "$ROOT/bin/$target/$name"; done
        target_kib=$(stat -Lc %s "$@" | awk -v count="$#" '
            { kib += int(($1 + 4095) / 4096) * 4 }
            END { if (NR == count) print kib }')
        free_kib=$(df -Pk "$temporary" 2>/dev/null | awk 'NR == 2 { print $4 }')
        if [ -n "$target_kib" ] && [ -n "$free_kib" ] &&
            [ "$free_kib" -ge "$((target_kib + 1024))" ] &&
            cp "$@" "$staged_dir/" 2>/dev/null && chmod 700 "$staged_dir/"*; then
            mv "$temporary" "$RUNTIME"
            exit $?
        fi
        rm -f "$staged_dir/"* || exit 1
        staged_binaries=$KL_STAGED_BINARIES
        staged_decoder=$KL_STAGED_PAGE_DECODER
        # /var and /var/local can both be too small for the full install.
        # Check that shared memory can execute files before using it as overflow.
        if mkdir -m 700 "$KL_RUNTIME_OVERFLOW" 2>/dev/null; then
            probe="$KL_RUNTIME_OVERFLOW/probe"
            overflow_kib=$(df -Pk "$KL_RUNTIME_OVERFLOW" | awk 'NR == 2 { print $4 }')
            if [ -n "$target_kib" ] && [ "${overflow_kib:-0}" -gt "$target_kib" ] &&
                printf '#!/bin/sh\nexit 0\n' > "$probe" &&
                chmod 700 "$probe" && "$probe" >/dev/null 2>&1; then
                staged_binaries=$KL_RUNTIME_OVERFLOW
                staged_decoder="$KL_RUNTIME_OVERFLOW/kindle-pages"
            fi
            rm -f "$probe" || exit 1
        fi
        if [ -f "$ROOT/bin/$target/kindle-worker" ]; then
            stage_binary kindle-worker "$staged_binaries/kindle-worker" || exit 1
        fi
        for name in $executables; do
            stage_binary "$name" "$staged_binaries/$name" || exit 1
        done
        if [ -f "$ROOT/bin/$target/kindle-mobi" ]; then
            stage_binary kindle-mobi "$staged_binaries/kindle-mobi" || exit 1
        fi
        if [ -f "$ROOT/bin/$target/kindle-pages" ]; then
            stage_binary kindle-pages "$staged_decoder" || exit 1
        fi
        if [ -L "$temporary/bin/$target/kindle-worker" ]; then
            # Worker helpers are resolved next to the real executable.
            for name in kindle-mobi kindle-pages; do
                [ -x "$temporary/bin/$target/$name" ] && [ ! -e "$staged_binaries/$name" ] || continue
                ln -s "$bin/$name" "$staged_binaries/$name" || exit 1
            done
        fi
        mv "$temporary" "$RUNTIME"
    ); then
        return 0
    fi
    rm -rf "$temporary" "$KL_STAGED_BINARIES" "$KL_RUNTIME_OVERFLOW"
    rm -f "$KL_STAGED_PAGE_DECODER"
    return 1
}

prepare_data() (
    data="$ROOT/data"
    entries='source-state progress position.json book-position.json'
    [ ! -L "$data" ] || exit 1
    # Recover an interrupted local restore before normal first-run migration.
    fallback="$ROOT/backups/before-restore"
    pending_restore="$ROOT/backups/.restore-pending"
    if [ ! -L "$ROOT/backups" ] && [ -f "$pending_restore" ] && [ ! -L "$pending_restore" ]; then
        if [ ! -e "$data" ]; then
            [ ! -L "$fallback" ] && [ -d "$fallback/source-state" ] && mv "$fallback" "$data" || exit 1
        fi
        rm -f "$pending_restore" || exit 1
    fi
    if [ ! -d "$data" ]; then
        [ ! -e "$data" ] || exit 1
        staging=$(mktemp -d "$ROOT/.data-migrate.XXXXXX") || exit 1
        trap 'rm -rf "$staging"' EXIT
        for entry in $entries; do
            source="$PRIVATE/$entry"
            if [ ! -e "$source" ] && [ ! -L "$source" ]; then continue; fi
            special=$(find "$source" ! -type d ! -type f) || exit 1
            [ -z "$special" ] || exit 1
            cp -R "$source" "$staging/$entry" && diff -qr "$source" "$staging/$entry" >/dev/null || exit 1
            touch "$staging/.legacy-imported" || exit 1
        done
        [ ! -e "$data" ] && mv "$staging" "$data" || exit 1
    fi

    # Only retire old files after publishing a verified copy. On retry, an
    # existing USB copy with different contents has priority and is left intact.
    marker="$data/.legacy-imported"
    [ -f "$marker" ] && [ ! -L "$marker" ] || exit 0
    sync || exit 1
    remaining=0
    for entry in $entries; do
        source="$PRIVATE/$entry"
        retired="$PRIVATE/.migrated-$entry"
        rm -rf "$retired" || exit 1
        if [ ! -e "$source" ] && [ ! -L "$source" ]; then continue; fi
        special=$(find "$source" "$data/$entry" ! -type d ! -type f 2>/dev/null) || special=missing
        if [ -z "$special" ] && diff -qr "$source" "$data/$entry" >/dev/null; then
            mv "$source" "$retired" && rm -rf "$retired" || exit 1
        else
            remaining=1
        fi
    done
    if [ "$remaining" = 0 ]; then rm -f "$marker" || exit 1; fi
)

discard_interrupted_writes() (
    # The runtime lock is held and any previous session has been recovered.
    cd "$ROOT/data" || exit 1
    export LC_ALL=C
    hex='[0-9a-f]'
    hex4=$hex$hex$hex$hex
    hex8=$hex4$hex4
    hash=$hex8$hex8$hex8$hex8
    uuid=$hex8-$hex4-$hex4-$hex4-$hex8$hex4
    cache_temp="$hash.$uuid.tmp"
    letter='[0-9A-Za-z]'
    bookmark_temp="tmp.$letter$letter$letter$letter$letter$letter"
    find . -maxdepth 1 \( -name "position.json.$bookmark_temp" -o -name "book-position.json.$bookmark_temp" \
        -o -name "reader-style.conf.$bookmark_temp" -o -name "paragraph-comments.$bookmark_temp" \) \
        -type f -exec rm -f {} \; || exit 1
    if [ -d books ] && [ ! -L books ]; then
        rm -rf books/.importing books/.wifi-upload || exit 1
    fi
    if [ -d progress ] && [ ! -L progress ]; then
        find progress -maxdepth 1 \( -name "$hash.json.$bookmark_temp" -o -name "$hash.$hash.json.$bookmark_temp" \
            -o -name "$hash.json.download.$bookmark_temp" -o -name "$hash.$hash.json.download.$bookmark_temp" \
            -o -name "$hash.switch.tmp" -o -name "$hash.$hash.switch.tmp" \) \
            -type f -exec rm -f {} \; || exit 1
    fi
    [ -d source-state ] && [ ! -L source-state ] || exit 0
    if [ -f source-state/kindle-shelf.new ] && [ ! -L source-state/kindle-shelf.new ]; then
        rm -f source-state/kindle-shelf.new || exit 1
    fi
    if [ -f source-state/kindle-shelf-removed.new ] && [ ! -L source-state/kindle-shelf-removed.new ]; then
        rm -f source-state/kindle-shelf-removed.new || exit 1
    fi
    cd source-state || exit 1
    find . -maxdepth 1 -name "shelf-columns.$bookmark_temp" -type f -exec rm -f {} \; || exit 1
    [ -d reader ] && [ ! -L reader ] || exit 0
    if [ -d reader/sources ] && [ ! -L reader/sources ] &&
       [ -d reader/sources/legado-json ] && [ ! -L reader/sources/legado-json ]; then
        find reader/sources/legado-json -xdev -maxdepth 1 -name "*-$hex8$hex4.legado.$uuid.tmp" \
            -type f -exec rm -f {} \; || exit 1
    fi
    if [ -d reader/cache ] && [ ! -L reader/cache ] && [ -d reader/cache/chapters ] && [ ! -L reader/cache/chapters ]; then
        find reader/cache/chapters -xdev -mindepth 3 -maxdepth 3 -name "$cache_temp" \
            -type f -exec rm -f {} \; || exit 1
    fi
    if [ -d reader/cache ] && [ ! -L reader/cache ] && [ -d reader/cache/covers ] && [ ! -L reader/cache/covers ]; then
        find reader/cache/covers -xdev -maxdepth 1 -name "$hash.$uuid.part" -type f -exec rm -f {} \; || exit 1
    fi
    if [ -d reader/data ] && [ ! -L reader/data ]; then
        find reader/data -xdev -mindepth 3 -maxdepth 3 -path "reader/data/*/chapters/$cache_temp" \
            -type f -exec rm -f {} \;
    fi
)

recovering=0
if [ -f "$GUARD/pending" ] || [ -d "$PRIVATE/runs/active" ]; then recovering=1; fi

# Application update transaction. The launcher owns FD 9 and the stock UI is
# still active. Never swap a running session's recovery tools.
apply_upgrade() (
    cd "$update/ready" || exit 1
    [ ! -L "$update/ready" ] && [ -s "$PRIVATE/update.ready" ] || exit 1
    # Reject added files as well as modified ones, including USB-side links.
    [ -z "$(find . ! -type d ! -type f -print)" ] || exit 1
    count=$(find . -type f | wc -l)
    [ "$((count + 1))" -eq "$(wc -l < "$PRIVATE/update.ready")" ] || exit 1
    sha256sum -c "$PRIVATE/update.ready" >/dev/null || exit 1
    /bin/sh -n start.sh && /bin/sh -n preflight.sh || exit 1
    mkdir "$previous" && cp "$ROOT/start.sh" "$previous/start.sh" || exit 1
    mv "$PRIVATE/update.ready" "$PRIVATE/update.applying" && sync || exit 1
    for part in bin assets licenses preflight.sh VERSION; do
        mv "$ROOT/$part" "$previous/$part" && mv "$part" "$ROOT/$part" || exit 1
    done
    # The entry point must always exist, even between two system calls.
    mv -f start.sh "$ROOT/start.sh" && sync &&
        mv "$PRIVATE/update.applying" "$PRIVATE/update.testing" && sync
)

restore_upgrade() (
    [ -d "$previous" ] && [ ! -L "$previous" ] || exit 1
    for part in bin assets licenses preflight.sh VERSION; do
        if [ -e "$previous/$part" ]; then
            rm -rf "$ROOT/$part" && mv "$previous/$part" "$ROOT/$part" || exit 1
        fi
    done
    if [ -f "$previous/start.sh" ]; then
        mv -f "$previous/start.sh" "$ROOT/start.sh" || exit 1
    fi
    sync && rm -f "$PRIVATE/update.testing" "$PRIVATE/update.applying" &&
        rm -rf "$previous" "$update/ready" && sync
)

update="$ROOT/.app-update"
previous="$update/previous"
if [ -z "${1:-}" ] && [ "$recovering" = 0 ] && [ ! -L "$update" ] && [ -d "$update" ]; then
    if [ "${KL_UPDATE_TRIAL:-}" = 1 ]; then
        : # Re-entered through the new start.sh, with the same session lock.
    elif [ -e "$PRIVATE/update.testing" ] || [ -e "$PRIVATE/update.applying" ]; then
        restore_upgrade || fail 'cannot restore previous application'
        export KL_UPDATE_FAILED=1
        echo 'Kindle-Legado: previous version restored' >> "$PRIVATE/launch.log"
        export KL_DOCUMENT_LAUNCH=resume
        exec /bin/sh "$ROOT/start.sh"
    else
        # A successful first frame retires the previous installation.
        rm -rf "$previous" && rm -f "$PRIVATE/update.passed"
        if [ -f "$PRIVATE/update.ready" ]; then
            if [ "$(sh "$ROOT/bin/usb-state.sh" --storage-safe)" = 0 ]; then
                if apply_upgrade >> "$PRIVATE/launch.log" 2>&1; then
                    export KL_DOCUMENT_LAUNCH=resume KL_UPDATE_TRIAL=1
                    exec /bin/sh "$ROOT/start.sh"
                fi
                if [ -e "$PRIVATE/update.applying" ] || [ -e "$PRIVATE/update.testing" ]; then
                    restore_upgrade || fail 'incomplete application update'
                fi
                export KL_UPDATE_FAILED=1
                echo 'Kindle-Legado: update rejected' >> "$PRIVATE/launch.log"
                rm -f "$PRIVATE/update.ready"
                rm -rf "$update/ready" "$previous"
            fi
        else
            rm -rf "$update/ready"
            rmdir "$update" 2>/dev/null || :
        fi
    fi
fi
# End application update transaction.

if [ "$recovering" = 0 ] || [ ! -x "$bin/framework-session" ]; then
    # USB user storage can be mounted noexec. Stage only the selected ABI and
    # its helpers on executable storage. Fonts and inbox files stay on USB.
    stage_runtime || fail 'cannot prepare native runtime'
fi
runtime_cleanup='
    [ ! -d "$KL_CORE_RUN_ROOT/active" ] || exit 0
    pending="$KL_CORE_GUARD_DIR/pending"
    if [ -e "$pending" ] || [ -L "$pending" ]; then
        [ -f "$pending" ] && [ ! -L "$pending" ] || exit 0
        if owner=$(cat "$pending" 2>/dev/null); then
            case "$owner" in
                "$KL_CORE_RUN_ROOT"/*) exit 0 ;;
                /*) ;; # A different reader does not use our runtime.
                *) exit 0 ;;
            esac
        elif [ -e "$pending" ] || [ -L "$pending" ]; then
            exit 0
        fi
    fi
    if [ -r "$RUNTIME/bin/wifi-upload-firewall.sh" ]; then
        sh "$RUNTIME/bin/wifi-upload-firewall.sh" close || true
    fi
    if [ "$RUNTIME" != "$ROOT" ]; then
        rm -rf "$RUNTIME" "${RUNTIME}.stage" "$KL_STAGED_BINARIES" "$KL_RUNTIME_OVERFLOW"
        rm -f "$KL_STAGED_PAGE_DECODER"
    fi
'
trap 'sh -c "$runtime_cleanup"' EXIT

for executable in $executables; do
    [ -x "$bin/$executable" ] || fail "missing $target/$executable"
done
for file in $scripts; do
    [ -r "$RUNTIME/bin/$file" ] || fail "missing $file"
done

export KL_CORE_FRAMEWORK_TOOL="$bin/framework-session"
export KL_CORE_FB_TOOL="$bin/fb-session"
export KL_CORE_SCREEN_REFRESH="$bin/screen-refresh"
export KL_CORE_PORTABLE_TOOL="$RUNTIME/bin/portable-session.sh"
export KL_CORE_POWER_PUBLISHER="$RUNTIME/bin/power-ready.lua"
export KL_CORE_POWER_TOOL="$RUNTIME/bin/power-session.sh"
export KL_CORE_PORTABLE_POWER_TOOL="$RUNTIME/bin/portable-power-session.sh"
export KL_CORE_POWER_ROUTE_ROOT="$PRIVATE/power-routes"
export KL_CORE_USB_STATE_TOOL="$RUNTIME/bin/usb-state.sh"
export KL_KOREADER_CHECK="$RUNTIME/start.sh"
if profile=$("$bin/device-info" --launch-profile); then
    IFS=' ' read -r KL_CORE_DEVICE_MODEL KL_CORE_EINK_DRIVER KL_CORE_REVERSE_PAGE_KEYS fsr KL_CORE_HAS_FRONTLIGHT <<EOF
$profile
EOF
elif [ "$recovering" = 1 ]; then
    # A pending journal may still use the previous installation's staged binary.
    KL_CORE_DEVICE_MODEL=$("$bin/device-info" --model) || fail 'unknown Kindle'
    KL_CORE_EINK_DRIVER=$("$bin/device-info" --driver) || fail 'unknown display'
    KL_CORE_REVERSE_PAGE_KEYS=$("$bin/device-info" --reverse) || fail 'unknown page keys'
    KL_CORE_HAS_FRONTLIGHT=$("$bin/device-info" --frontlight)
    fsr=$("$bin/device-info" --fsr)
else
    fail 'cannot read Kindle hardware profile'
fi
export KL_CORE_DEVICE_MODEL KL_CORE_EINK_DRIVER KL_CORE_REVERSE_PAGE_KEYS KL_CORE_HAS_FRONTLIGHT
export KL_COVER_STATE=''
if [ "$KL_CORE_DEVICE_MODEL" = Voyage ]; then
    cover=/sys/devices/system/wario_hall/wario_hall0/hall_detect
    if [ -r "$cover" ]; then KL_COVER_STATE="$cover"; fi
fi
export KL_CORE_FSR_TOOL=''
if [ "$fsr" = 1 ]; then export KL_CORE_FSR_TOOL="$bin/fsr-session"; fi
export KL_CORE_PORTABLE_LUA=''
if [ -x /usr/bin/lua ]; then export KL_CORE_PORTABLE_LUA=/usr/bin/lua; fi
export KL_CORE_FRAMEWORK_MODE=portable KL_CORE_PORTABLE_WARM=1 KL_CORE_RESET_PILLOW=0
export KL_CORE_NATIVE_SLEEP=0 KL_CORE_POWER_ROUTE=0 KL_CORE_USB_GUARD=1
unset KL_CORE_LAUNCH_TOKEN

if [ "${1:-}" = --recover ]; then
    sh "$RUNTIME/bin/kindle-session.sh" --recover
    exit
fi
if [ "$recovering" = 1 ]; then
    sh "$RUNTIME/bin/kindle-session.sh" --recover || fail 'previous session has not recovered'
    if [ -d "$update" ] && [ ! -f "$GUARD/pending" ] && [ ! -d "$PRIVATE/runs/active" ]; then
        export KL_DOCUMENT_LAUNCH=resume
        exec /bin/sh "$ROOT/start.sh" "$@"
    fi
    stage_runtime || fail 'cannot prepare the current native runtime'
fi
sh "$RUNTIME/preflight.sh" >> "$PRIVATE/launch.log" 2>&1 || fail 'launch preflight failed'
if [ -e /var/local/system/userpasswdenabled ] || [ -L /var/local/system/userpasswdenabled ]; then
    : # Stock handles authentication after taking the display back.
elif [ "$KL_CORE_DEVICE_MODEL" = Voyage ]; then
    if ( . "$RUNTIME/bin/power-guard.sh"; check_firmware ) &&
        initctl status framework | grep -q '^framework start/running'; then
        KL_CORE_FRAMEWORK_MODE=pause
        KL_CORE_NATIVE_SLEEP=1 KL_CORE_POWER_ROUTE=1
    fi
elif sh "$KL_CORE_PORTABLE_POWER_TOOL" --check >> "$PRIVATE/launch.log" 2>&1; then
    KL_CORE_NATIVE_SLEEP=1 KL_CORE_POWER_ROUTE=1
fi
# Whitney reports its power button outside evdev, so the reader needs powerd.
if [ "$KL_CORE_DEVICE_MODEL" = Touch2011 ] && [ "$KL_CORE_NATIVE_SLEEP" != 1 ]; then
    fail 'Kindle Touch requires a verified native power route'
fi
if [ "$KL_CORE_NATIVE_SLEEP" = 1 ]; then KL_COVER_STATE=''; fi
prepare_data >> "$PRIVATE/launch.log" 2>&1 || fail 'cannot prepare USB reading data'
discard_interrupted_writes >> "$PRIVATE/launch.log" 2>&1 || printf '%s\n' 'Kindle-Legado: interrupted writes could not be discarded' >&2

export KL_READER="$bin/kindle-legado"
export KL_FONT=/mnt/us/fonts/LXGWWenKai-Regular.ttf
export KL_MENU_FONT=/mnt/us/fonts/AlibabaPuHuiTi-3-55-Regular.ttf
export KL_EMOJI_FONT=/mnt/us/fonts/noto/NotoEmoji.ttf
export KL_STARTUP_ICON="$ROOT/assets/launch-icon.png"
export KL_READER_STYLE="$ROOT/data/reader-style.conf"
export KL_READER_SCRIPT="$ROOT/data/simplified"
export KL_DICTIONARY="$ROOT/assets/cedict.tsv"
export KL_PARAGRAPH_COMMENTS="$ROOT/data/paragraph-comments"
export KL_CHAPTER="$ROOT/inbox/chapter.txt"
export KL_POSITION="$ROOT/data/position.json"
export KL_BOOK="$ROOT/inbox/book.json"
export KL_WORKER="$bin/kindle-worker"
if [ "$RUNTIME" != "$ROOT" ]; then
    export KL_SOURCE_SESSION="$RUNTIME/source-cookies"
    export KL_SOURCE_CACHE="$PRIVATE/script-cache"
    export KL_SOURCE_MEMORY="$RUNTIME/script-cache"
else
    unset KL_SOURCE_SESSION KL_SOURCE_CACHE KL_SOURCE_MEMORY
fi
export KL_UPLOAD_FIREWALL="$RUNTIME/bin/wifi-upload-firewall.sh"
export KL_WORKER_STATE="$ROOT/data/source-state"
export KL_LOCAL_BOOKS="$ROOT/data/books"
export KL_INBOX="$ROOT/inbox"
export KL_PROGRESS="$ROOT/data/progress"
# The statically linked reader needs the same local offset as the stock clock.
offset=$(date +%z 2>/dev/null) || offset=
case "$offset" in
    +[0-9][0-9][0-9][0-9]) sign=- ;;
    -[0-9][0-9][0-9][0-9]) sign=+ ;;
    *) offset= ;;
esac
if [ -n "$offset" ]; then
    hours=${offset%??}; hours=${hours#?}; minutes=${offset#???}
    export TZ="UTC$sign$hours:$minutes"
fi
[ -f "$KL_FONT" ] && [ -s "$KL_FONT" ] && [ -r "$KL_FONT" ] ||
    fail 'missing reading font in /mnt/us/fonts'
if [ -e "$KL_BOOK" ]; then
    [ -s "$KL_BOOK" ] && [ -r "$KL_BOOK" ] && [ -x "$KL_WORKER" ] || fail 'book or source engine unavailable'
    KL_POSITION="$ROOT/data/book-position.json"
elif [ -e "$KL_CHAPTER" ]; then
    [ -s "$KL_CHAPTER" ] && [ -r "$KL_CHAPTER" ] || fail 'invalid inbox/chapter.txt'
else
    [ -x "$KL_WORKER" ] || fail 'source engine unavailable'
    mkdir -p "$KL_PROGRESS" "$KL_INBOX/books" || fail 'reading data directory unavailable'
    mkdir -p "$KL_INBOX/wallpapers" 2>/dev/null || :
    mkdir -p "$KL_INBOX/dictionaries" 2>/dev/null || :
    mkdir -p "$KL_INBOX/covers" 2>/dev/null || :
fi
[ -x "$RUNTIME/bin/open-reader.sh" ] || fail 'missing reader entry'
koreader_active && fail 'another reading application is active'
# The watchdog can outlive the runner and must release the staged runtime itself.
export KL_RUNTIME_CLEANUP="$runtime_cleanup"
trap - EXIT
# The recovery journal identifies the runner by its own session and process group.
setsid sh -c '
    trap "" HUP
    setsid sh "$RUNTIME/bin/kindle-session.sh" "$RUNTIME/bin/open-reader.sh" "$1"
    result=$?
    sh -c "$2"
    exit "$result"
' sh "$limit" "$runtime_cleanup" \
    >> "$PRIVATE/launch.log" 2>&1 </dev/null &
