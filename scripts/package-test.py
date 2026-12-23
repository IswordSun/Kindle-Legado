#!/usr/bin/env python3
"""Package a completed, pinned Kindle-Legado build and verify its artifacts."""

import argparse
from hashlib import sha256
import io
import json
import os
from pathlib import Path, PurePosixPath
import re
import stat
import struct
import subprocess
import tarfile
from tempfile import TemporaryDirectory
import tomllib
from xml.etree import ElementTree
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo


ROOT = Path(__file__).resolve().parent.parent
TARGETS = {"kindlepw2": ("armv7-unknown-linux-musleabi", 0x200),
           "kindlehf": ("armv7-unknown-linux-musleabihf", 0x400)}
APP = "kindle-legado"
EXTENSION = f"extensions/{APP}"
STORE_CARD = "apps/tech.isword.legado"
DOCUMENT_LAUNCHERS = {
    "documents/开源阅读.sh": ("device/documents/start.sh", ""),
    "documents/开源阅读恢复.sh": ("device/documents/recover.sh", " --recover"),
}
LAUNCH_ASSETS = {
    f"{APP}/assets/launch-icon.png": ("device/assets/launch-icon.png", 0o644),
    f"{APP}/assets/document-cover-v2.png": ("device/assets/document-cover-v2.png", 0o644),
    f"{STORE_CARD}/icon.png": ("device/assets/launch-icon.png", 0o644),
    f"{STORE_CARD}/manifest.json": ("device/mesquito/manifest.json", 0o644),
    f"{STORE_CARD}/index.html": ("device/mesquito/index.html", 0o644),
    f"{STORE_CARD}/start-store.sh": ("device/mesquito/start-store.sh", 0o755),
}
MANIFEST = "MANIFEST.json"
PROGRAMS = ("device-info", "fb-session", "framework-session", "fsr-session", APP, "kindle-worker", "screen-refresh")
CRATES_IO = "registry+https://github.com/rust-lang/crates.io-index"
CRATE_DIRECTORY = "dependencies/crates"
CARGO_CONFIG_PATH = "rebuild/cargo-config.toml"
CARGO_LOCK_PATH = "rebuild/Cargo.lock"
CARGO_CONFIG = b'''[source.crates-io]
replace-with = "kindle-legado"

[source.kindle-legado]
local-registry = "dependencies/crates"

[net]
offline = true
'''
STYLE = "LXGWWenKai-Regular.ttf"
READING_FONT = f"{APP}/fonts/{STYLE}"
MENU_FONT = "fonts/AlibabaPuHuiTi-3-55-Regular.ttf"
MENU_FONT_SHA = "be33bc8d45ced30fa5c542f6f056565baf85003d4e079522110d76016f8a04e2"
MENU_NOTICE = "fonts/Alibaba-PuHuiTi-LEGAL.txt"
MENU_NOTICE_SOURCE = "release/Alibaba-PuHuiTi-LEGAL.txt"
MENU_NOTICE_SHA = "69b377c8afbcfcfa23e1f607eec71aeda0b6c5b2cfa9f26fe497e464fec05785"
MENU_FILES = {MENU_FONT: 0o644, MENU_NOTICE: 0o644}
EMOJI_FONT = f"{APP}/fonts/NotoEmoji.ttf"
EMOJI_NOTICE = f"{APP}/fonts/NotoEmoji-OFL.txt"
EMOJI_FILES = {EMOJI_FONT: 0o644, EMOJI_NOTICE: 0o644}
SHARED_FONT_PATHS = {
    READING_FONT: f"fonts/{STYLE}",
    f"{APP}/fonts/LXGW-WenKai-OFL.txt": "fonts/LXGW-WenKai-OFL.txt",
    EMOJI_FONT: "fonts/noto/NotoEmoji.ttf",
    EMOJI_NOTICE: "fonts/noto/NotoEmoji-OFL.txt",
}
EMOJI_SOURCE = "project/device/data"
EMOJI_SHA = "cd07743a4c93d8da929afdd28c1d368f11da478a1093146a13610081c2a58440"
NATIVE_DEPS = "dependencies/native"
UPLOAD_FIREWALL = f"{APP}/bin/wifi-upload-firewall.sh"
STB_NOTICE = "licenses/stb-image.txt"
ANDROID_CHINESE_NOTICE = f"{APP}/licenses/Quick-Chinese-Transfer-Apache-2.0.txt"
TOOLCHAIN_NOTICES = ("Rust-stdlib-COPYRIGHT.html", "Zig-MIT.txt", "musl-COPYRIGHT.txt")
TOOLCHAIN_RECORD = "tools.json"
TOOLCHAIN_SOURCE = "rebuild/toolchain"
RELEASE_NOTICES = {f"{APP}/licenses/{name}": 0o644 for name in TOOLCHAIN_NOTICES}
RELEASE_NOTICES[f"{APP}/{STB_NOTICE}"] = 0o644
FREETYPE = "freetype-2.14.3.tar.xz"
WENKAI_SHA = "39ad71264b588165b469e35e6afb162a378dacd1f95348160240ba9038ac3009"
FT_SHA = "36bc4f1cc413335368ee656c42afca65c5a3987e8768cc28cf11ba775e785a5f"
LICENSES = {
    "AGPL-3.0.txt": "licenses/AGPL-3.0.txt",
    "freetype-FTL.txt": "licenses/freetype-FTL.txt",
    "liblinebreak.txt": "licenses/liblinebreak.txt",
    "Unicode-3.0.txt": "licenses/Unicode-3.0.txt",
    "tex-hyphen.tex": "licenses/tex-hyphen.tex",
    "pinyin-data-MIT.txt": "ui/text-input/LICENSE-pinyin-data",
    "jieba-MIT.txt": "ui/text-input/LICENSE-jieba",
}
RUNTIME = {
    f"{APP}/start.sh": 0o755,
    f"{APP}/preflight.sh": 0o644,
    f"{APP}/bin/open-reader.sh": 0o755,
    f"{APP}/bin/portable-session.sh": 0o755,
    f"{APP}/bin/kindle-session.sh": 0o755,
    f"{APP}/bin/usb-state.sh": 0o755,
    f"{APP}/bin/power-ready.lua": 0o644,
    READING_FONT: 0o644,
    f"{APP}/fonts/LXGW-WenKai-OFL.txt": 0o644,
    f"{EXTENSION}/menu.json": 0o644,
    f"{EXTENSION}/config.xml": 0o644,
    **{f"{APP}/bin/{target}/{name}": 0o755 for target in TARGETS for name in PROGRAMS},
}
INSTALL_FILES = {
    **RUNTIME,
    **{f"{APP}/licenses/{name}": 0o644 for name in LICENSES},
    f"{APP}/licenses/Fanhua-Legado-MIT.txt": 0o644,
    f"{APP}/licenses/Rust-components.json": 0o644,
    f"{APP}/licenses/Rust-notices.txt": 0o644,
    f"{APP}/licenses/COMPONENTS.md": 0o644,
    f"{APP}/VERSION": 0o644,
    f"{APP}/inbox/": 0o755,
    "INSTALL.md": 0o644,
}
INSTALL_WITH_DOCUMENTS = {**INSTALL_FILES, **dict.fromkeys(DOCUMENT_LAUNCHERS, 0o755)}
INSTALL_WITH_STORE = {**INSTALL_WITH_DOCUMENTS, **{name: mode for name, (_, mode) in LAUNCH_ASSETS.items()}}
INSTALL_SCHEMAS = {
    1: INSTALL_FILES,
    2: INSTALL_WITH_DOCUMENTS,
    3: INSTALL_WITH_STORE,
    4: {**INSTALL_WITH_STORE, **EMOJI_FILES, **RELEASE_NOTICES, UPLOAD_FIREWALL: 0o755},
}
POWER_SCRIPTS = {f"{APP}/bin/{name}": 0o755 for name in (
    "power-session.sh", "power-guard.sh", "portable-power-session.sh", "platform.sh",
)}
INSTALL_SCHEMAS[5] = {**INSTALL_SCHEMAS[4], **POWER_SCRIPTS}
INSTALL_SCHEMAS[6] = {**INSTALL_SCHEMAS[5], "CHANGELOG.md": 0o644}
READER_TOOLS_ASSETS = {f"{APP}/assets/{name}": 0o644 for name in
                       ("cedict.tsv", "cedict-NOTICE.txt", "opencc-LICENSE.txt")}
