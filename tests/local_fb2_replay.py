"""Check FB2 structure, original bytes and failure handling at the local import endpoint."""

import argparse
from base64 import b64decode
from hashlib import sha256
from io import BytesIO
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch
from zipfile import ZIP_DEFLATED, ZipFile

from source_replay import request


PNG = "iVBORw0KGgoAAAANSUhEUgAAAAwAAAASCAAAAABKwmDQAAAAEklEQVR4nGOMYkAAJiT2sOMAAGNIAH4p+owVAAAAAElFTkSuQmCC"


def fb2():
    return f"""<?xml version="1.0" encoding="UTF-8"?>
<fb:FictionBook xmlns:fb="http://www.gribuser.ru/xml/fictionbook/2.0"
                xmlns:xlink="http://www.w3.org/1999/xlink">
  <fb:description><fb:title-info>
    <fb:author><fb:first-name>李</fb:first-name><fb:last-name>明</fb:last-name></fb:author>
    <fb:book-title>夜雨 &amp; 灯</fb:book-title>
    <fb:annotation><fb:p>春夜的一封信。</fb:p></fb:annotation>
    <fb:coverpage><fb:image xlink:href="#cover.png"/></fb:coverpage>
    <fb:lang>zh</fb:lang>
  </fb:title-info></fb:description>
  <fb:body><fb:section>
    <fb:title><fb:p>第一章</fb:p></fb:title>
    <fb:section><fb:title><fb:p>等车</fb:p></fb:title>
      <fb:p>窗外<fb:emphasis>落雨</fb:emphasis><fb:a xlink:href="#note" type="note">[1]</fb:a>。</fb:p>
      <fb:image xlink:href="#cover.png"/>
    </fb:section>
  </fb:section><fb:section>
    <fb:title><fb:p>第二章</fb:p></fb:title><fb:p>灯仍亮着。</fb:p>
  </fb:section></fb:body>
  <fb:body name="notes"><fb:section id="note">
    <fb:title><fb:p>1</fb:p></fb:title><fb:p>注释 &amp; 题记。</fb:p>
  </fb:section></fb:body>
  <fb:binary id="cover.png" content-type="image/png">{PNG}</fb:binary>
</fb:FictionBook>
""".encode()


def zipped_fb2(*books):
    file = BytesIO()
    with ZipFile(file, "w", ZIP_DEFLATED) as archive:
        for index, book in enumerate(books):
            archive.writestr(f"edition/{index}.FB2", book)
        archive.writestr("README.txt", "FB2 edition")
    return file.getvalue()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=lambda path: Path(path).resolve())
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-fb2-") as directory:
        root = Path(directory)
        inbox = root / "inbox/books"
        inbox.mkdir(parents=True)
        state = root / "state"

        def require(op, **fields):
            reply = request([str(args.worker), str(state)], op, **fields)
            assert reply["ok"], reply
            return reply["result"]

        raw = fb2()
        compressed = zipped_fb2(raw)
        files = {
            "夜雨.FB2": raw,
            "另一版.FB2.ZIP": compressed,
            "压缩副本.FBZ": compressed,
            "两本.fbz": zipped_fb2(raw, raw),
            "超限.fbz": zipped_fb2(b" " * (16 * 1024 * 1024 + 1)),
            "错误.fb2": b"<xml/>",
            "普通.zip": zipped_fb2(raw + b" "),
        }
        for name, data in files.items():
            (inbox / name).write_bytes(data)
        stats = require("import_local_books", inbox=str(inbox.parent))
        assert stats == {"added": 2, "unchanged": 1, "failed": 3}, stats
        for file in inbox.iterdir():
            file.unlink()

        expected = {sha256(raw).hexdigest(): ("original.fb2", raw),
                    sha256(compressed).hexdigest(): ("original.fbz", compressed)}
        assert set(path.name for path in (state / "books").iterdir()) == set(expected)
        for book in require("shelf")[::-1]:
            assert book["name"] == "夜雨 & 灯" and book["author"] == "李 明", book
            identity = book["bookUrl"].removeprefix("local://")
            archive, payload = expected.pop(identity)
            assert (state / "books" / identity / archive).read_bytes() == payload
            cover = state / "reader/cache/covers" / book["coverFile"]
            assert cover.read_bytes() == b64decode(PNG), book
            kwargs = {"source": book["source"]}
            toc = require("toc", url=book["tocUrl"], **kwargs)
            assert [(row["name"], row["depth"]) for row in toc["navigation"]] == [
                ("第一章", 0), ("等车", 1), ("第二章", 0)], toc
            assert len(toc["chapters"]) == 2
            first, second = [require("content", url=row["url"], **kwargs) for row in toc["chapters"]]
            # Read through the hot path, then start a fresh worker.
            require("content", url=toc["chapters"][0]["url"], shelf_id=book["id"], **kwargs)
            assert require("shelf")[0]["id"] == book["id"]
            assert first["format"] == "epub" and "<em>落雨</em>" in b64decode(first["bodyBase64"]).decode()
            assert Path(first["images"][0]["file"]).read_bytes() == b64decode(PNG)
            assert first["epubNotes"] == [{"label": "[1]", "target": "notes.xhtml#n0",
                                           "text": "[1] 注释 & 题记。"}]
            assert "灯仍亮着。" in b64decode(second["bodyBase64"]).decode()
        assert not expected
        # A valid ZIP64 locator can precede the entire 64 KiB search
        # window. A signature inside the comment is not the record.
        with patch("zipfile.ZIP_FILECOUNT_LIMIT", 1):
            wide = bytearray(zipped_fb2(raw))
        assert wide[-42:-38] == b"PK\x06\x07"
        wide[-14:-10] = b"\xff" * 4
        wide[-2:] = b"\xff" * 2
        wide += b"z" * (65535 - 64) + b"PK\x06\x06" + b"z" * 60
        (inbox / "长注释.fbz").write_bytes(wide)
        for entries in (128, 129):
            with ZipFile(inbox / f"{entries}.fbz", "w", ZIP_DEFLATED) as z:
                z.writestr("main.fb2", raw)
                for i in range(entries - 1):
                    z.writestr(f"empty{i}", b"")
        assert require("import_local_books", inbox=str(inbox.parent)) == {
            "added": 2, "unchanged": 0, "failed": 1,
        }
        assert (state / "books" / sha256(wide).hexdigest() / "original.fbz").read_bytes() == wide
        for file in inbox.iterdir():
            file.unlink()

        encoding = raw.decode().replace('encoding="UTF-8"', 'encoding="windows-1251"')
        encoding = encoding.replace("夜雨 &amp; 灯", "Читанка")
        (inbox / "кириллица.fb2").write_bytes(encoding.encode("windows-1251", errors="xmlcharrefreplace"))
        assert require("import_local_books", inbox=str(inbox.parent))["added"] == 1
        assert "Читанка" in [book["name"] for book in require("shelf")]
    print("FB2 / FBZ import, encoding, nested catalog, cover, illustration, footnote and rejection passed")


if __name__ == "__main__":
    main()
