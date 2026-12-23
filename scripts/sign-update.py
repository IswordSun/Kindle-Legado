#!/usr/bin/env python3
"""Create the signed mirror index from the exact public GitHub install asset."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile
import zipfile


def create(package, key, public):
    match = re.fullmatch(r"kindle-legado-((?:0|[1-9]\d{0,5})(?:\.(?:0|[1-9]\d{0,5})){2})-install\.zip",
                         package.name, re.ASCII)
    if not match or not 0 < package.stat().st_size <= 256 << 20:
        raise ValueError("expected a stable Kindle-Legado install ZIP")
    version = match[1]
    with zipfile.ZipFile(package) as archive:
        manifest = json.loads(archive.read("MANIFEST.json"))
        if (manifest["kind"], manifest["channel"], manifest["version"]) != ("install", "release", version):
            raise ValueError("release metadata mismatch")
        if archive.read("kindle-legado/VERSION") != f"{version}\n".encode():
            raise ValueError("VERSION mismatch")
        if archive.testzip() is not None:
            raise ValueError("invalid release ZIP")
    der = subprocess.check_output(["openssl", "pkey", "-in", key, "-pubout", "-outform", "DER"])
    if der != bytes.fromhex("302a300506032b6570032100" + public.read_text().strip()):
        raise ValueError("signing key does not match the application's public key")
    with package.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    size = package.stat().st_size
    with tempfile.TemporaryDirectory() as folder:
        payload = Path(folder) / "message"
        payload.write_bytes(f"Kindle-Legado/update/1\n{version}\n{size}\n{digest}\n".encode())
        signature = subprocess.check_output(["openssl", "pkeyutl", "-sign", "-rawin",
                                             "-inkey", key, "-in", payload])
    return dict(version=version, bytes=size, sha256=digest, signature=signature.hex())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path)
    parser.add_argument("--key", type=Path, default=Path.home()/".config/kindle-legado/update-ed25519.pem")
    args = parser.parse_args()
    result = create(args.package, args.key, Path(__file__).resolve().parents[1]/"engine/update-key.hex")
    output = args.package.with_name("kindle-legado-update.json")
    output.write_text(json.dumps(result, indent=2) + "\n")
    print(output)