INSTALL_SCHEMAS[7] = {**INSTALL_SCHEMAS[5], **READER_TOOLS_ASSETS}
INSTALL_SCHEMAS[8] = {**INSTALL_SCHEMAS[6], **READER_TOOLS_ASSETS}
MOBI_EXECUTABLES = {f"{APP}/bin/{target}/kindle-mobi": 0o755 for target in TARGETS}
MOBI_NOTICE = f"{APP}/licenses/libmobi-LGPL-3.0.txt"
MOBI_GPL = f"{APP}/licenses/GPL-3.0.txt"
MOBI_FILES = {**MOBI_EXECUTABLES, MOBI_NOTICE: 0o644, MOBI_GPL: 0o644}
PAGE_EXECUTABLES = {f"{APP}/bin/{target}/kindle-pages": 0o755 for target in TARGETS}
PAGE_LICENSES = {
    "MuPDF-AGPL-3.0.txt": "COPYING",
    "MuPDF-FreeType-FTL.txt": "thirdparty/freetype/docs/FTL.TXT",
    "MuPDF-IJG.txt": "thirdparty/libjpeg/README",
    "MuPDF-lcms2.txt": "thirdparty/lcms2/LICENSE",
    "MuPDF-JBIG2.txt": "thirdparty/jbig2dec/LICENSE",
    "MuPDF-OpenJPEG.txt": "thirdparty/openjpeg/LICENSE",
    "MuPDF-zlib.txt": "thirdparty/zlib/LICENSE",
    "MuPDF-URW-OFL.txt": "resources/fonts/urw/OFL.txt",
    "MuPDF-DroidSans.txt": "resources/fonts/droid/NOTICE",
}
PAGE_FILES = {**PAGE_EXECUTABLES, **{f"{APP}/licenses/{name}": 0o644 for name in PAGE_LICENSES}}
FIXED_EPUB_LICENSES = {
    "MuPDF-HarfBuzz.txt": "thirdparty/harfbuzz/COPYING",
    "MuPDF-Gumbo.txt": "thirdparty/gumbo-parser/COPYING",
    "MuPDF-UCDN.txt": "source/fitz/ucdn.c",
    "MuPDF-Hyphen-sources.txt": "resources/hyphen/README",
}
FIXED_EPUB_FILES = {f"{APP}/licenses/{name}": 0o644 for name in FIXED_EPUB_LICENSES}
LAUNCHER_FILES = {
    f"{APP}/start.sh": "device/start.sh",
    f"{APP}/bin/open-reader.sh": "device/open-reader.sh",
    f"{APP}/preflight.sh": "device/preflight.sh",
    f"{EXTENSION}/menu.json": "device/kual/menu.json",
    f"{EXTENSION}/config.xml": "device/kual/config.xml",
}


def digest(data):
    return sha256(data).hexdigest()


def with_shared_font_paths(files):
    return {SHARED_FONT_PATHS.get(name, name): mode for name, mode in files.items()}


def json_bytes(data):
    return (json.dumps(data, ensure_ascii=False, sort_keys=True, indent=2) + "\n").encode()


def checked_bytes(path, expected):
    data = path.read_bytes()
    if digest(data) != expected:
        raise ValueError(f"unexpected SHA-256 for {path.name}")
    return data


def check_elf(data, target, stripped=False):
    if len(data) < 52 or data[:7] != b"\x7fELF\x01\x01\x01":
        raise ValueError(f"{target} requires a 32-bit little-endian ELF")
    kind, machine = struct.unpack_from("<HH", data, 16)
    ph_offset, flags = struct.unpack_from("<I4xI", data, 28)
    entry_size, count = struct.unpack_from("<HH", data, 42)
    if (kind not in (2, 3) or machine != 40 or (flags & 0xff000600) != (0x05000000 | TARGETS[target][1])
            or entry_size < 32 or not count or ph_offset + count * entry_size > len(data)):
        raise ValueError(f"wrong ARM EABI for {target}")
    if any(struct.unpack_from("<I", data, ph_offset + index * entry_size)[0] == 3 for index in range(count)):
        raise ValueError(f"{target} executable requires a dynamic interpreter")
    if stripped:
        check_stripped_sections(data)


