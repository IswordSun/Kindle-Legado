"""Large EPUB spines, in-book destinations and illustrations on a small pixel budget."""

from argparse import ArgumentParser
from base64 import b64decode
from hashlib import sha256
from pathlib import Path
from struct import pack, unpack
from tempfile import TemporaryDirectory
import xml.etree.ElementTree as ET
from zipfile import ZipFile, ZIP_DEFLATED
from zlib import compress, crc32

from source_replay import request


def image(w, h, size=None):
    def chunk(name, payload):
        return (
            pack(">I", len(payload))
            + name
            + payload
            + pack(">I", crc32(name + payload))
        )

    rows = b"".join(
        b"\0"
        + bytes((y // 160 % 2 * 160 + 35,)) * (w // 2)
        + bytes((220 - y // 160 % 2 * 175,)) * (w - w // 2)
        for y in range(h)
    )
    data = (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0))
        + chunk(b"IDAT", compress(rows, 0))
    )
    if size:
        # A private ancillary PNG chunk pads the file without adding pixels.
        data += chunk(b"klAd", bytes(size - len(data) - 24))
    return data + chunk(b"IEND", b"")


def make_book(dest, extended=False, ncx=False, maximum=False, image_size=None):
    marker = "灯下读书，风吹过远山。"
    prose = marker * 50000
    head = '<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"><head><title>山海</title><link rel="stylesheet" href="../main.css"/></head><body>'
    html = (
        head
        + """<section id="part"><h1 id="begin">第一章 海边</h1>
    <p><a href="#end">去末尾</a><a id="r" epub:type="noteref" href="#note">[1]</a></p>
    <p><img src="../art/big.png"/><img src="../art/second.png"/></p>
    <div class="prose">"""
        + (
            "<p>" + prose + "</p>"
            if extended
            else "<p><em>" + prose + "</em></p>" + ("<p>" + marker * 20 + "</p>") * 2100
        )
        + """
    <h2 id="end">结尾</h2><p>最后一行。<a href="#begin">回到开头</a></p></div>
    <aside epub:type="footnote" id="note"><p>山海注释。<a href="#r">返回</a></p></aside></section></body></html>"""
    )
    if maximum or extended:
        extra = 16 * 1024**2 + int(extended) - len(html.encode())
        entities, padding = divmod(extra, 5)
        html = html.replace(prose, prose + "&amp;" * entities + "x" * padding, 1)
        assert len(html.encode()) == 16 * 1024**2 + int(extended)
    with ZipFile(dest, "w") as z:
        z.writestr("mimetype", "application/epub+zip")

        def put(path, data):
            z.writestr(path, data, compress_type=ZIP_DEFLATED)

        put(
            "META-INF/container.xml",
            '<container><rootfiles><rootfile full-path="OPS/package.opf"/></rootfiles></container>',
        )
        nav = (
            '<item id="nav" href="toc.ncx" media-type="application/x-dtbncx+xml"/>'
            if ncx
            else '<item id="nav" href="nav.xhtml" properties="nav" media-type="application/xhtml+xml"/>'
        )
        put(
            "OPS/package.opf",
            """<package xmlns="http://www.idpf.org/2007/opf" version="3.0"><metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>山海</dc:title></metadata><manifest>
        <item id="one" href="text/one.xhtml" media-type="application/xhtml+xml"/>
        <item id="two" href="text/two.xhtml" media-type="application/xhtml+xml"/>
        <item id="art" href="art/big.png" properties="cover-image" media-type="image/png"/>
        <item id="art2" href="art/second.png" media-type="image/png"/>
        <item id="css" href="main.css" media-type="text/css"/>"""
            + nav
            + """</manifest><spine toc="nav"><itemref idref="one"/><itemref idref="two"/></spine></package>""",
        )
        if ncx:
            put(
                "OPS/toc.ncx",
                '<ncx><navMap><navPoint><navLabel><text>开头</text></navLabel><content src="text/one.xhtml#begin"/></navPoint><navPoint><navLabel><text>结尾</text></navLabel><content src="text/one.xhtml#end"/></navPoint></navMap></ncx>',
            )
        else:
            put(
                "OPS/nav.xhtml",
                """<html xmlns:epub="http://www.idpf.org/2007/ops"><body><nav epub:type="toc"><ol><li><a href="text/one.xhtml#begin">开头</a></li><li><a href="text/one.xhtml#end">结尾</a></li></ol></nav></body></html>""",
            )
        put("OPS/text/one.xhtml", html)
        put(
            "OPS/text/two.xhtml",
            head + '<p><a href="one.xhtml#end">回到结尾</a></p></body></html>',
        )
        put("OPS/main.css", "em { font-style:italic }")
        if not extended:
            put(
                "OPS/art/big.png",
                image(3328, 2816, 32 * 1024**2 if maximum else image_size),
            )
            put("OPS/art/second.png", image(1280, 2048))
    return html


def check(call, url):
    toc = call("toc", source="local-book", url=url)
    items = toc["chapters"]
    last = toc["navigation"][-1]
    assert (
        last["fragment"] == "end"
        and last["chapter"] == len(items) - 2
        and len(items) > 4
    ), last

    def content(i):
        return call("content", source="local-book", url=items[i]["url"])

    first = content(0)
    assert len(first["images"]) == 2, first["images"]
    assert "山海注释" in first["epubNotes"][0]["text"]
    assert first["epubLinks"][0]["spine"] == len(items) - 2
    assert content(-1)["epubLinks"][0]["spine"] == len(items) - 2
    end = content(-2)
    assert "最后一行" in b64decode(end["bodyBase64"]).decode()
    assert end["epubLinks"][0]["spine"] == 0
    print(
        len(items),
        "spine sections, both images, footnote, forward and return links passed",
        flush=True,
    )
    return first


def stream_cases(f, state, call, maximum):
    # Reuse the small package and its navigation. Stream both the fixture and
    # the verification so even the 256 MiB case fits a small test machine.
    with ZipFile(f) as z:
        others = [(name, z.read(name)) for name in z.namelist() if name != "OPS/text/one.xhtml"]
    start = '<html><body><p id="begin">'
    end = '</p><p id="end">終</p></body></html>'

    def make(chunks):
        with ZipFile(f, "w", compression=ZIP_DEFLATED) as z:
            for name, data in others:
                z.writestr(name, data)
            with z.open("OPS/text/one.xhtml", "w") as out:
                for chunk in chunks:
                    out.write(chunk)

    def check_stream(expected=None):
        before = len(call("shelf"))
        result = call("import_local_books", inbox=str(f.parents[1]))
        assert not (state / "books/.importing").exists()
        digest = sha256(f.read_bytes()).hexdigest()
        directory = state / "books" / digest
        if expected is None:
            assert result["failed"] == 1 and len(call("shelf")) == before, result
            assert not directory.exists()
            return
        assert result["added"] == 1, result
        assert sha256((directory / "original.epub").read_bytes()).hexdigest() == digest
        actual = sha256()
        with ZipFile(directory / "book.epub") as z:
            package = ET.fromstring(z.read("OPS/package.opf"))
            paths = {item.get("id"): item.get("href") for item in package.find("{*}manifest")}
            items = list(package.find("{*}spine"))[:-1]
            for item in items:
                page = z.read("OPS/" + paths[item.get("idref")])
                assert len(page) <= 1024**2
                body = ET.fromstring(page).find("{*}body")
                actual.update("".join(body.itertext()).encode())
        assert actual.digest() == expected
        print(len(items), "sections verified byte for byte")

    # The surrogate pair straddles a 32 KiB decoder boundary.
    text = "山" * (16383 - len(start)) + "🪶海" * 210000
    for enc, bom in (("utf-8", b"\xef\xbb\xbf"), ("utf-16le", b"\xff\xfe"), ("utf-16be", b"\xfe\xff")):
        source = bom + (start + text + end).encode(enc)
        make([source])
        check_stream(sha256((text + "終").encode()).digest())
        make([source[:-1] + (b"\xff" if enc == "utf-8" else b"")])
        check_stream()
    valid = (start + text + end).encode()
    for broken in (valid.replace(b"</p>", b"</b>", 1), valid.replace(b"</body>", b"\0</body>")):
        make([broken])
        check_stream()
    make([valid])
    raw = bytearray(f.read_bytes())
    # Last central directory entry, CRC field. The decompressed XML is intact.
    raw[raw.rindex(b"PK\x01\x02") + 16] ^= 1
    f.write_bytes(raw)
    check_stream()
    print("BOM, split surrogate, malformed encoding/XML, NUL and ZIP CRC rollback passed")

    if maximum:
        block = b"x" * 1024**2
        tail = block[:len(block) - len(start.encode()) - len(end.encode())]
        expected = sha256()
        for _ in range(255):
            expected.update(block)
        expected.update(tail + "終".encode())
        for extra in (b"", b"x"):
            make([start.encode()] + [block] * 255 + [tail, extra, end.encode()])
            check_stream(None if extra else expected.digest())
        print("256 MiB chapter and 1 byte overflow rollback passed")


def verify(worker, root, ncx, maximum):
    books = root / "inbox/books"
    books.mkdir(parents=True)
    state = root / "state"

    def call(op, **args):
        r = request([str(worker), str(state)], op, **args)
        assert r["ok"], (op, r.get("error"))
        return r["result"]

    f = books / "large.epub"
    html = make_book(f, ncx=ncx, maximum=maximum)
    original = f.read_bytes()
    digest = sha256(original).hexdigest()
    directory = state / "books" / digest
    result = call("import_local_books", inbox=str(books.parent))
    assert result["added"] == 1, result
    first = check(call, "local://" + digest)
    assert (directory / "original.epub").read_bytes() == original
    sizes = []
    for img in first["images"]:
        data = Path(img["file"]).read_bytes()
        assert data.startswith(b"\x89PNG")
        sizes.append(unpack(">II", data[16:24]))
    assert sum(w * h for w, h in sizes) <= 8 * 1024**2
    print("Cached images:", sizes)
    with ZipFile(directory / "book.epub") as z:
        root_tag = ET.fromstring(z.read("OPS/package.opf"))
        paths = {x.get("id"): x.get("href") for x in root_tag.find("{*}manifest")}
        pieces = []
        for item in list(root_tag.find("{*}spine"))[:-1]:
            page = z.read("OPS/" + paths[item.get("idref")])
            assert len(page) < 1024**2
            pieces.append("".join(ET.fromstring(page).find("{*}body").itertext()))
        assert "".join(pieces) == "".join(
            ET.fromstring(html).find("{*}body").itertext()
        )
    assert call("import_local_books", inbox=str(books.parent))["unchanged"] == 1
    make_book(f, extended=True)
    assert call("import_local_books", inbox=str(books.parent))["added"] == 1
    url = "local://" + sha256(f.read_bytes()).hexdigest()
    toc = call("toc", source="local-book", url=url)
    chapters = toc["chapters"]
    assert toc["navigation"][-1]["chapter"] == len(chapters) - 2
    first = call("content", source="local-book", url=chapters[0]["url"])
    assert "山海注释" in first["epubNotes"][0]["text"]
    assert first["epubLinks"][0]["spine"] == len(chapters) - 2
    print("Text, original, duplicate detection, 16 MiB + 1 links and notes passed")
    if not ncx:
        stream_cases(f, state, call, maximum)
    if maximum and not ncx:
        make_book(f, image_size=32 * 1024**2 + 1)
        assert call("import_local_books", inbox=str(books.parent))["added"] == 1
        url = "local://" + sha256(f.read_bytes()).hexdigest()
        item = call("toc", source="local-book", url=url)["chapters"][0]
        first = call("content", source="local-book", url=item["url"])
        [remaining] = first["images"]
        assert remaining["target"].endswith("second.png")
        assert "第一章 海边" in b64decode(first["bodyBase64"]).decode()
        print("A 32 MiB + 1 PNG left the smaller image and text readable")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument(
        "--maximum",
        action="store_true",
        help="Exercise a 32 MiB PNG and the 256 MiB flowing chapter boundary",
    )
    args = parser.parse_args()
    for ncx in (False, True):
        with TemporaryDirectory() as temp:
            verify(args.worker.resolve(), Path(temp), ncx, args.maximum)
