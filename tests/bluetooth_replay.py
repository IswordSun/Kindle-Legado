"""Check the Bluetooth LIPC command, readback and cancellation on the host."""

import argparse
import ctypes
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from unittest.mock import patch


GET = """#!/bin/sh
test "$#" = 2 && test "$1" = com.lab126.btfd || exit 1
case "$2" in
  BTstate) cat "$KL_BT_TEST_DIR/state" ;;
  isAudibleAvailable) cat "$KL_BT_TEST_DIR/audible" ;;
  *) exit 1 ;;
esac
"""

SET = """#!/bin/sh
test "$#" = 4 && test "$1" = -s && test "$2" = com.lab126.btfd && test "$3" = BTenable || exit 1
printf '%s\\n' "$4" >> "$KL_BT_TEST_DIR/requests"
if test -e "$KL_BT_TEST_DIR/ignore"; then exit 0; fi
case "$4" in
  true|1:1) echo 1 > "$KL_BT_TEST_DIR/state" ;;
  false|0:1) echo 0 > "$KL_BT_TEST_DIR/state" ;;
  *) exit 1 ;;
esac
"""


def verify(device):
    with TemporaryDirectory(prefix="kl-bluetooth-") as tmp:
        root = Path(tmp)
        commands = {"get": GET, "set": SET}
        for name, script in commands.items():
            path = root / name
            path.write_text(script)
            path.chmod(0o700)
        library = root / "network.so"
        subprocess.run([
            os.environ.get("CC", "cc"), "-std=c11", "-shared", "-fPIC", "-pthread",
            f'-DKL_CORE_LIPC_GET="{root / "get"}"', f'-DKL_CORE_LIPC_SET="{root / "set"}"',
            "-DKL_BLUETOOTH_SETTLE_MS=300", str(device / "lipc.c"), str(device / "network.c"),
            "-o", str(library),
        ], check=True)
        native = ctypes.CDLL(str(library))
        callback = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p)
        transition = native.kl_core_bluetooth_transition
        transition.argtypes = [ctypes.POINTER(ctypes.c_int), ctypes.c_int, callback, ctypes.c_void_p]
        transition.restype = ctypes.c_int
        readback = ctypes.c_int()
        state = root / "state"
        audible = root / "audible"
        requests = root / "requests"
        ignore = root / "ignore"
        no_cancel = callback(lambda _: 0)

        def change(target, canceled=no_cancel):
            return transition(ctypes.byref(readback), target, canceled, None), readback.value

        with patch.dict(os.environ, KL_BT_TEST_DIR=str(root)):
            state.write_text("0\n")
            audible.write_text("1\n")
            assert change(1) == (0, 1)
            assert change(1) == (0, 1)
            assert change(0) == (0, 0)
            assert requests.read_text().splitlines() == ["true", "false"]

            ignore.touch()
            assert change(1) == (-1, 0)
            assert requests.read_text().splitlines() == ["true", "false", "true"]

            requests.write_text("")
            cancel_after_write = callback(lambda _: int(bool(requests.read_text())))
            assert change(1, cancel_after_write) == (-2, 0)
            assert requests.read_text().splitlines() == ["true"]

            state.write_text("2\n")
            assert change(1) == (-1, -1)
            assert requests.read_text().splitlines() == ["true"]

            ignore.unlink()
            state.write_text("0\n")
            audible.write_text("0\n")
            requests.write_text("")
            assert change(1) == (0, 1)
            assert change(0) == (0, 0)
            assert requests.read_text().splitlines() == ["1:1", "0:1"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("device", type=Path, help="platform sources under native/core/device")
    args = parser.parse_args()
    verify(args.device.resolve())
    print("Bluetooth LIPC command, confirmed state, timeout, cancellation and unavailable state passed")


if __name__ == "__main__":
    main()