def check_stripped_sections(data):
    offset = struct.unpack_from("<I", data, 32)[0]
    size, count, names = struct.unpack_from("<HHH", data, 46)
    if not offset and not count:
        return
    if size < 40 or not count or names >= count or offset + size * count > len(data):
        raise ValueError("invalid ELF section table")
    first, length = struct.unpack_from("<II", data, offset + size * names + 16)
    if first + length > len(data):
        raise ValueError("invalid ELF section names")
    table = data[first:first + length]
    for index in range(count):
        name, kind = struct.unpack_from("<II", data, offset + index * size)
        if name >= len(table):
            raise ValueError("invalid ELF section name")
        if kind == 2 or table.startswith((b".debug", b".zdebug", b".gnu_debuglink"), name):
            raise ValueError("installation binary retains symbols or debug information")


def check_launch_assets(read):
    cover = f"/mnt/us/{APP}/assets/document-cover-v2.png"
    if f"# Icon: {cover}" not in read("documents/开源阅读.sh").decode("utf-8").splitlines():
        raise ValueError("invalid document cover path")
    store = json.loads(read(f"{STORE_CARD}/manifest.json"))
    store_uri = f"app://tech.hackerdude.shell_integration.launcher/mnt/us/{STORE_CARD}/start-store.sh"
    if (store.get("id") != PurePosixPath(STORE_CARD).name or
            store.get("icon") != "icon.png" or store.get("entrypoint") != "index.html" or
            store.get("launchUri") != store_uri):
        raise ValueError("invalid Mesquito card paths")
    if read(f"{APP}/assets/launch-icon.png") != read(f"{STORE_CARD}/icon.png"):
        raise ValueError("startup and Mesquito icons differ")


def write_archive(path, files, metadata):
    # The source archive includes test fixtures. Ship no importable book sources.
    for name, (data, _) in files.items():
        if not name.lower().endswith(".json"):
            continue
        value = json.loads(data)
        entries = value if isinstance(value, list) else [value]
        if any(isinstance(item, dict) and "bookSourceUrl" in item for item in entries):
            raise ValueError(f"refusing to package book sources: {name}")
    records = {name: {"bytes": len(data), "mode": f"{mode:04o}", "sha256": digest(data)}
               for name, (data, mode) in files.items()}
    content = {**files, MANIFEST: (json_bytes({**metadata, "files": records}), 0o644)}
    with ZipFile(path, "w", compresslevel=9, compression=ZIP_DEFLATED) as archive:
        for name, (data, mode) in sorted(content.items()):
            info = ZipInfo(name, (1980, 1, 1, 0, 0, 0))
            info.create_system = 3
            is_dir = name.endswith("/")
            info.external_attr = ((mode | (stat.S_IFDIR if is_dir else stat.S_IFREG)) << 16) | (16 if is_dir else 0)
            archive.writestr(info, data, compress_type=ZIP_DEFLATED, compresslevel=9)


