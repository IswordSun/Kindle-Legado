"""Check relocation and migration of legacy reading annotations."""

import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory


def main():
    root = Path(__file__).resolve().parents[1]
    core = root / "native/core"
    linker = "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections"
    with TemporaryDirectory(prefix="kindle-legado-annotation-") as directory:
        build = Path(directory)
        output = build / "annotation-replay"
        subprocess.run([
            os.environ.get("CC", "cc"), "-O2", "-ffunction-sections", "-fdata-sections", linker,
            "-I", root / "native", "-I", core, "-I", core / "ui",
            "-I", core / "vendor/liblinebreak",
            root / "tests/fixtures/annotation-anchors.c", root / "native/annotations.c",
            root / "native/book.c", root / "native/text_projection.c",
            core / "reader/layout.c", core / "protocol/json_util.c",
            "-o", output,
        ], check=True)
        subprocess.run([output, build / "position"], check=True)


if __name__ == "__main__":
    main()
