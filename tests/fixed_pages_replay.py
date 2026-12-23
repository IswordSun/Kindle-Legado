"""Replay fixed-page imports and viewport rendering against real digital and scanned PDFs."""

import argparse
from base64 import b64decode
from hashlib import sha256
from pathlib import Path
from random import Random
from struct import pack
from tempfile import TemporaryDirectory
from zipfile import ZipFile
import json
import shutil
import subprocess
import zlib

from source_replay import request


def native_comic_page(call, command, inbox, root):
    width, height = 1986, 2648
    pixels = Random(42).randbytes(width * height)

    def png_chunk(kind, data):
        return pack(">I", len(data)) + kind + data + pack(">I", zlib.crc32(kind + data))

    # An incompressible page at native size exceeds the ordinary JSON reply limit.
    rows = b"".join(b"\0" + pixels[i:i + width] for i in range(0, len(pixels), width))
    assert len(zlib.compress(pixels)) > 4 * 1024 * 1024
    comic = inbox / "native.cbz"
    with ZipFile(comic, "w") as archive:
        archive.writestr("page.png", b"\x89PNG\r\n\x1a\n" +
                         png_chunk(b"IHDR", pack(">IIBBBBB", width, height, 8, 0, 0, 0, 0)) +
                         png_chunk(b"IDAT", zlib.compress(rows)) + png_chunk(b"IEND", b""))
    assert call("import_local_books", inbox=str(inbox.parent))["added"] == 1
    url = "local://" + sha256(comic.read_bytes()).hexdigest()
    raster = root / "raster"
    view = dict(width=width, height=height, scale=0, crop=False, x=0, y=0)

    def render_raw(view):
        raster.write_bytes(b"")
        body = json.dumps(dict(op="fixed_page", url=url, index=0, view=view, raw=True)).encode()
        reply = subprocess.run(["sh", "-c", 'exec "$1" "$2" 3<> "$3"', "sh", *command, str(raster)],
                               input=body, capture_output=True, check=True, timeout=40)
        return json.loads(reply.stdout)

    reply = render_raw(view)
    assert reply["ok"], reply
    result = reply["result"]
    assert result["first"] == result["last"] == 0 and "raster" not in result
    assert raster.read_bytes()[result["rasterOffset"]:] == pixels
    assert not render_raw({**view, "height": height + 1})["ok"]
    assert raster.stat().st_size == 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("worker", "reader", "font", "text_pdf", "scanned_pdf", "cbz"):
        parser.add_argument(name, type=lambda path: Path(path).resolve())
    parser.add_argument("--outline-examples", nargs=2, type=lambda path: Path(path).resolve(),
                        metavar=("GNU_EMACS_PDF", "W3C_BOOKMARKS_PDF"))
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-fixed-") as temporary:
        root = Path(temporary)
        state = root / "state"
        inbox = root / "inbox/books"
        inbox.mkdir(parents=True)
        command = [str(args.worker), str(state)]

        def call(op, **fields):
            reply = request(command, op, **fields)
            assert reply["ok"], reply
            return reply["result"]

        samples = {"typeset.PDF": args.text_pdf, "scan.pdf": args.scanned_pdf, "comic.CBZ": args.cbz}
        for index, source in enumerate(args.outline_examples or ()):
            samples[f"outline-{index}.pdf"] = source
        for name, source in samples.items():
            shutil.copyfile(source, inbox / name)
        (inbox / "broken.pdf").write_bytes(b"not a PDF")
        assert call("import_local_books", inbox=str(inbox.parent)) == {
            "added": len(samples), "unchanged": 0, "failed": 1,
        }
        assert call("import_local_books", inbox=str(inbox.parent))["unchanged"] == len(samples)
        shutil.rmtree(inbox)
        books = {item["bookUrl"]: item for item in call("shelf")}

        def lookup(source):
            fingerprint = sha256(source.read_bytes()).hexdigest()
            url = f"local://{fingerprint}"
            assert books[url]["coverFile"]
            directory = state / "books" / fingerprint
            assert (directory / f"original{source.suffix.lower()}").read_bytes() == source.read_bytes()
            toc = call("toc", source="local-book", url=url)
            assert toc["fixedLayout"] and toc["chapters"]
            return url, toc

        def page(url, index, **settings):
            view = dict(width=480, height=600, scale=0, crop=False, x=0, y=0)
            view.update(settings)
            raster = call("fixed_page", url=url, index=index, view=view)
            raster["pixels"] = zlib.decompress(b64decode(raster.pop("raster")))
            assert len(raster["pixels"]) == view["width"] * view["height"]
            return raster

        for source, index in ((args.text_pdf, 7), (args.scanned_pdf, 18)):
            url, toc = lookup(source)
            assert not toc.get("comicLayout")
            assert len(toc["chapters"]) > index + 1
            normal = page(url, index)
            original = state / "books" / url.split("://")[1] / "original.pdf"
            raw = subprocess.check_output([str(args.worker.with_name("kindle-pages")), "render",
                                           str(original), str(index), "480", "600", "0", "0", "0", "0"],
                                          timeout=30)
            assert normal["pixels"] == raw.split(b"\n", 1)[1]
            cropped = page(url, index, crop=True)
            assert normal["pixels"] != cropped["pixels"]
            assert sum(pixel < 180 for pixel in normal["pixels"]) > 1000
            zoom = page(url, index, scale=200, crop=True)
            assert zoom["maxX"] > 0 and zoom["maxY"] > 0
            moved = page(url, index, scale=200, crop=True, x=100000, y=100000)
            assert moved["x"] == zoom["maxX"] and moved["y"] == zoom["maxY"]
            assert moved["pixels"] != zoom["pixels"]
            invalid = request(command, "fixed_page", url=url, index=len(toc["chapters"]),
                              view=dict(width=480, height=600, scale=0, crop=False, x=0, y=0))
            assert not invalid["ok"], invalid

            manifest = root / "book.json"
            position = root / "position.json"
            picture = root / "page.pgm"
            manifest.write_text(json.dumps({"source": "local-book", "tocUrl": url}))
            position.write_text(json.dumps({"version": 1, "source": "local-book", "toc": url,
                                           "chapter": toc["chapters"][index]["url"], "offset": 0,
                                           "px": 42, "document": "0000000000000000"}))
            preview = subprocess.run([str(args.reader), "--book", str(args.font), str(manifest),
                                      *command, str(position), str(picture)],
                                     capture_output=True, check=True, text=True, timeout=30)
            assert f"fixed page={index + 1}/" in preview.stdout, preview.stdout
            assert picture.read_bytes().startswith(b"P5\n1072 1448\n255\n")
            assert json.loads(position.read_text())["chapter"] == toc["chapters"][index]["url"]

        comic, toc = lookup(args.cbz)
        assert toc["comicLayout"]
        assert len(toc["chapters"]) == 3
        assert toc["navigation"] == []
        inbox.mkdir(parents=True)
        singles = []
        with ZipFile(args.cbz) as archive:
            for index, name in enumerate(("alice/page1.jpg", "alice/page2.jpg", "alice/page10.jpg")):
                path = inbox / f"expected-{index}.cbz"
                with ZipFile(path, "w") as single:
                    single.writestr("page.jpg", archive.read(name))
                singles.append("local://" + sha256(path.read_bytes()).hexdigest())
        assert call("import_local_books", inbox=str(inbox.parent))["added"] == 3
        actual = [page(comic, index)["pixels"] for index in range(3)]
        expected = [page(url, 0)["pixels"] for url in singles]
        assert len(set(actual)) == 3 and actual == expected
        native_comic_page(call, command, inbox, root)

        if args.outline_examples:
            manual, w3c = args.outline_examples
            url, toc = lookup(manual)
            navigation = toc["navigation"]
            assert len(navigation) > 500 and max(row["depth"] for row in navigation) >= 2
            point = next(row for row in navigation if row["name"] == "Point")
            assert point["depth"] == 1 and 0 < point["chapter"] < len(toc["chapters"])
            assert any(pixel < 180 for pixel in page(url, point["chapter"])["pixels"])

            url, toc = lookup(w3c)
            assert [(row["chapter"], row["depth"], row["name"]) for row in toc["navigation"]] == [
                (1, 0, "Header One"), (1, 1, "Header Two for List"), (1, 2, "Header Three Text"),
                (1, 3, "Header Four"), (1, 0, "Another Header One"), (1, 1, "Another Header Two for List"),
                (None, 0, "Links"), (1, 1, "WCAG2.0"),
            ]
            directory = state / "books" / url.removeprefix("local://")
            index = directory / "fixed.json"
            original = directory / "original.pdf"
            saved_index = index.read_bytes()
            cached = directory / "pdf-outline.json"
            cached.unlink()
            assert call("toc", source="local-book", url=url) == toc and cached.is_file()
            cached.write_text("broken outline cache")
            assert call("toc", source="local-book", url=url) == toc
            assert index.read_bytes() == saved_index and original.read_bytes() == w3c.read_bytes()
            print("PDF outline destinations, levels, headings and legacy cache recovery passed")
    print("PDF text and scan, fixed viewport, crop, pan, resume, CBZ natural order and native Scribe pixels passed")


if __name__ == "__main__":
    main()