def verify(path):
    checksum = path.with_suffix(path.suffix + ".sha256")
    archive_sha = digest(path.read_bytes())
    if checksum.exists() and checksum.read_text().strip() != f"{archive_sha}  {path.name}":
        raise ValueError("archive SHA-256 does not match its sidecar")
    with ZipFile(path) as archive:
        entries = archive.infolist()
        names = {entry.filename for entry in entries}
        if len(names) != len(entries) or MANIFEST not in names:
            raise ValueError("archive contains duplicate paths or lacks its manifest")
        manifest = json.loads(archive.read(MANIFEST))
        records = manifest["files"]
        if set(records) != names - {MANIFEST}:
            raise ValueError("archive paths differ from the manifest")
        kind = manifest["kind"]
        schema = manifest["schema"]
        if schema not in INSTALL_SCHEMAS or kind not in ("install", "source"):
            raise ValueError("unknown test-package format")
        install_files = INSTALL_SCHEMAS[schema]
        if "mobiVersion" in manifest:
            version = manifest["mobiVersion"]
            checksum = manifest.get("mobiArchiveSha256", "")
            if not re.fullmatch(r"\d+\.\d+(\.\d+)?", version) or not re.fullmatch(r"[0-9a-f]{64}", checksum):
                raise ValueError("invalid libmobi component record")
            install_files = {**install_files, **MOBI_FILES}
            if kind == "source" and digest(archive.read(f"dependencies/libmobi-{version}.tar.gz")) != checksum:
                raise ValueError("libmobi archive checksum differs from the manifest")
        if "pdfEngineVersion" in manifest:
            version = manifest["pdfEngineVersion"]
            checksum = manifest.get("pdfArchiveSha256", "")
            if not re.fullmatch(r"\d+\.\d+\.\d+", version) or not re.fullmatch(r"[0-9a-f]{64}", checksum):
                raise ValueError("invalid MuPDF component record")
            install_files = {**install_files, **PAGE_FILES}
            if manifest.get("fixedLayoutEpub") is True:
                install_files = {**install_files, **FIXED_EPUB_FILES}
            if kind == "source" and digest(archive.read(f"dependencies/mupdf-{version}-source.tar.gz")) != checksum:
                raise ValueError("MuPDF archive checksum differs from the manifest")
        if schema < 4 and manifest.get("emojiFontSha256"):
            install_files = {**install_files, **EMOJI_FILES}
        if manifest.get("androidChineseDictionary") is True:
            install_files = {**install_files, ANDROID_CHINESE_NOTICE: 0o644}
            if kind == "source":
                dictionaries = ("android-s2t.txt", "android-t2s.txt", "android-t2s-exclude.txt",
                                "quick-chinese-transfer-APACHE-2.0.txt")
                if any(not records.get(f"project/engine/data/{name}", {}).get("bytes") for name in dictionaries):
                    raise ValueError("source archive is missing an Android Chinese conversion resource")
        font_layout = manifest.get("fontLayout")
        if font_layout not in (None, "shared"):
            raise ValueError("unknown font layout")
        font_paths = SHARED_FONT_PATHS if font_layout == "shared" else {}
        if font_paths:
            install_files = with_shared_font_paths(install_files)
        if "menuFontSha256" in manifest:
            if not font_paths or manifest["menuFontSha256"] != MENU_FONT_SHA:
                raise ValueError("invalid shared menu font declaration")
            if kind == "install":
                install_files = {**install_files, **MENU_FILES}
                if records.get(MENU_FONT, {}).get("sha256") != MENU_FONT_SHA:
                    raise ValueError("menu font checksum mismatch")
            notice = MENU_NOTICE if kind == "install" else f"project/{MENU_NOTICE_SOURCE}"
            if records.get(notice, {}).get("sha256") != MENU_NOTICE_SHA:
                raise ValueError("missing or invalid menu font legal notice")
        emoji_font = font_paths.get(EMOJI_FONT, EMOJI_FONT)
        if kind == "install" and set(records) != set(install_files):
            raise ValueError("unexpected installation payload")
        if (kind == "install" and emoji_font in install_files and
                digest(archive.read(emoji_font)) != manifest.get("emojiFontSha256")):
            raise ValueError("Noto Emoji checksum mismatch")
        if kind == "install" and font_paths and digest(archive.read(font_paths[READING_FONT])) != WENKAI_SHA:
            raise ValueError("reading font checksum mismatch")
        embedded_core = manifest.get("nativeLayout") == "embedded"
        if schema >= 4:
            if embedded_core:
                if manifest.get("emojiFontSha256") != EMOJI_SHA:
                    raise ValueError("release is missing the pinned Noto Emoji checksum")
            elif not re.fullmatch(r"[0-9a-f]{40}", manifest.get("emojiRevision", "")):
                raise ValueError("release is missing the pinned Noto Emoji source revision")
            if kind == "source":
                if embedded_core:
                    roots = {"project", "dependencies", "rebuild", "SOURCE.md", MANIFEST}
                    if any(PurePosixPath(name).parts[0] not in roots for name in names):
                        raise ValueError("unexpected source archive root")
                    font = f"{EMOJI_SOURCE}/NotoEmoji-Regular.ttf"
                    notices = (f"{EMOJI_SOURCE}/NotoEmoji-OFL.txt",
                               f"project/native/core/{STB_NOTICE}")
                    if digest(archive.read(f"{NATIVE_DEPS}/{STYLE}")) != WENKAI_SHA:
                        raise ValueError("source reading font checksum mismatch")
                    if digest(archive.read(f"{NATIVE_DEPS}/{FREETYPE}")) != FT_SHA:
                        raise ValueError("source FreeType archive checksum mismatch")
                    for target in TARGETS:
                        lib = f"{NATIVE_DEPS}/portable-{target}/lib/libfreetype.a"
                        if digest(archive.read(lib)) != manifest["linkedFreeTypeArchives"][target]:
                            raise ValueError(f"source FreeType library checksum mismatch on {target}")
                else:
                    [font] = [name for name in names if name.endswith("/fonts/NotoEmoji-Regular.ttf")]
                    [stb_notice] = [name for name in names if name.endswith(f"/app/{STB_NOTICE}")]
                    notices = (f"{PurePosixPath(font).parent}/LICENSE", stb_notice)
                font_record = records.get(font, {})
                if not font_record.get("bytes") or font_record.get("sha256") != manifest.get("emojiFontSha256"):
                    raise ValueError("source Noto Emoji font differs from the manifest")
                notice_paths = (*notices, *(f"{TOOLCHAIN_SOURCE}/{name}" for name in TOOLCHAIN_NOTICES))
            else:
                notice_paths = (*RELEASE_NOTICES, font_paths.get(EMOJI_NOTICE, EMOJI_NOTICE))
            if any(not records.get(name, {}).get("bytes") for name in notice_paths):
                raise ValueError("release is missing a required component notice")
            if kind == "source" and (f"{TOOLCHAIN_SOURCE}/{TOOLCHAIN_RECORD}" not in records or
                    archive.read(f"{TOOLCHAIN_SOURCE}/{TOOLCHAIN_RECORD}") != json_bytes(manifest["tools"])):
                raise ValueError("source toolchain record differs from the manifest")
        for entry in entries:
            name = entry.filename
            path_name = PurePosixPath(name)
            mode = entry.external_attr >> 16
            if (path_name.is_absolute() or ".." in path_name.parts or "\\" in name or
                    name.rstrip("/") != path_name.as_posix() or
                    stat.S_IFMT(mode) != (stat.S_IFDIR if entry.is_dir() else stat.S_IFREG)):
                raise ValueError(f"unsafe archive entry {name}")
            if name == MANIFEST:
                continue
            data = archive.read(entry)
            record = records[name]
            expected_mode = install_files[name] if kind == "install" else int(record["mode"], 8)
            if (record != {"bytes": len(data), "mode": f"{mode & 0o777:04o}", "sha256": digest(data)} or
                    stat.S_IMODE(mode) != expected_mode):
                raise ValueError(f"archive metadata or checksum mismatch for {name}")
            if kind == "install" and "/bin/" in name:
                target = path_name.parent.name
                if target in TARGETS:
                    check_elf(data, target, manifest.get("binarySymbols") == "stripped")
        if kind == "install":
            version = manifest["version"]
            config = ElementTree.fromstring(archive.read(f"{EXTENSION}/config.xml"))
            menu = json.loads(archive.read(f"{EXTENSION}/menu.json"))["items"]
            launcher = f"/mnt/us/{APP}/start.sh"
            commands = [(item["action"], item.get("params", "")) for item in menu]
            if (archive.read(f"{APP}/VERSION") != f"{version}\n".encode() or
                    config.findtext("information/version") != version or config.findtext("information/id") != APP or
                    commands not in [[("/bin/sh", launcher), ("/bin/sh", f"{launcher} --recover")],
                                     [(launcher, ""), (launcher, "--recover")]]):
                raise ValueError("invalid KUAL version or launch paths")
            if schema >= 2:
                for name, (_, args) in DOCUMENT_LAUNCHERS.items():
                    lines = archive.read(name).decode("utf-8").splitlines()
                    if (not lines or lines[0] != "#!/bin/sh" or "# DontUseFBInk" not in lines or
                            "export KL_DOCUMENT_LAUNCH=1" not in lines or
                            lines[-1] != f"exec /bin/sh {launcher}{args}"):
                        raise ValueError(f"invalid document launcher {name}")
            if schema >= 3:
                check_launch_assets(archive.read)
        elif schema >= 4 or manifest.get("offlineCargoRegistry"):
            verify_cargo_registry(archive, manifest)
    return manifest


def command(*args):
    return subprocess.check_output(args, text=True).strip()


