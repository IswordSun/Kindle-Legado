"""Synthetic PalmDBs with real INDX/TAGX records and non-aligned FDST flows."""

from pathlib import Path
from struct import pack, pack_into
from tempfile import TemporaryDirectory
from zipfile import ZipFile
import argparse
import re
import resource
import signal
import subprocess

from large_layout_replay import BLOCK, MIB


def varint(value):
    encoded = bytes([128 | (value & 127)])
    while value >= 128:
        value >>= 7
        encoded = bytes([value & 127]) + encoded
    return encoded


def index(tags, entries, strings=b""):
    """One metadata record, one data record with IDXT, optional CNCX strings."""

    def record(kind, count, data, offsets):
        header = bytearray(192)
        pack_into(
            ">4s9I",
            header,
            0,
            b"INDX",
            192,
            0,
            kind,
            0 if kind else 2,
            192 + len(data),
            len(offsets),
            0xFFFFFFFF if kind else 65001,
            0xFFFFFFFF,
            count,
        )
        if not kind and strings:
            pack_into(">I", header, 52, 1)
        return header + data + b"IDXT" + b"".join(pack(">H", n) for n in offsets)

    table = b"".join(
        bytes([tag, width, 1 << i, 0]) for i, (tag, width) in enumerate(tags)
    )
    table += bytes([0, 0, 0, 1])
    tagx = b"TAGX" + pack(">II", len(table) + 12, 1) + table
    content = bytearray()
    offsets = []
    for label, values in entries:
        offsets.append(192 + len(content))
        key = bytes([len(label)]) + label
        content.extend(key + bytes([(1 << len(tags)) - 1]))
        for value in values:
            content.extend(varint(value))
    meta = record(
        0, len(entries), tagx + key + pack(">H", len(entries)), [192 + len(tagx)]
    )
    return [meta, record(1, 0, content, offsets)] + ([strings] if strings else [])


LINK_START = b'<html><body><p>BEGIN</p><a filepos="0000000000">forward</a>'
LINK_END = b'<p>END</p><a filepos="0000000015">return</a></body></html>'
INDEXED = (
    "skeleton",
    "giant",
    "giant-reordered",
    "posfid",
    "padded",
    "illustrated",
    "stylesheet",
    "vector",
    "reordered",
    "bad-target",
    "bad-span",
    "bad-insert",
)
MANY_FLOWS = ("styles", "illustrated")
LARGE_FLOW = ("stylesheet", "vector", "flat")


def posfid(index):
    digits = b"0123456789ABCDEFGHIJKLMNOPQRSTUV"
    return bytes(digits[(index >> n) & 31] for n in (15, 10, 5, 0))


