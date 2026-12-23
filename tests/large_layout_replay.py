"""Large PalmDB text records and fixed-layout EPUB pages, with no third-party books."""

import argparse
from base64 import b64decode, b64encode
from hashlib import sha256
from pathlib import Path
from shutil import copy2
from struct import pack, pack_into
from tempfile import TemporaryDirectory
from zipfile import ZipFile, ZIP_DEFLATED
from zlib import decompress
from large_epub_replay import image
from large_mobi_replay import fingerprint
from source_replay import request

MIB = 1024**2
BLOCK = 4096


def palm(path, version, size, picture=False, picture_size=None):
    """Single-flow HTML in a real PalmDOC record chain. No large padding records."""
    header = bytearray(78)
    header[:4] = b"Long"
    header[60:68] = b"BOOKMOBI"
    art = image(128, 192, picture_size) if picture else b""
    title = b"Long story"
    info = bytearray(16 + 264 + len(title))
    # Fix the total length, including four-byte EOF, record table and optional image.
    available = (
        size - len(header) - 2 - len(info) - 4 - len(art) - 8 * (2 + int(picture))
    )
    count = (available + BLOCK + 7) // (BLOCK + 8)
    length = available - 8 * count
    assert (count - 1) * BLOCK < length <= count * BLOCK
    total = count + 2 + int(picture)
    pack_into(">H", header, 76, total)
    pack_into(">HHIHH", info, 0, 1, 0, length, count, BLOCK)
    pack_into(">4s5I", info, 16, b"MOBI", 264, 2, 65001, 54321, version)
    info[40:80] = b"\xff" * 40
    pack_into(">4I", info, 80, count + 1, 280, len(title), 9)
    pack_into(">II", info, 104, version, count + 1 if picture else 0xFFFFFFFF)
    for field in (168, 192, 200, 208, 224, 244, 248, 252, 260):
        pack_into(">I", info, field, 0xFFFFFFFF)
    if version == 6:
        pack_into(">HH", info, 192, 1, count)
    info[280:] = title
    prefix = b"<html><head><title>Long</title></head><body><p>START</p>"
    if picture:
        prefix += (
            b'<p><img recindex="00001"><br></p>'
            if version == 6
            else b'<p><img src="kindle:embed:0001?mime=image/png"/></p>'
        )
    suffix = b"<p>FINISH</p></body></html>"
    block = b"<p>" + ("大海和远山。" * 193).encode() + b"</p>"
    repeats, rest = divmod(length - len(prefix) - len(suffix), len(block))
    with path.open("wb") as f:
        f.write(header)
        offset = len(header) + total * 8 + 2
        for i in range(total):
            f.write(pack(">II", offset, i * 2))
            if i == 0:
                offset += len(info)
            elif i <= count:
                offset += min(BLOCK, length - (i - 1) * BLOCK)
            else:
                offset += len(art)
        f.write(b"\0\0" + info + prefix)
        for _ in range(repeats):
            f.write(block)
        f.write(b" " * rest + suffix + art + b"\xe9\x8e\r\n")
        assert f.tell() == size
    return repeats * 193