def tool_versions():
    return {"zig": command("zig", "version"), "rustc": command("rustc", "--version"),
            "cargo": command("cargo", "--version")}


def record_toolchain(output):
    def first_file(paths, name):
        for path in paths:
            if path.is_file():
                return path.read_bytes()
        raise ValueError(f"could not find {name} in the installed build toolchain")

    versions = tool_versions()
    env = command("zig", "env")
    paths = {key: Path(json.loads(value)) for key, value in
             re.findall(r'^\s*\.(zig_exe|lib_dir)\s*=\s*(".*"),$', env, re.M)}
    if paths.keys() != {"zig_exe", "lib_dir"}:
        raise ValueError("could not locate the installed Zig runtime")
    zig = paths["zig_exe"].resolve().parent
    rust = Path(command("rustc", "--print", "sysroot")) / "share/doc/rust"
    sources = (
        first_file((rust / "COPYRIGHT-library.html", rust / "html/COPYRIGHT-library.html"),
                   "the Rust standard library copyright notices"),
        first_file((zig / "LICENSE", zig.parent / "LICENSE"), "the Zig license"),
        (paths["lib_dir"] / "libc/musl/COPYRIGHT").read_bytes(),
    )
    output.mkdir(parents=True, exist_ok=True)
    for name, content in zip(TOOLCHAIN_NOTICES, sources, strict=True):
        if not content:
            raise ValueError(f"the build toolchain provided an empty {name}")
        (output / name).write_bytes(content)
    (output / TOOLCHAIN_RECORD).write_bytes(json_bytes(versions))


def locked_registry(lock):
    registry = {}
    for package in tomllib.loads(lock)["package"]:
        if "source" not in package:
            continue
        if package["source"] != CRATES_IO:
            raise ValueError(f"unsupported Cargo source for {package['name']}")
        registry[package["name"], package["version"]] = package["checksum"]
    return registry


def index_path(name):
    name = name.lower()
    if len(name) <= 2:
        return f"{len(name)}/{name}"
    if len(name) == 3:
        return f"3/{name[0]}/{name}"
    return f"{name[:2]}/{name[2:4]}/{name}"


def index_groups(registry):
    grouped = {}
    for key, checksum in sorted(registry.items()):
        grouped.setdefault(index_path(key[0]), {})[key] = checksum
    return grouped


def registry_index(registry, cargo_home):
    caches = sorted((cargo_home / "registry/index").glob("index.crates.io-*/.cache"))
    files = {}
    for path, expected in index_groups(registry).items():
        source = next((cache / path for cache in caches if (cache / path).is_file()), None)
        if source is None:
            raise ValueError(f"missing crates.io index entry {path}")
        # Cargo 1.94's sparse cache holds a header, then NUL-delimited version and JSON pairs.
        # Export the locked JSON records in Cargo's local registry index format.
        data = source.read_bytes()
        if not data.startswith(b"\x03\x02\x00\x00\x00") or not data.endswith(b"\0"):
            raise ValueError(f"unsupported Cargo sparse cache format: {source}")
        fields = data[5:].split(b"\0")[1:-1]
        selected = {}
        versions = {version.encode() for _, version in expected}
        for version, entry in zip(fields[::2], fields[1::2], strict=True):
            if version not in versions:
                continue
            row = json.loads(entry)
            key = (row["name"], row["vers"])
            if row["vers"].encode() != version or expected.get(key) != row["cksum"] or key in selected:
                raise ValueError(f"crates.io index differs from Cargo.lock: {path}")
            selected[key] = entry
        if selected.keys() != expected.keys():
            raise ValueError(f"crates.io index lacks a locked version: {path}")
        files[f"{CRATE_DIRECTORY}/index/{path}"] = (b"\n".join(selected[key] for key in expected) + b"\n", 0o644)
    return files


def verify_cargo_registry(archive, manifest):
    revision = manifest["engineRevision"]
    data = archive.read(f"dependencies/legado-{revision}.tar.gz")
    if digest(data) != manifest["engineArchiveSha256"]:
        raise ValueError("Rust source archive checksum differs from the pinned checksum")
    if manifest["schema"] >= 4 and CARGO_LOCK_PATH not in manifest["files"]:
        raise ValueError("source package lacks its build lockfile")
    if CARGO_LOCK_PATH in manifest["files"]:
        lock = archive.read(CARGO_LOCK_PATH)
        if digest(lock) != manifest.get("cargoLockSha256"):
            raise ValueError("Cargo.lock checksum differs from the build lockfile")
    else:
        with tarfile.open(fileobj=io.BytesIO(data)) as upstream:
            lock = upstream.extractfile(f"legado-{revision}/Cargo.lock").read()
    registry = locked_registry(lock.decode())
    if archive.read(CARGO_CONFIG_PATH) != CARGO_CONFIG:
        raise ValueError("unexpected offline Cargo configuration")
    groups = index_groups(registry)
    actual_index = {path.removeprefix(f"{CRATE_DIRECTORY}/index/") for path in manifest["files"]
                    if path.startswith(f"{CRATE_DIRECTORY}/index/")}
    if actual_index != groups.keys():
        raise ValueError("offline Cargo index is incomplete")
    for path, expected in groups.items():
        rows = [json.loads(line) for line in archive.read(f"{CRATE_DIRECTORY}/index/{path}").splitlines()]
        actual = {(row["name"], row["vers"]): row["cksum"] for row in rows}
        if actual != expected or len(rows) != len(expected):
            raise ValueError(f"offline Cargo index differs from Cargo.lock: {path}")
    expected_archives = {}
    for inventory in ("rebuild/Rust-components.json", "rebuild/Rust-resolution-crates.json"):
        for row in json.loads(archive.read(inventory)):
            key = (row["name"], row["version"])
            filename = f"{CRATE_DIRECTORY}/{key[0]}-{key[1]}.crate"
            if registry.get(key) != row["sha256"] or filename in expected_archives:
                raise ValueError(f"unexpected Cargo archive in {inventory}: {filename}")
            expected_archives[filename] = row["sha256"]
    actual_archives = {path: record["sha256"] for path, record in manifest["files"].items()
                       if path.startswith(f"{CRATE_DIRECTORY}/") and path.endswith(".crate")}
    if actual_archives != expected_archives:
        raise ValueError("offline Cargo archives differ from the Rust dependency inventories")


