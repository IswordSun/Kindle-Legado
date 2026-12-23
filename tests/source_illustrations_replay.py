"""Replay a two-page illustrated serial. Use the same chapter for download and offline reading."""
import argparse
from base64 import b64encode
from pathlib import Path
import json
import os
import subprocess
from tempfile import TemporaryDirectory

from source_chapter_art_replay import ART_B64, art_server, art_source, make_art
from source_replay import request


def fixture(server, origin):
    spec = art_source(origin)
    spec["ruleContent"].update(content="@css:article@html", replaceRegex="##测试广告")
    server.routes["/art/first"] = (
        '<img src="outside.png"><article><p>测试广告雨停了。</p>'
        '<img src="panel.png"><p>远处是港口<a role="doc-noteref" href="#note">1</a>。</p>'
        '<img width="1" height="1" src="beacon.png">'
        '<script>let x = "not an image";</script></article>'
        '<aside id="note" role="doc-footnote">避风的港湾。</aside>'
        '<a class="next" href="part/tail">下一页</a>')
    server.routes["/art/part/tail"] = (
        '<article><p>海面亮起一盏灯。</p><img data-src="light.bmp" src="empty.png">'
        '<p>小船靠岸。</p><img src="../panel.png"><p>船上的人回家了。</p></article>')
    server.images["/art/panel.png"] = make_art()
    server.images["/art/part/light.bmp"] = make_art(86, bmp=True)
    return spec


def run(worker, op, **kw):
    r = request(worker, op, **kw)
    assert r["ok"], r
    return r["result"]


def original_text(chapter):
    body = chapter["body"].encode()
    for edit in reversed(chapter.get("imageEdits", [])):
        start, end = edit["first"], edit["last"]
        assert "〔插图〕".encode() in body[start:end]
        body = body[:start] + edit["join"].encode() + body[end:]
    return body.decode()


def document_id(text):
    value = 14695981039346656037
    for byte in text.encode():
        value = ((value ^ byte) * 1099511628211) & ((1 << 64) - 1)
    return f"{value:016x}"


def verify(worker, server, origin, root):
    spec = fixture(server, origin)
    source, = run(worker, "import", sources=spec)["files"]
    book = dict(source=source, bookUrl=origin+"/art/book", tocUrl=origin+"/art/toc", name="灯塔来信", author="青禾")
    (root/"book.json").write_text(json.dumps(book))
    run(worker, "add_book", book=book)
    toc = run(worker, "toc", source=source, url=book["tocUrl"], book_url=book["bookUrl"])
    key = dict(source=source, url=toc[0]["url"], next=toc[1]["url"], book_url=book["bookUrl"], toc_url=book["tocUrl"])
    assert run(worker, "content", **key, cache_only=True) == {"cached": True}
    first = run(worker, "content", **key, cached_read=True)
    images = first.get("chapterImages", [])
    assert len(images) == 3, (first["body"], len(images), server.requests)
    assert server.requests == [("/art/panel.png", key["url"], "artwork"),
                               ("/art/part/light.bmp", origin+"/art/part/tail", "artwork")], server.requests
    assert [im["base64"] for im in images] == [ART_B64, b64encode(make_art(86, bmp=True)).decode(), ART_B64]
    body = first["body"].encode()
    assert "测试广告" not in first["body"]
    assert first["body"].count("〔插图〕") == 3 and "船上的人回家了。" in first["body"]
    assert all(body[im["start"]:im["end"]].decode()=="〔插图〕" for im in images)
    note, = first["footnotes"]["references"]
    assert body[note["start"]:note["end"]] == b"1" and "避风" in note["text"]
    assert images[0]["end"] < note["start"] < images[1]["start"] < images[2]["start"]
    assert original_text(first) == "雨停了。\n远处是港口1。\n海面亮起一盏灯。\n小船靠岸。\n船上的人回家了。"
    assert all(not server.visits["/art/"+p] for p in ("empty.png", "outside.png", "beacon.png"))
    print("Selected HTML, relative paths on two pages, deduplication, footnotes and cleanup passed")
    server.images.clear()
    assert run(worker, "content", **key, refresh=True) == first
    embedded = dict(key, url=toc[1]["url"], next=None)
    server.routes["/art/embedded"] = (
        f'<article><p>〔插图〕</p><img src="data:image/png;base64,{ART_B64}">'
        '<img src="file:///unavailable"><img src="https://example.invalid/pixel.png">'
        '<p>文字保留。</p><img src="unavailable.png"><p>本章完。</p></article>')
    other = run(worker, "content", **embedded)
    pic, = other["chapterImages"]
    assert pic["start"] == len("〔插图〕\n".encode()) and pic["base64"] == ART_B64
    assert "本章完。" in other["body"] and "文字保留。" in other["body"]
    assert original_text(other) == "〔插图〕\n文字保留。\n本章完。"
    assert run(worker, "content", **embedded, cached_read=True) == other
    print("Embedded artwork, literal placeholder, image failure and refresh fallback passed")
    server.routes["/art/part/tail"] = '<article><img src="ad.png"></article>'
    failed = request(worker, "content", **key, refresh=True)
    assert not failed["ok"], "image alone must not replace a previously readable text page"
    assert run(worker, "content", **key, cached_read=True) == first
    assert not server.visits["/art/part/ad.png"]
    print("An image-only error page cannot replace the previously committed chapter")
    repeated = '<article><p>插图测试。</p>' + '<img src="repeat.png">' * 12 + '<p>本章完。</p></article>'
    server.routes["/art/embedded"] = repeated
    server.images["/art/repeat.png"] = make_art(77)
    limited = run(worker, "content", **embedded, refresh=True)
    assert len(limited["chapterImages"]) == 8 and server.visits["/art/repeat.png"] == 1
    assert "本章完。" in limited["body"]
    server.routes["/art/embedded"] = repeated.replace("repeat.png", "changed.png")
    missing = run(worker, "content", **embedded, refresh=True)
    assert not missing.get("chapterImages") and "本章完。" in missing["body"]
    assert original_text(missing) == original_text(limited) == "插图测试。\n本章完。"
    assert run(worker, "content", **embedded, cached_read=True) == missing
    print("Repeated artwork is bounded, changed URLs never inherit stale images")
    image = '<img src="repeat.png">'
    server.routes["/art/embedded"] = (
        f'<article>{image}<p>岸{image}边有船。</p><p>rain {image}{image} stops</p>'
        f'<p>〔插图〕</p>{image}</article>')
    inline = run(worker, "content", **embedded, refresh=True)
    assert original_text(inline) == "岸边有船。\nrain  stops\n〔插图〕", inline["imageEdits"]
    assert run(worker, "content", **embedded, cached_read=True) == inline
    print("Leading, trailing, inline and consecutive pictures preserve text-only offsets")
    return key, first