def fixed(path, xhtml_size, svg_size, artwork=False, extra_svg=""):
    def substantive(fragment, marker, size):
        data = fragment.encode()
        before, after = data.split(marker)
        count = size - len(before) - len(after) - 7
        assert count > 0
        return before + b"<!--" + b"x" * count + b"-->" + after

    html = """<html xmlns="http://www.w3.org/1999/xhtml"><head>
      <meta name="viewport" content="width=600,height=800"/>
      <style>body{margin:0} a{font-size:32px}</style></head><body>INSERT
      <p><a href="two.svg">Turn page</a></p>
      <div style="background-color:black;width:200px;height:180px">test</div></body></html>"""
    svg = """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 640 800">INSERT
      <a href="one.xhtml"><rect x="100" y="150" width="220" height="180" fill="#222"/></a></svg>"""
    svg = svg.replace("</svg>", extra_svg + "</svg>")
    if artwork:
        # Exercise actual layout and drawing above 1 MiB, independently of
        # the XML comment used to hit the exact byte boundary.
        png = b64encode(image(1280, 1600)).decode()
        html = html[: html.index("<div")] + (
            f'<img style="width:384px;height:480px" src="data:image/png;base64,{png}"/></body></html>'
        )
        # Dense contour lines, each stroke follows a different path. The
        # path commands alone (without padding) exceed the old limit.
        path_data = "".join(
            f"M 20 {y} "
            + "".join(
                f"L {x:.7f} {y + ((x + y) % 17) / 17:.7f} " for x in range(21, 620)
            )
            for y in range(408, 768, 4)
        )
        assert len(path_data) > MIB
        svg = svg.replace(
            "</svg>", f'<path d="{path_data}" stroke="#555" fill="none"/></svg>'
        )
    with ZipFile(path, "w") as z:
        z.writestr("mimetype", "application/epub+zip")

        def put(name, value):
            z.writestr(name, value, compress_type=ZIP_DEFLATED)

        put(
            "META-INF/container.xml",
            '<container><rootfiles><rootfile full-path="book.opf"/></rootfiles></container>',
        )
        put(
            "book.opf",
            """<package xmlns="http://www.idpf.org/2007/opf" version="3.0">
        <metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>Large layout</dc:title>
        <meta property="rendition:layout">pre-paginated</meta>
        <meta property="rendition:spread">landscape</meta>
        <meta name="book-type" content="comic"/></metadata>
        <manifest><item id="one" href="one.xhtml" media-type="application/xhtml+xml"/>
        <item id="two" href="two.svg" media-type="image/svg+xml"/></manifest>
        <spine><itemref idref="one" properties="page-spread-left"/>
        <itemref idref="two" properties="page-spread-right"/></spine></package>""",
        )
        put("one.xhtml", substantive(html, b"INSERT", xhtml_size))
        put("two.svg", substantive(svg, b"INSERT", svg_size))


def retraced_paths(repeats):
    # The small and large paths must paint the same pixels. Include a
    # backtracking stroke, even/odd parity and opposing winding directions.
    stroke = "M 0 400 " + "L 200 400 L 30 410 " * repeats
    n = min(repeats, 6000)
    clockwise = "M20 500h80v60h-80z"
    reverse = "M20 500v60h80v-60z"
    shapes = [
        ("evenodd", clockwise * n),  # completely cancelled
        ("evenodd", clockwise * (n + 1)),  # solid
        ("nonzero", (clockwise + reverse) * n),  # completely cancelled
        ("nonzero", clockwise * n + reverse),  # solid
    ]
    return f'<path d="{stroke}" stroke="#555" fill="none"/>' + "".join(
        f'<path transform="translate({i * 140} 0)" fill-rule="{rule}" d="{data}"/>'
        for i, (rule, data) in enumerate(shapes)
    )


def check_fixed(call, url, artwork=False):
    toc = call("toc", source="local-book", url=url)
    assert toc["fixedLayout"] and len(toc["chapters"]) == 2
    view = dict(width=600, height=800, scale=0, crop=False, x=0, y=0)

    def page(index, width, height):
        return call(
            "fixed_page",
            url=url,
            index=index,
            view={**view, "width": width, "height": height},
        )

    rasters = []
    for i, w in enumerate((600, 640)):
        result = page(i, w, 800)
        assert [link["spine"] for link in result["links"]] == [1 - i], result["links"]
        data = decompress(b64decode(result["raster"]))
        assert len(data) == w * 800 and min(data) < 100
        if artwork and not i:
            assert sum(v < 220 for v in data) > 45000
        rasters.append(sha256(data).digest())
    both = page(0, 1180, 720)
    assert (both["first"], both["last"]) == (0, 1)
    assert sorted(x["spine"] for x in both["links"]) == [0, 1]
    print("Fixed XHTML, SVG, both directions and spread passed", flush=True)
    return rasters


