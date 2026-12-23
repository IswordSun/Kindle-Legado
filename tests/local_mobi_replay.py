"""Exercise legacy MOBI, KF8 and hybrid MOBI using upstream book files."""

import argparse
from base64 import b64decode
from hashlib import sha256
import json
from pathlib import Path
import re
import shutil
from tempfile import TemporaryDirectory
from zlib import decompress

from source_replay import request


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=lambda path: Path(path).resolve())
    parser.add_argument("legacy", type=Path, help="Gutenberg eBook 23950, older Kindle edition")
    parser.add_argument("kf8", type=Path, help="Gutenberg eBook 11, KF8 edition")
    parser.add_argument("libmobi_samples", type=Path, help="tests/samples from the pinned libmobi archive")
    parser.add_argument("--notes", type=Path, help="Gutenberg eBook 47221, KF8 edition")
    parser.add_argument("--fixed-comic", nargs=2, metavar=("MOBI", "PAGES"),
                        help="image-only fixed-layout comic with its expected page count")
    args = parser.parse_args()
    hybrid = args.libmobi_samples / "sample-ncx.mobi"
    illustrated = args.libmobi_samples / "sample-unicode-uncompressed.mobi"
    encrypted = args.libmobi_samples / "sample-drm-v1.mobi"

    with TemporaryDirectory(prefix="kindle-legado-mobi-") as directory:
        root = Path(directory)
        inbox = root / "inbox/books"
        inbox.mkdir(parents=True)
        state = root / "state"

        def call(op, **fields):
            response = request([str(args.worker), str(state)], op, **fields)
            assert response["ok"], response
            return response["result"]

        copies = {"三國志.MOBI": args.legacy, "爱丽丝.AZW3": args.kf8,
                  "双格式.mobi": hybrid, "插图.mobi": illustrated, "加密.mobi": encrypted}
        if args.notes:
            copies["附注.azw3"] = args.notes
        if args.fixed_comic:
            comic_path, comic_pages = args.fixed_comic
            comic = Path(comic_path)
            copies["漫画.mobi"] = comic
        for name, sample in copies.items():
            shutil.copyfile(sample, inbox / name)
        (inbox / "损坏.azw3").write_bytes(b"invalid MOBI")
        assert call("import_local_books", inbox=str(inbox.parent)) == {
            "added": len(copies) - 1, "failed": 2, "unchanged": 0,
        }
        assert call("import_local_books", inbox=str(inbox.parent))["unchanged"] == len(copies) - 1
        shutil.rmtree(inbox)
        books = {entry["name"]: entry for entry in call("shelf")}

        def inspect(title, source, extension):
            book = books[title]
            data = source.read_bytes()
            fingerprint = sha256(data).hexdigest()
            assert book["bookUrl"] == f"local://{fingerprint}"
            assert (state / "books" / fingerprint / f"original.{extension}").read_bytes() == data
            return book, call("toc", source=book["source"], url=book["tocUrl"])

        def content(book, toc, index):
            return call("content", source=book["source"], url=toc["chapters"][index]["url"])

        legacy, toc = inspect("三國志演義", args.legacy, "mobi")
        assert legacy["coverFile"]
        chapters = [item for item in toc["navigation"] if re.match(r"^第.+回：", item["name"])]
        assert len(chapters) == 120, f"recovered {len(chapters)} of 120 chapter headings"
        assert chapters[89]["name"].startswith("第九十回")
        for item in chapters:
            markup = b64decode(content(legacy, toc, item["chapter"])["bodyBase64"]).decode()
            assert f'id="{item["fragment"]}"' in markup and item["name"] in markup, item
        assert chapters[-1]["name"].startswith("第一二○回")

        kf8, toc = inspect("Alice's Adventures in Wonderland", args.kf8, "azw3")
        assert kf8["coverFile"]
        first = next(item for item in toc["navigation"] if "Down the Rabbit-Hole" in item["name"])
        markup = b64decode(content(kf8, toc, first["chapter"])["bodyBase64"])
        assert b"Rabbit-Hole" in markup

        book, toc = inspect("Libmobi test sample", illustrated, "mobi")
        assert book["coverFile"]
        assert any(content(book, toc, index)["images"] for index in range(len(toc["chapters"])))

        _, toc = inspect("libmobi ncx test", hybrid, "mobi")
        assert [(item["name"], item["depth"]) for item in toc["navigation"]] == [
            ("Test chapter 1", 0), ("Test chapter 2", 0), ("Test subchapter 2-1", 1), ("Test subchapter 2-2", 1),
        ]
        if args.fixed_comic:
            url = "local://" + sha256(comic.read_bytes()).hexdigest()
            title = next(name for name, row in books.items() if row["bookUrl"] == url)
            _, toc = inspect(title, comic, "mobi")
            count = int(comic_pages)
            assert toc["fixedLayout"] and len(toc["chapters"]) == count
            assert all(item["fixedPage"] for item in toc["chapters"])
            layout = json.loads((state / "books" / url.removeprefix("local://") / "fixed.json").read_text())
            assert all(page["media"] == "Image" for page in layout["epub"]["pages"])
            images = set()
            indices = sorted({0, min(64, count - 1), count // 2, count - 1})
            for index in indices:
                page = call("fixed_page", url=url, index=index,
                            view={"width": 320, "height": 425, "scale": 0, "crop": False, "x": 0, "y": 0})
                assert (page["first"], page["last"]) == (index, index)
                raster = decompress(b64decode(page["raster"]))
                assert len(raster) == 320 * 425 and min(raster) < 180
                images.add(sha256(raster).digest())
            assert len(images) == len(indices)
        if args.notes:
            title = next(title for title in books if title.startswith("Quintus Claudius"))
            book, toc = inspect(title, args.notes, "azw3")
            first = next(item for item in toc["navigation"] if item["name"].upper().startswith("CHAPTER I."))
            notes = content(book, toc, first["chapter"])["epubNotes"]
            assert any(note["label"] == "[1]" and "Trireme" in note["text"] for note in notes), notes[:3]
    print("Legacy MOBI, KF8, hybrid catalog, original bytes, images and encrypted/invalid rejection passed")


if __name__ == "__main__":
    main()
