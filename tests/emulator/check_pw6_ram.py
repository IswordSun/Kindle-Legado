"""Read back ordinary RAM in a paused, monochrome PW6 QEMU instance."""

import argparse
from pathlib import Path
import subprocess
import tempfile
from threading import Timer


def check(binary, firmware, disk):
    # No guest instructions, user disk, network or running emulator required.
    machine = (
        "mt8113-bellatrix4,board=sangria,boot-stage=u-boot,"
        f"bl2={firmware}/bl2.img,tee={firmware}/tee.img,"
        f"quickboot={firmware}/quickboot.img,device-profile=production"
    )
    args = [
        binary,
        "-S",
        "-display",
        "none",
        "-nodefaults",
        "-serial",
        "null",
        "-monitor",
        "none",
        "-qtest",
        "stdio",
        "-qtest-log",
        "/dev/null",
        "-machine",
        machine,
        "-m",
        "2G",
        "-bios",
        firmware / "u-boot.bin",
        "-drive",
        f"if=sd,index=0,format=raw,snapshot=on,file={disk}",
    ]
    page = bytes(i % 251 + 1 for i in range(4096))
    start = 0x40000000
    offset = 0xD0
    with subprocess.Popen(
        args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True
    ) as proc:
        timeout = Timer(20, proc.kill)
        timeout.start()

        def request(command):
            print(command, file=proc.stdin, flush=True)
            reply = proc.stdout.readline().split()
            if not reply or reply[0] != "OK":
                raise RuntimeError(
                    f"QEMU qtest failed for {command.split()[0]} {reply}"
                )
            return reply[-1]

        def read_page():
            return bytes.fromhex(request(f"read {start:#x} 4096")[2:])

        try:
            request(f"write {start:#x} 4096 0x{page.hex()}")
            if read_page() != page:
                raise RuntimeError("Initial 4 KiB RAM write did not round-trip")
            word = page[offset : offset + 4]
            request(f"write {start + offset:#x} 4 0x{word.hex()}")
            actual = read_page()
            singles = bytes(
                int(request(f"readb {start + i:#x}"), 16)
                for i in range(offset, offset + 32)
            )
        finally:
            timeout.cancel()
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()

    changed = sum(a != b for a, b in zip(page, actual, strict=True))
    errors = sum(a != b for a, b in zip(page[offset : offset + 32], singles))
    print(
        f"4 KiB page changed bytes {changed}, byte read mismatches {errors}, "
        f"word at 0xE0 {actual[0xE0:0xE4].hex()}"
    )
    return bool(changed or errors)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("qemu", type=Path, help="Bellatrix4 qemu-system-aarch64")
    parser.add_argument("firmware", type=Path, help="PW6 firmware directory")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        disk = Path(tmp) / "blank.raw"
        with disk.open("wb") as image:
            image.truncate(8 * 1024**3)
        raise SystemExit(check(args.qemu.resolve(), args.firmware.resolve(), disk))