def check_prose(call, url, illustrated):
    chapters = call("toc", source="local-book", url=url)["chapters"]
    assert len(chapters) > 100, len(chapters)
    for index in (0, len(chapters) // 2, len(chapters) - 1):
        result = call("content", source="local-book", url=chapters[index]["url"])
        data = b64decode(result["bodyBase64"]).decode()
        assert "大海和远山。" in data and len(data.encode()) <= MIB
        if index == 0:
            assert "START" in data and bool(result["images"]) == illustrated
        if index == len(chapters) - 1:
            assert "FINISH" in data
    print(len(chapters), "sections, image state, first/middle/end passed", flush=True)


def check_stream_boundaries(worker, root):
    """Run the real PalmDOC decoder, including tags split across records and chunks."""
    for ext, version in (("mobi", 6), ("azw3", 8)):
        folder = root / f"stream-{ext}"
        inbox = folder / "inbox/books"
        inbox.mkdir(parents=True)
        path = inbox / f"window.{ext}"
        palm(path, version, 10 * MIB, True)
        raw = path.read_bytes()
        count = int.from_bytes(raw[76:78], "big")
        offsets = [
            int.from_bytes(raw[i : i + 4], "big") for i in range(78, 78 + 8 * count, 8)
        ] + [len(raw)]
        header = bytearray(raw[: offsets[1]])
        size = offsets[-3] - offsets[1]
        begin = b'<html><body><section id="start"><a href="#end">next</a><p>'
        # An image reference straddles both a Palm record and a compression chunk.
        tag = (
            b'<img recindex="00001">'
            if version == 6
            else b'<img src="kindle:embed:0001?mime=image/png"/>'
        )
        begin += b"x" * (256 * 1024 - 9 - len(begin)) + tag
        end = b'</p><p id="end"><a href="#start">back</a></p></section></body></html>'
        # No block boundaries for several MiB. Include multibyte characters
        # spanning a read, entity references, and an open ancestor with an ID.
        word = "群山🌄".encode()
        words, rest = divmod(size - len(begin) - len(end) - 5, len(word))
        body = word * (words // 2) + b"&amp;" + word * (words - words // 2)
        text = begin + body + b" " * rest + end
        assert len(text) == size
        # PalmDOC literal runs (one length byte, then up to eight raw bytes).
        pack_into(">H", header, offsets[0], 2)
        with path.open("wb") as out:
            out.write(header)
            for i in range(1, count):
                pack_into(">I", header, 78 + i * 8, out.tell())
                if i >= count - 2:
                    out.write(raw[offsets[i] : offsets[i + 1]])
                    continue
                record = text[(i - 1) * BLOCK : i * BLOCK]
                out.write(
                    b"".join(
                        bytes([len(record[j : j + 8])]) + record[j : j + 8]
                        for j in range(0, len(record), 8)
                    )
                )
            out.seek(0)
            out.write(header)
        state = folder / "state"
        result = request(
            [str(worker), str(state)], "import_local_books", inbox=str(inbox.parent)
        )
        assert result["result"]["added"] == 1, result
        with ZipFile(state / "books" / fingerprint(path) / "book.epub") as book:
            parts = [n for n in book.namelist() if n.endswith(".html")]
            assert len(parts) > 40
            html = b"".join(book.read(n) for n in parts)
            assert html.count(b'id="start"') == html.count(b'id="end"') == 1
            assert html.count(b"&amp;") == 1
            assert html.count(b'src="resource00000.png"') == 1
            assert f'href="{Path(parts[0]).name}#start"'.encode() in html
            assert f'href="{Path(parts[-1]).name}#end"'.encode() in html
            # Remove just the wrappers added at plain-text cuts.
            for n in parts:
                book.read(n).decode()
            joined = html.replace(
                b"</p></section></body></html><html><body><section><p>", b""
            )
            assert body in joined
        print(
            ext, "PalmDOC, cross-window links, embedded image and long paragraph passed"
        )


def check_absolute_links(worker, root):
    # A late filepos needs an anchor in a previously compressed window.
    # Only the replay with the complete offset table may be published.
    inbox = root / "inbox/books"
    inbox.mkdir(parents=True)
    path = inbox / "offset.mobi"
    palm(path, 6, 10 * MIB, True)
    raw = bytearray(path.read_bytes())
    offset = raw.index(b"START") - raw.index(b"<html>")
    link = f'<p><a filepos="{offset:010}">return</a></p>'.encode()
    end = raw.rindex(b"<p>FINISH")
    assert not raw[end - len(link) : end].strip()
    raw[end - len(link) : end] = link
    path.write_bytes(raw)
    state = root / "state"
    result = request(
        [str(worker), str(state)], "import_local_books", inbox=str(inbox.parent)
    )
    assert result["result"]["added"] == 1, result
    with ZipFile(state / "books" / fingerprint(path) / "book.epub") as book:
        parts = [n for n in book.namelist() if n.endswith(".html")]
        assert len(parts) > 40
        assert f'<a id="{offset:010}"></a>START'.encode() in book.read(parts[0])
        target = f"{Path(parts[0]).name}#{offset:010}"
        assert f'href="{target}">return</a>'.encode() in book.read(parts[-1])
        assert book.testzip() is None
    print("MOBI absolute link back to first section passed")


def check_converted_members(worker, root):
    # Feed controlled converter output to the real worker. Both members
    # need an offset scan and a second, CRC-checked reading pass. Never replace the built helper.
    copy2(worker, root / "kindle-worker")
    helper = root / "kindle-mobi"
    helper.write_text('#!/bin/sh\ncp "$(dirname "$0")/source.epub" "${4%.*}.epub"\n')
    helper.chmod(0o700)
    inbox = root / "converted/books"
    inbox.mkdir(parents=True)
    original = inbox / "two.azw3"
    palm(original, 8, 2 * MIB)
    converted = root / "source.epub"
    with ZipFile(converted, "w") as z:
        z.writestr("mimetype", "application/epub+zip")
        z.writestr(
            "META-INF/container.xml",
            '<container><rootfiles><rootfile full-path="OEBPS/content.opf"/></rootfiles></container>',
        )
        z.writestr(
            "OEBPS/content.opf",
            """<package xmlns="http://www.idpf.org/2007/opf" version="3.0">
            <metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>Two</dc:title></metadata>
            <manifest><item id="a" href="a.html" media-type="application/xhtml+xml"/>
            <item id="b" href="b.html" media-type="application/xhtml+xml"/></manifest>
            <spine><itemref idref="a"/><itemref idref="b"/></spine></package>""",
        )
        for name in ("a", "b"):
            paragraph = "<p>" + (name + "测试句。") * 100 + "</p>"
            html = (
                '<html><body><section id="start"><a href="#end">末尾</a>'
                + paragraph * 9000
                + '<p id="end"><a href="#start">开头</a></p></section></body></html>'
            )
            z.writestr(f"OEBPS/{name}.html", html, compress_type=ZIP_DEFLATED)

    for good in (True, False):
        state = root / ("valid" if good else "broken")
        if not good:
            # Flip a bit in the last central-directory CRC. A reread must
            # never turn off verification or publish the first chapter alone.
            data = bytearray(converted.read_bytes())
            data[data.rindex(b"PK\x01\x02") + 16] ^= 1
            converted.write_bytes(data)
        result = request(
            [str(root / "kindle-worker"), str(state)],
            "import_local_books",
            inbox=str(inbox.parent),
        )
        assert result["result"]["added" if good else "failed"] == 1, result
        book = state / "books" / fingerprint(original)
        assert book.exists() == good and not (state / "books/.importing").exists()
        if good:
            with ZipFile(book / "book.epub") as z:
                for name in ("a", "b"):
                    parts = [
                        n for n in z.namelist() if n.startswith(f"OEBPS/{name}-kl-")
                    ]
                    assert len(parts) > 40
                    text = "".join(z.read(n).decode() for n in parts)
                    assert text.count(name + "测试句。") == 900000
                    assert text.count('id="start"') == 1
                    assert f'href="{Path(parts[-1]).name}#end"' in text
                    assert f'href="{Path(parts[0]).name}#start"' in text
                    assert text.count("</section></body></html>") == len(parts)
    print("Multiple HTML members, full text and failed CRC rollback passed")


def check_conversion_recovery(worker, root):
    # Only replace the test copy's helper. Simulate a bad first result,
    # including a partial output and a damaged temporary PalmDB, then let
    # the real helper convert the rebuilt file on the second attempt.
    root.mkdir()
    copy2(worker, root / "kindle-worker")
    copy2(worker.with_name("kindle-mobi"), root / "real")
    inbox = root / "inbox/books"
    inbox.mkdir(parents=True)
    original = inbox / "test.azw3"
    count = palm(original, 8, 36 * MIB, True, 2 * MIB)
    digest = fingerprint(original)
    helper = root / "kindle-mobi"
    calls = root / "calls"
    # Reproduce both sequences seen on PW6 as well as isolated errors.
    # A different error on the second attempt must not reset the retry budget.
    actions = {
        "record": 'echo damaged > "$4"\nexit 3',
        "unsupported": "exit 6",
        "write": "exit 14",
        "real": 'exec ./real "$@"',
    }
    for kind in ("checksum", "utf8", "zeros"):
        bad = root / f"{kind}.epub"
        with ZipFile(bad, "w") as z:
            html = b"<html><body><p>" + b"x" * (9 * MIB) + b"</p></body></html>"
            if kind == "utf8":
                html = html.replace(b"x", b"\xff", 1)
            elif kind == "zeros":
                # Split 32 zeros across the rolling reader's first two reads.
                edge = MIB + 4
                html = html[: edge - 16] + bytes(32) + html[edge + 16 :]
            z.writestr("test.html", html, compress_type=ZIP_DEFLATED)
        if kind == "checksum":
            data = bytearray(bad.read_bytes())
            data[data.rindex(b"PK\x01\x02") + 16] ^= 1
            bad.write_bytes(data)
        actions[kind] = f'cp {bad.name} "$out"\nexit 0'
    for first, second in (
        ("record", "real"),
        ("checksum", "real"),
        ("utf8", "real"),
        ("zeros", "real"),
        ("utf8", "utf8"),
        ("zeros", "record"),
        ("record", "checksum"),
        ("unsupported", None),
        ("write", None),
    ):
        fault = f"{first}-{second}" if second else first
        calls.unlink(missing_ok=True)
        state = root / fault
        retry = actions[second] if second else "exit 1"
        helper.write_text(
            '#!/bin/sh\nset -eu\ncd "$(dirname "$0")"\n'
            'test "${4##*/}" = compact.mobi\n'
            'out="${4%.*}.epub"\ntest ! -e "$out"\n'
            f"if test -f calls; then\necho retry >> calls\n{retry}\nfi\n"
            'echo fault >> calls\necho partial > "$out"\n' + actions[first] + "\n"
        )
        helper.chmod(0o700)
        result = request(
            [str(root / "kindle-worker"), str(state)],
            "import_local_books",
            inbox=str(inbox.parent),
        )["result"]
        accepted = second == "real"
        attempts = 2 if second else 1
        assert len(calls.read_text().splitlines()) == attempts, fault
        assert result["added" if accepted else "failed"] == 1, (fault, result)
        book = state / "books" / digest
        assert book.exists() == accepted and not (state / "books/.importing").exists()
        if accepted:
            assert not any(book.glob("compact.*"))
            assert fingerprint(book / "original.azw3") == digest
            with ZipFile(book / "book.epub") as z:
                assert (
                    sum(
                        z.read(n).count("大海和远山。".encode())
                        for n in z.namelist()
                        if n.endswith(".html")
                    )
                    == count
                )
                assert any(
                    z.read(n) == image(128, 192, 2 * MIB)
                    for n in z.namelist()
                    if n.endswith(".png")
                )
        print(
            f"{fault}: {attempts} attempts, {'recovered' if accepted else 'rolled back'}"
        )


def verify(worker, root, maximum=False):
    state = root / "state"
    books = root / "inbox/books"
    books.mkdir(parents=True)

    def call(op, **fields):
        result = request([str(worker), str(state)], op, **fields)
        assert result["ok"], (op, result.get("error"))
        return result["result"]

    def install(path, accepted=True):
        digest = fingerprint(path)
        result = call("import_local_books", inbox=str(books.parent))
        assert result["added" if accepted else "failed"] == 1, result
        directory = state / "books" / digest
        assert directory.exists() == accepted
        assert not (state / "books/.importing").exists()
        path.unlink()
        return "local://" + digest, directory

    old_limit = 64 * MIB + len(image(128, 192)) - 32
    cases = [
        (6, "mobi", 36 * MIB, True),
        (8, "azw3", 40 * MIB, True),
        (6, "mobi", old_limit, True),
        (8, "azw3", old_limit, True),
        (6, "mobi", old_limit + 1, True),
        (8, "azw3", old_limit + 1, True),
        (8, "azw3", 96 * MIB, False),
    ]
    if maximum:
        # PalmDB record table and header leave just under 256 MiB of text.
        cases.append((8, "azw3", 256 * MIB, False))
    for version, ext, size, illustrated in cases:
        path = books / ("novel." + ext)
        count = palm(path, version, size, illustrated)
        url, directory = install(path)
        check_prose(call, url, illustrated)
        assert fingerprint(directory / ("original." + ext)) == directory.name
        assert not any(directory.glob("compact.*"))
        with ZipFile(directory / "book.epub") as z:
            if illustrated:
                assert any(
                    z.read(name) == image(128, 192)
                    for name in z.namelist()
                    if name.endswith(".png")
                )
            content = [name for name in z.namelist() if name.endswith(".html")]
            assert all(z.getinfo(name).file_size <= MIB for name in content)
            assert (
                sum(z.read(name).count("大海和远山。".encode()) for name in content)
                == count
            )
        print(ext, size, "bytes and all", count, "sentences preserved")
    # Extra non-text data still counts against the separate metadata budget.
    palm(path, 8, 10 * MIB)
    with path.open("r+b") as f:
        f.truncate(75 * MIB)
    install(path, False)
    # The declared raw length alone exceeds the decoder limit. No book
    # or intermediate file should be published, even for a small input.
    palm(path, 8, 10 * MIB)
    with path.open("r+b") as f:
        f.seek(78)
        first = int.from_bytes(f.read(4), "big")
        f.seek(first + 4)
        f.write((256 * MIB).to_bytes(4, "big"))
    install(path, False)
    # A book beyond the old limit must never fall back to building a
    # whole-document DOM when its character encoding precludes streaming.
    palm(path, 8, 68 * MIB)
    with path.open("r+b") as f:
        f.seek(78)
        first = int.from_bytes(f.read(4), "big")
        f.seek(first + 28)
        f.write((1252).to_bytes(4, "big"))
    install(path, False)
    # A permanently corrupt conversion must fail without publishing a
    # truncated reading copy, even when the zero block is valid UTF-8.
    palm(path, 8, 10 * MIB)
    with path.open("r+b") as f:
        f.seek(5 * MIB)
        f.write(bytes(32))
    install(path, False)
    path = books / "test.epub"
    fixed(path, 2048, 2048)
    url, _ = install(path)
    reference = check_fixed(call, url)
    fixed(path, 16 * MIB, 16 * MIB)
    url, directory = install(path)
    assert check_fixed(call, url) == reference
    assert fingerprint(directory / "book.epub") == directory.name
    for sizes in [(16 * MIB + 1, 2048), (2048, 16 * MIB + 1)]:
        fixed(path, *sizes)
        install(path, False)
    fixed(path, 3 * MIB, 2 * MIB, artwork=True)
    url, _ = install(path)
    check_fixed(call, url, artwork=True)
    fixed(path, 2048, 2048, extra_svg=retraced_paths(2))
    url, _ = install(path)
    reference = check_fixed(call, url)
    fixed(path, 2048, 2 * MIB, extra_svg=retraced_paths(65536))
    url, _ = install(path)
    assert check_fixed(call, url) == reference
    assert len(call("shelf")) == len(cases) + 5  # successful PalmDB and fixed-layout imports
    print("65,536 retraces, even-odd and nonzero winding pixel match passed")
    print("16 MiB pixel match, inline PNG, long SVG path, overflow and rollback passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument("--maximum", action="store_true", help="also import a 256 MiB AZW3")
    args = parser.parse_args()
    with TemporaryDirectory() as temp:
        verify(args.worker.resolve(), Path(temp), args.maximum)
        check_stream_boundaries(args.worker.resolve(), Path(temp))
        check_absolute_links(args.worker.resolve(), Path(temp) / "offset")
        check_converted_members(args.worker.resolve(), Path(temp))
        check_conversion_recovery(args.worker.resolve(), Path(temp) / "recovery")