def preview(reader, font, root, worker, expected=None, images=3, planes=None):
    image = root/"chapter.pgm"
    result = subprocess.run([reader, "--book", font, root/"book.json", *worker, root/"position.json", image],
                            text=True, check=True, capture_output=True, timeout=30)
    assert f"chapter images={images}" in result.stdout and "chapter footnotes=1" in result.stdout, result.stdout
    if planes is not None:
        assert f"chapter images={images} planes={planes}" in result.stdout, result.stdout
    if expected is not None:
        assert f"offset={expected} px=" in result.stdout, result.stdout
    return image.read_bytes()


def check_alignment(pgm):
    magic, size, depth, pixels = pgm.split(b"\n", 3)
    width, height = map(int, size.split())
    assert magic == b"P5" and depth == b"255" and len(pixels) == width * height
    # Each test picture has a solid border at the top and bottom. Check the
    # painted bounds, including any offset within the layout's image box.
    bands = []
    previous = -2
    for y in range(height):
        row = pixels[y * width:(y + 1) * width]
        shade = row[width // 2]
        if shade not in (120, 86):
            continue
        stripe = bytes([shade]) * (width // 2)
        left = row.find(stripe)
        if left < 0:
            continue
        right = width - row.rfind(stripe) - len(stripe)
        assert abs(left - right) <= 2, (y, left, right)
        if previous + 1 != y:
            bands.append(shade)
        previous = y
    assert bands == [120, 120, 86, 86, 120, 120], bands


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument("--reader", type=Path)
    parser.add_argument("--font", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kl-illustrations-") as directory:
        root = Path(directory)
        os.environ.update(KL_SOURCE_CACHE=str(root/"cache"), KL_SOURCE_SESSION=str(root/"session"))
        worker = [args.worker.resolve(), root/"state"]
        with art_server() as (server, origin):
            key, first = verify(worker, server, origin, root)
        assert run(worker, "content", **key, cached_read=True) == first
        if args.reader:
            a = preview(args.reader, args.font, root, worker)
            check_alignment(a)
            position = root/"position.json"
            saved = json.loads(position.read_bytes())
            prose = original_text(first)
            assert saved["document"] == document_id(prose)
            # The other device only has prose. Both the original anchor
            # and its 96-byte context would otherwise straddle image rows.
            for word in ("海面", "小船", "船上的人"):
                raw = prose.encode().index(word.encode())
                shown = first["body"].encode().index(word.encode())
                saved.update(offset=raw, context=prose.encode()[raw:raw + 96].decode(errors="ignore"))
                position.write_text(json.dumps(saved))
                for _ in range(2):
                    assert preview(args.reader, args.font, root, worker, shown) == a
                    current = json.loads(position.read_bytes())
                    assert current["offset"] == raw and current["document"] == saved["document"]
                    assert "〔插图〕" not in current["context"]
            print("Three centered pictures and identical page layout across two offline opens")
            # Another device has the same words with a different paragraph break.
            # The first anchor straddles an image. The second text has been removed.
            for context, found in (("海面亮起一盏灯。　小船靠岸。\r\n船上的人回家了。", True),
                                   ("这是一段已经被作者删除的文字。", False)):
                old = dict(saved, document="1234567890abcdef", offset=81, context=context)
                old.pop("finishedChapter", None)
                position.write_text(json.dumps(old))
                before = position.read_bytes()
                for _ in range(2):
                    shown = first["body"].encode().index("海面".encode()) if found else 0
                    preview(args.reader, args.font, root, worker, shown)
                    if found:
                        current = json.loads(position.read_bytes())
                        assert current["offset"] == prose.encode().index("海面".encode())
                        assert current["document"] == document_id(prose)
                    else:
                        assert position.read_bytes() == before, "chapter start replaced an unresolved position"
            print("Reflowed prose restored across pictures, absent passage left progress untouched")
        print("Server stopped, reopened cached text and images")
