#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
printf '%s\n' '#!/bin/sh' 'echo "$MOCK_POWER"' > "$work/get"
chmod +x "$work/get"
"${CC:-cc}" -std=c11 -Inative/core/device "-DKL_CORE_LIPC_GET=\"$work/get\"" tests/sleep_power.c -o "$work/power"
# Model the device FD limit. Some hosts otherwise issue a million close()
# calls per probe before exec, which can consume the entire probe deadline.
(
    limit=$(ulimit -S -n)
    if [ "$limit" = unlimited ] || [ "$limit" -gt 1024 ]; then ulimit -S -n 1024; fi
    "$work/power"
)
"${CC:-cc}" -std=c11 native/core/input/framework_session.c -o "$work/fw"
"${CC:-cc}" -std=c11 -Inative/core/input tests/framework_session_handover.c -o "$work/handover"
for profile in cvm java; do
    mkdir "$work/$profile"
    (cd "$work/$profile" && ../handover "$profile")
done
cd "$work"
for key in kaf blanket in out; do
    printf 'none %s bind rw 0 0\n' "$key" >>mounts
    printf '%s' "$key" >"$key"
done
cp kaf blanket
cp kaf expected
cp in expected-in
cp out expected-out
echo token >token
cp token expected-token
check() {
    ./fw --verify-power-files mounts kaf blanket in out expected expected-in expected-out "$@"
}
check
check token expected-token
for key in kaf blanket in out token mounts; do
    mv "$key" original
    echo bad >"$key"
    if check token expected-token 2>log; then exit 1; fi
    grep -q 'power_route_verify_failed=' log
    mv original "$key"
done
echo "Watchdog route checks passed"
