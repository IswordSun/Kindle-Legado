"""Exercise image-heavy PalmDB conversion without redistributing any books."""

import argparse
from base64 import b64decode
from hashlib import sha256
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZipFile
from zlib import decompress

from source_replay import request

MIB = 1024**2


def fingerprint(path):
    h = sha256()
    with path.open("rb") as src:
        for chunk in iter(lambda: src.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def comments(size):
    count = (size + 65535) // 65536
    unit, extra = divmod(size, count)

    def segment(n):
        return b"\xff\xfe" + (n - 2).to_bytes(2, "big") + bytes(n - 4)

    return segment(unit) * (count - extra) + (
        segment(unit + 1) * extra if extra else b""
    )


def enlarge(source, dest, minimum=68 * MIB, maximum=False):
    """Expand real JPEG resources with legal JPEG comment segments, keeping page order."""
    data = source.read_bytes()
    count = int.from_bytes(data[76:78], "big")
    offsets = [
        int.from_bytes(data[78 + i * 8 : 82 + i * 8], "big") for i in range(count)
    ] + [len(data)]
    images = {a for a in offsets if data[a : a + 3] == b"\xff\xd8\xff"}
    assert len(images) >= 3
    if maximum:
        size, extra = divmod(512 * MIB - len(data), len(images))
        assert 4 <= size < 32 * MIB
    else:
        size = 65536 * max(1, (minimum - len(data)) // (len(images) * 65536) + 1)
        extra = 0
    padding = comments(size)
    longer = comments(size + 1) if extra else None
    header = bytearray(data[: offsets[0]])
    expected = set()
    with dest.open("wb") as out:
        out.write(header)
        for i, (a, b) in enumerate(zip(offsets, offsets[1:])):
            header[78 + 8 * i : 82 + 8 * i] = out.tell().to_bytes(4, "big")
            raw = data[a:b]
            if a in images:
                raw = raw[:2] + (longer if extra else padding) + raw[2:]
                if extra:
                    extra -= 1
                expected.add(sha256(raw).digest())
            out.write(raw)
        out.seek(0)
        out.write(header)
    return expected


def check(worker, sample, fixed, maximum=False):
    with TemporaryDirectory() as temp:
        root = Path(temp)
        inbox = root / "inbox/books"
        inbox.mkdir(parents=True)
        path = inbox / ("comic.mobi" if fixed else "illustrated.azw3")
        expected = enlarge(sample, path, maximum=maximum)
        if maximum:
            assert path.stat().st_size == 512 * MIB
        digest = fingerprint(path)
        state = root / "state"

        def call(op, **fields):
            result = request([str(worker), str(state)], op, **fields)
            assert result["ok"], (op, result.get("error"))
            return result["result"]

        assert call("import_local_books", inbox=str(inbox.parent))["added"] == 1
        directory = state / "books" / digest
        assert fingerprint(directory / ("original" + path.suffix)) == digest
        assert not list(directory.glob("compact.*"))
        url = "local://" + digest
        with ZipFile(directory / "book.epub") as book:
            restored = {
                sha256(book.read(name)).digest()
                for name in book.namelist()
                if name.endswith((".jpg", ".jpeg"))
            }
        assert restored and restored == expected, (len(restored), len(expected))
        toc = call("toc", source="local-book", url=url)
        chapters = toc["chapters"]
        if fixed:
            assert toc["fixedLayout"]
            rasters = set()
            for index in [0, len(chapters) // 2, len(chapters) - 1]:
                page = call(
                    "fixed_page",
                    url=url,
                    index=index,
                    view=dict(width=320, height=425, scale=0, crop=False, x=0, y=0),
                )
                raster = decompress(b64decode(page["raster"]))
                assert len(raster) == 320 * 425 and min(raster) < 180
                rasters.add(sha256(raster).digest())
            assert len(rasters) == 3
        else:
            assert any(
                call("content", source="local-book", url=item["url"])["images"]
                for item in chapters
            )
        print(
            path.suffix,
            path.stat().st_size,
            "bytes,",
            len(chapters),
            "chapters/pages,",
            len(restored),
            "JPEG hashes and reading passed",
        )
        if maximum:
            with path.open("ab") as out:
                out.write(b"x")
            assert call("import_local_books", inbox=str(inbox.parent))["failed"] == 1
            assert len(call("shelf")) == 1
            assert not (state / "books/.importing").exists()
            print("512 MiB + 1 rejected without partial import")
        else:
            # Fail after the original has been staged. A backwards offset
            # must not make the reader copy beyond the PalmDB record.
            with path.open("r+b") as out:
                out.seek(78 + 8)
                out.write(bytes(4))
            assert call("import_local_books", inbox=str(inbox.parent))["failed"] == 1
            assert len(call("shelf")) == 1
            assert not (state / "books/.importing").exists()
            print("Bad record offsets rejected and staging cleared")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument(
        "--maximum", action="store_true", help="Test 512 MiB with a many-page comic"
    )
    parser.add_argument(
        "--comic", type=Path, help="DRM-free, fixed-layout MOBI with JPEG pages"
    )
    parser.add_argument(
        "--azw3", type=Path, help="DRM-free reflowable KF8 with JPEG illustrations"
    )
    args = parser.parse_args()
    assert args.comic or args.azw3
    if args.comic:
        check(args.worker.resolve(), args.comic, True, args.maximum)
    if args.azw3:
        check(args.worker.resolve(), args.azw3, False)