def cargo_sources(engine):
    versions = {}
    licenses = {}
    registry = locked_registry((engine / "Cargo.lock").read_text())
    for kind, (target, _) in TARGETS.items():
        tree = command("cargo", "tree", "--locked", "--offline", "--manifest-path", str(engine / "Cargo.toml"),
                       "-p", "reader-core", "--target", target, "--edges", "normal,build,dev", "--prefix", "none",
                       "--format", "{p}|{l}")
        for line in tree.splitlines():
            package, license_name = line.split("|", 1)
            name, version, *_ = package.split()
            key = (name, version.removeprefix("v"))
            if key not in registry:
                if name == "reader-core":
                    continue
                raise ValueError(f"unaccounted Cargo source {package}")
            versions.setdefault(key, set()).add(kind)
            licenses[key] = license_name.removesuffix(" (*)")
    cargo_home = Path(os.environ.get("CARGO_HOME", Path.home() / ".cargo"))
    cache = cargo_home / "registry/cache"
    resolution = set()
    for line in (ROOT / "release/rust-resolution-crates.txt").read_text().splitlines():
        if line and not line.startswith("#"):
            name, version = line.split()
            if (name, version) not in registry:
                raise ValueError(f"resolution input {name} {version} is absent from Cargo.lock")
            resolution.add((name, version))
    archives = registry_index(registry, cargo_home)
    components = []
    resolution_components = []
    notices = bytearray()
    notice_name = re.compile(r"^(?:unlicense|licen[sc]e|copying|copyright|notice|patents)(?:[_.-].+)?$", re.I)
    for name, version in sorted(versions.keys() | resolution):
        filename = f"{name}-{version}.crate"
        paths = sorted(cache.glob(f"*/{filename}"))
        if not paths:
            raise ValueError(f"missing pinned crate archive {filename}")
        checksum = registry[name, version]
        crate = checked_bytes(paths[0], checksum)
        archives[f"{CRATE_DIRECTORY}/{filename}"] = (crate, 0o644)
        if (name, version) not in versions:
            resolution_components.append({"name": name, "version": version, "sha256": checksum})
            continue
        files = []
        with tarfile.open(fileobj=io.BytesIO(crate)) as package_source:
            for member in sorted(package_source.getmembers(), key=lambda item: item.name):
                if member.isfile() and notice_name.fullmatch(PurePosixPath(member.name).name):
                    files.append(member.name)
                    notices.extend(f"\n--- {member.name} ---\n".encode())
                    notices.extend(package_source.extractfile(member).read())
                    notices.extend(b"\n")
        components.append({"name": name, "version": version, "license": licenses[name, version],
                           "sha256": checksum, "targets": sorted(versions[name, version]),
                           "archive": filename, "notices": files})
    return archives, components, bytes(notices), resolution_components


def source_tree(root, prefix, exclude):
    return {f"{prefix}/{path.relative_to(root).as_posix()}": (path.read_bytes(), 0o755 if path.stat().st_mode & 0o111 else 0o644)
            for path in root.rglob("*") if path.is_file() and not path.is_symlink() and
            not set(path.relative_to(root).parts) & exclude}


def launcher_inputs(project, launcher_revision):
    optional = {
        **{name: (source, 0o755) for name, (source, _) in DOCUMENT_LAUNCHERS.items()},
        **LAUNCH_ASSETS,
    }
    if not launcher_revision:
        install = {name: ((project / source).read_bytes(), mode)
                   for name, (source, mode) in optional.items() if (project / source).is_file()}
        return install, {}

    available = set(command("git", "-C", str(ROOT), "ls-tree", "-r", "--name-only", launcher_revision,
                            "--", *(source for source, _ in optional.values())).splitlines())
    inputs = {**{name: (source, RUNTIME[name]) for name, source in LAUNCHER_FILES.items()}, **optional}
    install, sources = {}, {}
    for name, (source, mode) in inputs.items():
        if name in optional and source not in available:
            continue
        item = (subprocess.check_output(["git", "-C", str(ROOT), "show", f"{launcher_revision}:{source}"]), mode)
        install[name] = item
        sources[f"project/{source}"] = item
    return install, sources