def extra_flows(size):
    # Include base-32 flow identifiers 000A and 0010, and a CSS -> SVG link.
    pad = b"x" * (size // 64)
    for i in range(3, 35):
        if i % 2:
            yield (
                b"text/css",
                b'p{background:url("kindle:flow:0002?mime=image/svg+xml")}/*'
                + pad
                + b"*/",
            )
        else:
            yield b"image/svg+xml", b"<svg><desc>" + pad + b"</desc></svg>"


def large_flow(size, mode):
    # Split both the URL prefix and the MIME suffix at different block
    # boundaries. Repeated links in the same rule/tag must all resolve.
    window = 256 * 1024
    if mode != "vector":
        data = bytearray(b'p{background:url("kindle:flow:0002?mime=image/svg+xml");/*')
        link = b'*/background:url("kindle:flow:0002?mime=image/svg+xml");/*'
        end = b"*/}"
    else:
        data = bytearray(b'<svg><title>Icon</title><image data-points="')
        link = b'" href="kindle:flow:0001?mime=text/css" xlink:href="kindle:flow:0001?mime=text/css"/><image data-points="'
        end = b'" href="kindle:pos:fid:0001:off:0000000001"/></svg>'
    if mode == "flat":
        # No SKEL index. Cut at successive bytes around url(...), then
        # split a UTF-8 character across a four-byte final block.
        length = size - 2 * MIB + 4
        offsets = range(-2, min(38, length // window - 3))
        end = b"*/}/*" + "灯".encode() + b"*/"
    else:
        length = size - MIB - 17
        offsets = (1, 5, 10, 21, 28, 34, 0)
    for i, delta in enumerate(offsets, 1):
        start = i * window - link.index(b"kindle:") - delta
        data.extend(b"x" * (start - len(data)))
        data.extend(link)
    # Keep the opening delimiter several MiB away from the last reference.
    data.extend(b"y" * (length - len(data) - len(end)))
    data.extend(end)
    return bytes(data)


def make_book(path, size, mode, invalid=False):
    version = 6 if mode == "links" else 8
    info = bytearray(288)
    info[280:] = b"TestBook"
    info[40:80] = b"\xff" * 40
    for field in (108, 168, 192, 200, 208, 224, 244, 248, 252, 260):
        pack_into(">I", info, field, 0xFFFFFFFF)
    pack_into(">4s5I", info, 16, b"MOBI", 264, 2, 65001, 54321, version)
    text = bytearray()
    css = b"p { color: #222 }"
    svg = b'<svg xmlns="http://www.w3.org/2000/svg"><title>Icon</title></svg>'
    if mode in LARGE_FLOW:
        if mode != "vector":
            css = large_flow(size, mode)
        else:
            svg = large_flow(size, mode)
        size = 2 * MIB if mode == "flat" else MIB // 2
    head = (
        b'<html><head><link href="kindle:flow:0001?mime=text/css"/></head>'
        b'<body><img src="kindle:flow:0002?mime=image/svg+xml"/>'
    )
    assets = list(extra_flows(size)) if mode in MANY_FLOWS else []
    if assets:
        head += b"".join(
            b'<a href="kindle:flow:%s?mime=%s">asset</a>' % (posfid(i), mime)
            for i, (mime, _) in enumerate(assets, 3)
        )
        size //= 2
    phrase = "深山一盏灯。".encode()
    records = []
    if version == 6:
        start = LINK_START
        end = LINK_END
        text.extend(
            start + phrase * ((size - len(start) - len(end)) // len(phrase)) + end
        )
        target = text.index(b"END")
        text = text.replace(b"0000000000", b"%010d" % target)
        records = index(
            [(1, 1), (3, 1), (4, 1)],
            [(b"0", (15, 0, 0)), (b"1", (target, 6, 0))],
            b"\x85Start\x84Last",
        )
    elif mode in INDEXED:
        skel, frag = [], []
        giant = mode in ("giant", "giant-reordered")
        sections = 2 if giant else size // (128 * 1024)
        stride = {"reordered": 3, "giant": 3, "giant-reordered": 5}.get(mode, 2)
        for i in range(sections):
            if mode in ("padded", "illustrated"):
                text.extend(b"!" * (2 * BLOCK + 3 if i % 50 == 0 else i % 7))
            pos = len(text) - int(mode == "bad-span" and i == 1)
            body = b"<p>SECTION%04d " % i + phrase * 7200 + b"</p>"
            if giant and i == 0:
                body += b"<p>" + phrase * ((size - MIB) // len(phrase)) + b"</p>"
            if mode != "skeleton":
                # The destination's offset is relative to the original fragment,
                # even if earlier links were replaced with shorter EPUB URLs.
                target = sections - 1 - i
                if mode == "bad-target" and i == sections - 1:
                    target = sections
                body = (
                    b' <span id="s%04d"></span>' % i
                    + body
                    + b'<a href="kindle:pos:fid:%s:off:0000000001">jump</a>'
                    % posfid(stride * target + (2 if giant else 1))
                )
            template = head + b"</body></html>"
            # Exercise links into a second fragment with a nonzero offset.
            chunks = [body] if mode == "skeleton" else [b"<h2>%04d</h2>" % i, body]
            if mode == "reordered":
                chunks.append(b"<br/>")
            if giant:
                chunks.append(b' <span id="late%d" aid="drop"></span>' % i)
            if mode == "giant-reordered":
                if i == 0:
                    # The destination begins in a long paragraph. A literal
                    # id= in text after a window boundary is not an anchor.
                    chunks[-1] = (
                        b" <p>" + b"x" * (256 * 1024) + b' id="literal"</p>' + chunks[-1]
                    )
                chunks.extend([b"<i>b</i>", b"<b>a</b>"])
            text.extend(template)
            skel.append((b"SKEL%010d" % i, (len(chunks), pos, len(template))))
            offset = 0
            for number, chunk in enumerate(chunks):
                at = len(head) + offset
                if mode == "giant-reordered" and number >= 3:
                    at = len(head)
                if mode == "reordered" and number == 1:
                    # Insert before the first fragment, sometimes at the
                    # exact same position. The third must still land last.
                    at = head.index(b"<img") if i % 2 else len(head)
                if mode == "bad-insert" and i == 1 and number == 1:
                    at += len(template)
                label = b"%010d" % (pos + at)
                frag.append((label, (0, i, len(frag), offset, len(chunk))))
                text.extend(chunk)
                offset += len(chunk)
        if mode in ("padded", "illustrated"):
            text.extend(b"!" * (BLOCK + 7))
        records = index([(2, 1), (3, 1), (4, 1), (6, 2)], frag, b"\x83aid")
        records.extend(index([(1, 1), (6, 2)], skel))
        if mode != "skeleton":
            records.extend(
                index(
                    [(3, 1), (4, 1), (6, 2)],
                    [
                        (b"0", (0, 0, 1, 1)),
                        (b"1", (6, 0, stride * (sections - 1) + 1, 1)),
                    ],
                    b"\x85Start\x84Last",
                )
            )
    elif mode == "nested":
        # Each paragraph fits, but serializing the parent div in one piece
        # would exceed the chapter limit even below the 8 MiB DOM budget.
        block = b"<p>" + phrase * 4096 + b"</p>"
        count, remaining = divmod(size // len(phrase), 4096)
        text.extend(head + b'<div id="opening">BEGIN' + block * count)
        text.extend(
            phrase * remaining + b'<a href="#opening">END</a></div></body></html>'
        )
    else:
        text.extend(
            head
            + b"<p>BEGIN</p>"
            + phrase * (size // len(phrase))
            + b"<p>END</p></body></html>"
        )
    if version == 8:
        gap = b"!" * (BLOCK + 5) if mode in MANY_FLOWS else b""
        text[:0] = gap
        bounds = [(len(gap), len(text))]
        flows = [css, svg, *(data for _, data in assets)]
        for flow in flows:
            text.extend(gap)
            start = len(text)
            text.extend(flow)
            bounds.append((start - int(invalid), len(text)))
        text.extend(gap)
        records.append(
            b"FDST"
            + pack(">II", 12, len(bounds))
            + b"".join(pack(">II", *pair) for pair in bounds)
        )
    count = (len(text) + BLOCK - 1) // BLOCK
    pack_into(">HHIHH", info, 0, 1, 0, len(text), count, BLOCK)
    pack_into(">4I", info, 80, count + 1, 280, 8, 9)
    pack_into(">I", info, 104, version)
    if version == 6:
        pack_into(">HH", info, 192, 1, count)
        pack_into(">I", info, 244, count + 1)
    else:
        pack_into(">II", info, 192, count + len(records), len(bounds))
        if mode in INDEXED:
            pack_into(">II", info, 248, count + 1, count + 4)
            if mode != "skeleton":
                pack_into(">I", info, 244, count + 6)
    header = bytearray(78)
    header[:4] = b"Test"
    header[60:68] = b"BOOKMOBI"
    parts = (
        [info]
        + [text[i : i + BLOCK] for i in range(0, len(text), BLOCK)]
        + records
        + [b"\xe9\x8e\r\n"]
    )
    pack_into(">H", header, 76, len(parts))
    offset = 80 + 8 * len(parts)
    with path.open("wb") as f:
        f.write(header)
        for i, part in enumerate(parts):
            f.write(pack(">II", offset, i * 2))
            offset += len(part)
        f.write(b"\0\0")
        f.writelines(parts)


def verify_archive(book, mode, size):
    assert book.testzip() is None
    parts = [name for name in book.namelist() if name.endswith(".html")]
    assert len(parts) > 1
    first, last = book.read(parts[0]), book.read(parts[-1])
    if mode in ("giant", "giant-reordered"):
        phrase = "深山一盏灯。".encode()
        count = 0
        jumps = []
        for name in parts:
            data = book.read(name)
            data.decode()
            assert b"kindle:" not in data and b' aid="drop"' not in data
            count += data.count(phrase)
            jumps.extend(re.findall(rb'href="([^"]+)">jump</a>', data))
        assert count == 14400 + (size - MIB) // len(phrase)
        assert b"SECTION0000" in first and b"SECTION0001" in last
        if mode == "giant-reordered":
            for data in (first, last):
                assert b"<b>a</b><i>b</i><h2>" in data
        # The helper emits one HTML per skeleton. Normalization then
        # subdivides the giant member and redirects incoming links.
        penultimate = book.read(parts[-2])
        assert b'id="late0"' in penultimate and b'id="late1"' in last
        # A long final paragraph may separate the outgoing link and
        # incoming anchor into two distinct reading sections.
        assert jumps == [
            Path(parts[-1]).name.encode() + b"#late1",
            Path(parts[-2]).name.encode() + b"#late0",
        ], jumps
        assert b'src="' + Path(parts[0]).name.encode() + b'#s0000"' in book.read(
            "OEBPS/resource00000.ncx"
        )
        return
    if mode in LARGE_FLOW:
        data = large_flow(size, mode)
        if mode != "vector":
            expected = data.replace(
                b'"kindle:flow:0002?mime=image/svg+xml"', b"flow00002.svg"
            )
            assert book.read("OEBPS/flow00001.css") == expected
        else:
            expected = data.replace(b"kindle:flow:0001?mime=text/css", b"flow00001.css")
            expected = expected.replace(
                b"kindle:pos:fid:0001:off:0000000001", b"part00000.html#s0000"
            )
            assert book.read("OEBPS/flow00002.svg") == expected
        size = 2 * MIB if mode == "flat" else MIB // 2
    if mode in MANY_FLOWS:
        for i, (mime, source) in enumerate(extra_flows(size), 3):
            name = "flow%05d.%s" % (i, "svg" if mime.startswith(b"image") else "css")
            assert name.encode() in first, name
            assert book.read("OEBPS/" + name) == source.replace(
                b'"kindle:flow:0002?mime=image/svg+xml"', b"flow00002.svg"
            )
        size //= 2
    phrase = "深山一盏灯。".encode()
    occurrences = 0
    for i, name in enumerate(parts):
        data = book.read(name)
        assert len(data) <= MIB
        data.decode()
        assert b"\x00" not in data and b"kindle:flow:" not in data and b"!" not in data
        occurrences += data.count(phrase)
        if mode in INDEXED:
            assert b"SECTION%04d " % i in data
            assert data.count(phrase) == 7200
            if mode != "skeleton":
                target = len(parts) - 1 - i
                heading = data.index(b"<h2>%04d</h2>" % i)
                if mode == "reordered":
                    assert data.index(b"<span") < heading
                    assert data.endswith(b"</h2><br/></body></html>")
                else:
                    assert heading < data.index(b"<span")
                assert b'id="s%04d"' % i in data
                assert b'href="part%05d.html#s%04d"' % (target, target) in data
    if mode in INDEXED and mode != "skeleton":
        ncx = book.read("OEBPS/resource00000.ncx")
        for i in (0, len(parts) - 1):
            assert b'src="part%05d.html#s%04d"' % (i, i) in ncx
    if mode in INDEXED:
        assert len(parts) == size // (128 * 1024)
    else:
        assert b"BEGIN" in first and b"END" in last
        assert occurrences == (
            size - (len(LINK_START + LINK_END) if mode == "links" else 0)
        ) // len(phrase)
    if mode == "nested":
        assert b'id="opening"' in first and b'id="opening"' not in last
        assert b'href="' + Path(parts[0]).name.encode() + b'#opening"' in last
    if mode == "links":
        toc = book.read("OEBPS/resource00000.ncx")
        for source, target, label, marker in [
            (first, parts[-1], b"forward", b"END"),
            (last, parts[0], b"return", b"BEGIN"),
        ]:
            anchor = re.search(rb'<a id="(\d+)"></a>' + marker, book.read(target))
            assert anchor
            dest = Path(target).name.encode() + b"#" + anchor[1]
            assert b'href="' + dest + b'">' + label in source
            assert b'src="' + dest + b'"' in toc
    else:
        assert b'href="flow00001.css"' in first
        assert b'src="flow00002.svg"' in first
        if mode not in ("stylesheet", "flat"):
            assert book.read("OEBPS/flow00001.css") == b"p { color: #222 }"
        assert b"<title>Icon</title>" in book.read("OEBPS/flow00002.svg")


def check_spool_failure(worker, source, output):
    # A failed write must not leave either a spool or a partial EPUB.
    def limit():
        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
        resource.setrlimit(resource.RLIMIT_FSIZE, (512, 512))

    output.mkdir()
    proc = subprocess.run(
        [worker.with_name("kindle-mobi"), "-e", "-o", output, source],
        preexec_fn=limit,
        capture_output=True,
        timeout=30,
    )
    assert proc.returncode == 14, (proc.returncode, proc.stderr)  # MOBI_WRITE_FAILED
    assert not list(output.iterdir())


def check_late_link_failure(worker, source, output):
    # Fail while writing the last SVG block, after adding the markup to
    # the ZIP. Preserve an earlier reading copy with the same basename.
    output.mkdir()
    command = [worker.with_name("kindle-mobi"), "-e", "-o", output, source]
    book = output / source.with_suffix(".epub").name
    book.write_bytes(b"previous")
    subprocess.run(command, check=True, capture_output=True, timeout=30)
    with ZipFile(book) as archive:
        assert archive.testzip() is None
    previous = book.read_bytes()
    data = bytearray(source.read_bytes())
    prefix = b"kindle:pos:fid:"
    start = data.rindex(prefix + b"0001:off") + len(prefix)
    data[start : start + 4] = b"VVVV"
    source.write_bytes(data)
    proc = subprocess.run(command, capture_output=True, timeout=30)
    assert proc.returncode == 3, (proc.returncode, proc.stderr)  # MOBI_DATA_CORRUPT
    assert list(output.iterdir()) == [book] and book.read_bytes() == previous


def run(worker, root, size):
    from large_mobi_replay import fingerprint
    from source_replay import request

    cases = [
        (mode, size)
        for mode in (
            "links",
            "flows",
            "styles",
            "flat",
            *INDEXED,
            "overlap",
            "bad-index",
            "bad-vector",
        )
    ]
    cases.extend(
        (mode, 4 * MIB)
        for mode in (
            "nested",
            "padded",
            "illustrated",
            "reordered",
            "stylesheet",
            "vector",
        )
    )
    for mode, length in cases:
        folder = root / f"{mode}-{length}"
        inbox = folder / "inbox" / "books"
        inbox.mkdir(parents=True)
        state = folder / "state"
        path = inbox / ("sample.mobi" if mode == "links" else "sample.azw3")
        invalid = mode in (
            "overlap",
            "bad-index",
            "bad-vector",
            "bad-target",
            "bad-span",
            "bad-insert",
        )
        fixture = {"bad-index": "skeleton", "bad-vector": "vector"}.get(mode, mode)
        make_book(
            path,
            10 * MIB if invalid else length,
            fixture,
            mode == "overlap",
        )
        if mode == "bad-index":
            data = bytearray(path.read_bytes())
            start = data.index(b"INDX")
            data[start : start + 4] = b"FAIL"
            path.write_bytes(data)
        if mode == "bad-vector":
            check_late_link_failure(worker, path, folder / "existing")
        if length > 8 * MIB and mode in ("styles", "padded", "flat"):
            check_spool_failure(worker, path, folder / "full")
        target = state / "books" / fingerprint(path)
        result = request(
            [str(worker), str(state)], "import_local_books", inbox=str(inbox.parent)
        )["result"]
        assert not (state / "books" / ".importing").exists()
        if invalid:
            assert result["failed"] == 1 and not target.exists(), result
        else:
            assert result["added"] == 1, result
            assert not list(target.glob("*.skel-*"))
            assert not list(target.glob("*.epub-*"))
            with ZipFile(target / "book.epub") as book:
                verify_archive(book, mode, length)
        print(folder.name, "passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument(
        "--large",
        action="store_true",
        help="exercise large inputs above the former 64 MiB limit",
    )
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        run(args.worker.resolve(), Path(tmp), (80 if args.large else 10) * MIB)
