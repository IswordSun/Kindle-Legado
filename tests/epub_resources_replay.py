"""Replay linked CSS and external notes in single reads and batched scans."""
from argparse import ArgumentParser
from base64 import b64decode
from hashlib import sha256
import json
from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory
from time import monotonic
from zipfile import ZIP_DEFLATED, ZIP_STORED, ZipFile

from epub_footnotes_replay import xhtml
from source_replay import request


STYLE = "p { font-weight: bold; }"


def make_book(path, count, *, missing_ids=False):
    with ZipFile(path, "w", compression=ZIP_DEFLATED) as book:
        book.writestr("mimetype", "application/epub+zip", ZIP_STORED)
        book.writestr("META-INF/container.xml", """
          <container xmlns="urn:oasis:names:tc:opendocument:xmlns:container" version="1.0">
          <rootfiles><rootfile full-path="OPS/book.opf" media-type="application/oebps-package+xml"/></rootfiles>
          </container>""")
        items, spine = [], []
        for i in range(count):
            items.append(f'<item id="c{i}" href="text/{i}.xhtml" media-type="application/xhtml+xml"/>')
            spine.append(f'<itemref idref="c{i}"/>')
            html = xhtml(f'<p>远航第{i}节。<a epub:type="noteref" href="../notes.xhtml#n">[1]</a>'
                         '<a epub:type="noteref" href="../other.xhtml#n">[2]</a>'
                         '<a epub:type="noteref" href="../private.xhtml#n">[3]</a></p>')
            html = html.replace('</head>', '<link rel="stylesheet" href="../book%20style.css"/>'
                                '<link rel="stylesheet" href="../other.css"/>'
                                '<link rel="stylesheet" href="../private.css"/></head>')
            book.writestr(f"OPS/text/{i}.xhtml", html)
        manifest = f"""
          <package xmlns="http://www.idpf.org/2007/opf" xmlns:dc="http://purl.org/dc/elements/1.1/"
                   version="3.0" unique-identifier="id">
          <metadata><dc:title>航海日志</dc:title><dc:identifier id="id">urn:test:sea</dc:identifier>
          <dc:language>zh</dc:language></metadata>
          <manifest><item id="css" href="book%20style.css" media-type="text/css"/>
          <item id="notes" href="notes.xhtml" media-type="application/xhtml+xml"/>
          <item id="wrong1" href="other.xhtml" media-type="text/plain"/>
          <item id="wrong2" href="other.css" media-type="text/plain"/>
          {''.join(items)}</manifest><spine>{''.join(spine)}</spine></package>"""
        if missing_ids:
            manifest = manifest.replace('id="css" ', '').replace('id="notes" ', '')
        book.writestr("OPS/book.opf", manifest)
        book.writestr("OPS/book style.css", STYLE)
        book.writestr("OPS/notes.xhtml", xhtml('<aside epub:type="footnote" id="n">海图注解</aside>'))
        for extra in ("other", "private"):
            book.writestr(f"OPS/{extra}.css", "p { display: none; }")
            book.writestr(f"OPS/{extra}.xhtml", xhtml('<aside epub:type="footnote" id="n">错误</aside>'))


def scan_request(url, count):
    return dict(op="scan_cached", source="local-book", urls=[f"{url}/{i}" for i in range(count)])


def check_chapter(result, i):
    assert f"远航第{i}节。" in b64decode(result["bodyBase64"]).decode()
    assert result["publisherCss"].strip() == STYLE, result["publisherCss"]
    note, = result["epubNotes"]
    assert note["target"] == "../notes.xhtml#n" and "海图注解" in note["text"], note


def check_frames(output, count):
    *frames, summary = [json.loads(line) for line in output.splitlines()]
    assert len(frames) == count and summary["result"] == {"scanned": count}, summary
    for i, frame in enumerate(frames):
        assert frame["ok"], frame
        check_chapter(frame["result"], i)


def verify(worker, root, count, *, missing_ids=False):
    state = root / "state"
    command = [str(worker.resolve()), str(state)]
    path = root / "inbox/books/sea.epub"
    path.parent.mkdir(parents=True)
    make_book(path, count, missing_ids=missing_ids)
    key = sha256(path.read_bytes()).hexdigest()
    url = "local://" + key
    added = request(command, "import_local_books", inbox=str(path.parents[1]))
    assert added["result"]["added"] == 1, added
    index = state / "books" / key / "epub.json"
    saved = json.loads(index.read_bytes())
    assert saved["reading_resources"]["css"] == ["OPS/book style.css"]
    assert "OPS/notes.xhtml" in saved["reading_resources"]["xhtml"]
    for legacy in (False, True):
        if legacy:
            del saved["reading_resources"]
            index.write_text(json.dumps(saved, ensure_ascii=False))
        chapter = request(command, "content", source="local-book", url=f"{url}/{count - 1}")["result"]
        check_chapter(chapter, count - 1)
        start = monotonic()
        output = run(command, input=json.dumps(scan_request(url, count)).encode(), capture_output=True,
                     check=True, timeout=60).stdout
        elapsed = monotonic() - start
        check_frames(output, count)
        if not legacy:
            original = output
            last = chapter
        else:
            assert output == original and chapter == last
        print(f"legacy={legacy} missing_ids={missing_ids} chapters={count} "
              f"scan={elapsed:.3f}s sha256={sha256(output).hexdigest()}")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument("--chapters", type=int, default=128)
    args = parser.parse_args()
    assert 1 <= args.chapters <= 512
    with TemporaryDirectory() as tmp:
        verify(args.worker, Path(tmp) / "standard", args.chapters)
        verify(args.worker, Path(tmp) / "no-id", 2, missing_ids=True)