def package(build, version, output, launcher_ref, require_stripped=False, menu_font=None):
    for file in ("project-revision", "native-cache", "engine-cache"):
        if not (build / file).is_file():
            raise ValueError(f"incomplete build: {file} is missing")
    root = build / "project"
    core = root / "native/core"
    stage = root / ".build/device"
    shared_fonts = (stage / SHARED_FONT_PATHS[READING_FONT]).is_file()
    # Personal builds take the original font explicitly, outside the source tree.
    if menu_font is not None:
        if not shared_fonts:
            raise ValueError("--menu-font requires the shared fonts layout")
        menu_files = {
            MENU_FONT: checked_bytes(menu_font, MENU_FONT_SHA),
            MENU_NOTICE: checked_bytes(root / MENU_NOTICE_SOURCE, MENU_NOTICE_SHA),
        }
    revision = (build / "project-revision").read_text().strip()
    launcher_revision = revision
    worker_script = (root / "scripts/build-worker.sh").read_text()
    engine_revision = re.search(r"^revision=([0-9a-f]{40})$", worker_script, re.M)[1]
    engine_sha = re.search(r"^archive_sha=([0-9a-f]{64})$", worker_script, re.M)[1]
    cache = Path((build / "engine-cache").read_text().strip())
    engine = cache / f"legado-{engine_revision}"
    engine_archive = checked_bytes(engine.with_suffix(".tar.gz"), engine_sha)
    mobi_record = re.search(r"^mobi_version=([0-9.]+)$", worker_script, re.M)
    page_script = root / "scripts/build-pages.sh"
    cargo_lock = (engine / "Cargo.lock").read_bytes()
    crates, rust, rust_notices, resolution = cargo_sources(engine)
    runtime_files = with_shared_font_paths(RUNTIME) if shared_fonts else RUNTIME
    emoji_files = with_shared_font_paths(EMOJI_FILES) if shared_fonts else EMOJI_FILES
    emoji_font = SHARED_FONT_PATHS[EMOJI_FONT] if shared_fonts else EMOJI_FONT
    install = {name: ((stage / name).read_bytes(), mode) for name, mode in runtime_files.items()}
    wifi_upload = (root / "device/wifi-upload-firewall.sh").is_file()
    if wifi_upload or (stage / emoji_font).is_file():
        install.update({name: ((stage / name).read_bytes(), mode) for name, mode in emoji_files.items()})
    if wifi_upload:
        install[UPLOAD_FIREWALL] = ((stage / UPLOAD_FIREWALL).read_bytes(), 0o755)
    if launcher_ref:
        launcher_revision = command("git", "-C", str(ROOT), "rev-parse", "--verify", "--end-of-options", f"{launcher_ref}^{{commit}}")
    launchers, launcher_sources = launcher_inputs(root, launcher_revision if launcher_ref else None)
    install.update(launchers)
    schema = 2 if install.keys() & DOCUMENT_LAUNCHERS.keys() else 1
    if install.keys() & LAUNCH_ASSETS.keys():
        schema = 3
    if wifi_upload:
        schema = 4
    if (root / "native/power.c").is_file():
        install.update({name: ((stage / name).read_bytes(), mode) for name, mode in POWER_SCRIPTS.items()})
        schema = 5
    changelog = root / "release" / f"CHANGELOG-{version}.md"
    if schema == 5 and "-test." not in version and changelog.is_file():
        install["CHANGELOG.md"] = (changelog.read_bytes(), 0o644)
        schema = 6
    if (root / "device/data/cedict.tsv.gz").is_file():
        install.update({name: ((stage / name).read_bytes(), mode) for name, mode in READER_TOOLS_ASSETS.items()})
        schema = 8 if schema == 6 else 7
    install_files = INSTALL_SCHEMAS[schema]
    if shared_fonts:
        install_files = with_shared_font_paths(install_files)
    if schema < 4 and emoji_font in install:
        install_files = {**install_files, **emoji_files}
    font_path = SHARED_FONT_PATHS[READING_FONT] if shared_fonts else READING_FONT
    font = checked_bytes(stage / font_path, WENKAI_SHA)
    config_path = f"{EXTENSION}/config.xml"
    cfg = ElementTree.fromstring(install[config_path][0])
    cfg.find("information/version").text = version
    install[config_path] = (ElementTree.tostring(cfg, encoding="utf-8", xml_declaration=True) + b"\n", 0o644)
    licenses = {f"{APP}/licenses/{name}": ((core / path).read_bytes(), 0o644)
                for name, path in LICENSES.items()}
    toolchain = build / "toolchain"
    if schema >= 4:
        licenses[f"{APP}/{STB_NOTICE}"] = ((core / STB_NOTICE).read_bytes(), 0o644)
        licenses.update({f"{APP}/licenses/{name}": ((toolchain / name).read_bytes(), 0o644)
                         for name in TOOLCHAIN_NOTICES})
        tools = json.loads((toolchain / TOOLCHAIN_RECORD).read_text())
    else:
        tools = tool_versions()
    # Read the licence from the verified archive, independent of the mutable build cache.
    with tarfile.open(fileobj=io.BytesIO(engine_archive)) as upstream:
        licenses[f"{APP}/licenses/Fanhua-Legado-MIT.txt"] = (upstream.extractfile(f"legado-{engine_revision}/LICENSE").read(), 0o644)
    if mobi_record:
        mobi_version = mobi_record[1]
        mobi_filename = f"libmobi-{mobi_version}.tar.gz"
        mobi_sha = re.search(r"^mobi_sha=([0-9a-f]{64})$", worker_script, re.M)[1]
        mobi_archive = checked_bytes(cache / mobi_filename, mobi_sha)
        with tarfile.open(fileobj=io.BytesIO(mobi_archive)) as upstream:
            licenses[MOBI_NOTICE] = (upstream.extractfile(f"libmobi-{mobi_version}/COPYING").read(), 0o644)
        licenses[MOBI_GPL] = ((root / "release/GPL-3.0.txt").read_bytes(), 0o644)
        install.update({path: ((stage / path).read_bytes(), mode) for path, mode in MOBI_EXECUTABLES.items()})
        install_files = {**install_files, **MOBI_FILES}
    fixed_epub = (root / "engine/fixed_epub.rs").is_file()
    if page_script.is_file():
        page_build = page_script.read_text()
        pdf_version = re.search(r"^pdf_version=([0-9.]+)$", page_build, re.M)[1]
        pdf_filename = f"mupdf-{pdf_version}-source.tar.gz"
        pdf_sha = re.search(r"^pdf_sha=([0-9a-f]{64})$", page_build, re.M)[1]
        pdf_archive = checked_bytes(cache / pdf_filename, pdf_sha)
        with tarfile.open(fileobj=io.BytesIO(pdf_archive)) as upstream:
            notices = {**PAGE_LICENSES, **FIXED_EPUB_LICENSES} if fixed_epub else PAGE_LICENSES
            for name, path in notices.items():
                content = upstream.extractfile(f"mupdf-{pdf_version}-source/{path}").read()
                if name == "MuPDF-UCDN.txt":
                    content = content.split(b"*/", 1)[0] + b"*/\n"
                licenses[f"{APP}/licenses/{name}"] = (content, 0o644)
        install.update({path: ((stage / path).read_bytes(), mode) for path, mode in PAGE_EXECUTABLES.items()})
        install_files = {**install_files, **PAGE_FILES}
        if fixed_epub:
            install_files = {**install_files, **FIXED_EPUB_FILES}
    install.update(licenses)
    install.update({
        f"{APP}/licenses/Rust-components.json": (json_bytes(rust), 0o644),
        f"{APP}/licenses/Rust-notices.txt": (rust_notices, 0o644),
        f"{APP}/licenses/COMPONENTS.md": ((root / "release/COMPONENTS.md").read_bytes(), 0o644),
        f"{APP}/VERSION": (f"{version}\n".encode(), 0o644),
        f"{APP}/inbox/": (b"", 0o755),
        "INSTALL.md": ((root / "release/INSTALL.md").read_bytes(), 0o644),
    })
    deps = Path((build / "native-cache").read_text().strip())
    freetype = checked_bytes(deps / FREETYPE, FT_SHA)
    channel = "local-test" if "-test." in version else "release"
    metadata = {"schema": schema, "channel": channel, "version": version, "projectRevision": revision,
                "launcherRevision": launcher_revision,
                "nativeLayout": "embedded", "engineRevision": engine_revision, "engineArchiveSha256": engine_sha,
                "cargoLockSha256": digest(cargo_lock),
                "freetypeArchiveSha256": FT_SHA, "readingFontSha256": WENKAI_SHA,
                "targetABIs": {key: target for key, (target, _) in TARGETS.items()},
                "tools": tools}
    if require_stripped:
        metadata["binarySymbols"] = "stripped"
    if shared_fonts:
        metadata["fontLayout"] = "shared"
    if menu_font is not None:
        metadata["menuFontSha256"] = MENU_FONT_SHA
        install_files = {**install_files, **MENU_FILES}
        install.update({name: (menu_files[name], mode) for name, mode in MENU_FILES.items()})
    android_chinese = root / "engine/data/quick-chinese-transfer-APACHE-2.0.txt"
    if android_chinese.is_file():
        metadata["androidChineseDictionary"] = True
        install[ANDROID_CHINESE_NOTICE] = (android_chinese.read_bytes(), 0o644)
        install_files = {**install_files, ANDROID_CHINESE_NOTICE: 0o644}
    if emoji_font in install:
        metadata["emojiFontSha256"] = digest(install[emoji_font][0])
    corresponding = {**source_tree(root, "project", {".build"}), **launcher_sources, **crates}
    if mobi_record:
        metadata.update(mobiVersion=mobi_version, mobiArchiveSha256=mobi_sha)
        corresponding[f"dependencies/{mobi_filename}"] = (mobi_archive, 0o644)
    if page_script.is_file():
        metadata.update(pdfEngineVersion=pdf_version, pdfArchiveSha256=pdf_sha)
        if fixed_epub:
            metadata["fixedLayoutEpub"] = True
        corresponding[f"dependencies/{pdf_filename}"] = (pdf_archive, 0o644)
    if schema >= 4:
        corresponding.update({f"{TOOLCHAIN_SOURCE}/{name}": ((toolchain / name).read_bytes(), 0o644)
                             for name in (*TOOLCHAIN_NOTICES, TOOLCHAIN_RECORD)})
    binary_inputs = {}
    for target in TARGETS:
        source = deps / f"portable-{target}"
        prefix = f"{NATIVE_DEPS}/portable-{target}"
        lib = (source / "lib/libfreetype.a").read_bytes()
        binary_inputs[target] = digest(lib)
        corresponding[f"{prefix}/lib/libfreetype.a"] = (lib, 0o644)
        corresponding.update(source_tree(source / "include/freetype2", f"{prefix}/include/freetype2", set()))
    metadata["linkedFreeTypeArchives"] = binary_inputs
    corresponding.update({
        f"{NATIVE_DEPS}/{STYLE}": (font, 0o644),
        f"{NATIVE_DEPS}/{FREETYPE}": (freetype, 0o644),
        f"dependencies/legado-{engine_revision}.tar.gz": (engine_archive, 0o644),
        "rebuild/Rust-components.json": (json_bytes(rust), 0o644),
        "rebuild/Rust-resolution-crates.json": (json_bytes(resolution), 0o644),
        "rebuild/Rust-notices.txt": (rust_notices, 0o644),
        CARGO_CONFIG_PATH: (CARGO_CONFIG, 0o644),
        CARGO_LOCK_PATH: (cargo_lock, 0o644),
        "rebuild/COMPONENTS.md": (install[f"{APP}/licenses/COMPONENTS.md"][0], 0o644),
        "rebuild/build-test-artifacts.sh": ((root / "scripts/build-test-artifacts.sh").read_bytes(), 0o755),
        "rebuild/package-test.py": (Path(__file__).read_bytes(), 0o755),
        "SOURCE.md": ((root / "release/SOURCE.md").read_bytes(), 0o644),
    })
    if set(install) != set(install_files):
        raise ValueError("packager produced an unexpected installation path")
    output.mkdir(parents=True, exist_ok=True)
    names = [f"{APP}-{version}-{kind}.zip" for kind in ("install", "source")]
    destinations = [name for archive in names for name in (archive, archive + ".sha256")]
    if any((output / name).exists() for name in destinations):
        raise ValueError("this output version already exists")
    with TemporaryDirectory(dir=output, prefix=".package-") as tmp:
        temp = Path(tmp)
        for kind, files, name in zip(("install", "source"), (install, corresponding), names, strict=True):
            path = temp / name
            manifest = {**metadata, "kind": kind}
            if kind == "source":
                manifest["offlineCargoRegistry"] = True
            write_archive(path, files, manifest)
            path.with_suffix(".zip.sha256").write_text(f"{digest(path.read_bytes())}  {name}\n")
            verify(path)
        for name in destinations:
            os.link(temp / name, output / name)
    for name in names:
        print(output / name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, help="directory returned by build-test-artifacts.sh")
    parser.add_argument("--version")
    parser.add_argument("--output", type=Path, help="output directory, defaults to dist/<version>")
    parser.add_argument("--launcher-ref", help="use the launcher files from this commit with the prepared binaries")
    parser.add_argument("--require-stripped", action="store_true", help="reject installation binaries with debug symbols")
    parser.add_argument("--menu-font", type=Path,
                        help="include the original Alibaba PuHuiTi 3.0 55 Regular TTF in a local installation")
    parser.add_argument("--verify", type=Path)
    parser.add_argument("--record-toolchain", type=Path, help="copy the build toolchain's versions and runtime notices")
    args = parser.parse_args()
    if args.menu_font is not None and not args.build:
        parser.error("--menu-font requires --build")
    if args.record_toolchain and not (args.build or args.verify or args.version or args.launcher_ref or args.require_stripped):
        record_toolchain(args.record_toolchain)
    elif args.verify and not (args.build or args.version or args.launcher_ref or args.record_toolchain or args.require_stripped):
        manifest = verify(args.verify)
        print(f"Verified {manifest['kind']} {manifest['version']}: {len(manifest['files'])} entries")
    elif args.build and not (args.verify or args.record_toolchain) and re.fullmatch(r"\d+\.\d+\.\d+(?:-test\.\d+)?", args.version or ""):
        output = args.output or ROOT / "dist" / args.version
        package(args.build.resolve(), args.version, output.resolve(), args.launcher_ref, args.require_stripped,
                args.menu_font)
    else:
        parser.error("provide --verify ARCHIVE, --record-toolchain DIR or --build DIR --version X.Y.Z[-test.N]")


if __name__ == "__main__":
    main()
