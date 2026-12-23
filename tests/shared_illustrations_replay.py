"""Shared chapter bitmaps, older caches and the placement limit across pages."""
import argparse
from base64 import b64encode
from hashlib import md5
import json
import os
from pathlib import Path
from random import Random
from struct import pack
from tempfile import TemporaryDirectory
from zlib import compress, crc32

from source_illustrations_replay import art_server, document_id, fixture, original_text, preview, run


def large_map(noise=True):
    """Three copies exceed the pixel limit. Noise also exceeds the encoded limit."""
    def chunk(tag, data):
        return pack(">I", len(data)) + tag + data + pack(">I", crc32(tag + data))
    random = Random(191)
    rows = b"".join(b"\x00" + (random.randbytes(800) if noise and y < 200 else b"x" * 800)
                    for y in range(900))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", pack(">IIBBBBB", 800, 900, 8, 0, 0, 0, 0))
            + chunk(b"IDAT", compress(rows)) + chunk(b"IEND", b""))


def prepare_shared(worker, server, origin):
    spec = fixture(server, origin)
    spec["ruleContent"]["subContent"] = "@css:aside.appendix@html"
    server.routes["/art/part/tail"] = server.routes["/art/part/tail"].replace(
        "<p>船上的人", '<p>又一次。</p><img src="../panel.png"><p>船上的人')
    source, = run(worker, "import", sources=spec)["files"]
    book = dict(name="灯塔来信", author="青禾", source=source, bookUrl=origin + "/art/book", tocUrl=origin + "/art/toc")
    saved = run(worker, "add_book", book=book)
    toc = run(worker, "toc", source=source, url=book["tocUrl"], book_url=book["bookUrl"])
    key = dict(source=source, url=toc[0]["url"], next=toc[1]["url"], book_url=book["bookUrl"], toc_url=book["tocUrl"])
    return book, key, dict(id=saved["id"], binding=saved["bindingId"])


def verify(worker, server, origin, root, reader, font):
    book, key, ref = prepare_shared(worker, server, origin)
    (root / "book.json").write_text(json.dumps(book))
    progress = root / "progress"
    progress.mkdir()
    position = progress / (ref["id"] + ".json")
    position.write_text(json.dumps(dict(version=1, source=key["source"], toc=key["toc_url"],
                                        chapter=key["url"], document="sample", offset=37, context="港口", px=42)))
    before = position.read_bytes()

    def details():
        return run(worker, "shelf_details", **ref, progress=str(progress), full_art=True)

    def read():
        return run(worker, "content", **key, cached_read=True, accept_image_refs=True)

    server.images.pop("/art/panel.png")
    missing = run(worker, "content", **key, accept_image_refs=True)
    assert details()["missingImages"] == 3 and len(missing["chapterImages"]) == 1
    target, = details()["artTargets"]
    data = large_map()
    server.images["/art/panel.png"] = data
    server.requests.clear()
    assert run(worker, "repair_illustrations", **ref, **target)["status"] == "repaired"
    assert [path for path, *_ in server.requests] == ["/art/panel.png"]
    complete = read()
    assert {**complete, "chapterImages": missing["chapterImages"]} == missing
    assert complete["chapterImages"][1] == missing["chapterImages"][0]
    assert details().get("missingImages", 0) == 0 and position.read_bytes() == before
    encoded = b64encode(data).decode()
    assert [im.get("reuse") for im in complete["chapterImages"]] == [None, None, 0, 0]
    assert json.dumps(complete).count(encoded) == 1
    path, = worker[1].rglob("*.notes")
    assert path.read_text().count(encoded) == 1
    plain = original_text(complete)
    assert "〔插图〕" not in plain and "远处是港口1。" in plain
    print("Three missing maps repaired with one request, one stored payload and unchanged progress")

    # Old releases might have two copies and a third missing. No network
    # request or rewrite should be needed to show all three offline.
    old = json.loads(path.read_bytes())
    for image in old[0]["images"]:
        image.pop("checked", None)
    old[0]["images"][2]["base64"] = encoded
    path.write_text(json.dumps(old))
    legacy = path.read_bytes()
    visits = server.visits.copy()
    assert read() == complete and not details().get("missingImages", 0)
    assert server.visits == visits and path.read_bytes() == legacy
    # Do not let a damaged copy hide the later, valid one.
    old[0]["images"][0]["base64"] = b64encode(data[:len(data)//2]).decode()
    path.write_text(json.dumps(old))
    assert read() == complete and not details().get("missingImages", 0)
    old[0]["images"][2]["base64"] = None
    path.write_text(json.dumps(old))
    assert details()["missingImages"] == 3 and read() == missing
    assert server.visits == visits and position.read_bytes() == before
    server.images["/art/panel.png"] = data[:-12]
    legacy = path.read_bytes()
    assert run(worker, "repair_illustrations", **ref, **target)["status"] == "unavailable"
    assert path.read_bytes() == legacy
    server.images["/art/panel.png"] = data
    server.requests.clear()
    assert run(worker, "repair_illustrations", **ref, **target)["status"] == "repaired"
    assert [path for path, *_ in server.requests] == ["/art/panel.png"]
    assert read() == complete and position.read_bytes() == before
    # A cached image that changed since validation must be reclassified.
    changed = json.loads(path.read_bytes())
    assert changed[0]["images"][0]["checked"]
    changed[0]["images"][0]["base64"] = b64encode(large_map(False)).decode()
    path.write_text(json.dumps(changed))
    assert details()["missingImages"] == 3 and read() == missing
    print("Truncated legacy copies, failed repair and altered cache detected without losing text")
    # A legacy record can have a payload at the final placement only.
    old[0]["images"][0]["base64"] = old[0]["images"][2]["base64"] = None
    old[0]["images"][3]["base64"] = encoded
    old[0]["images"][1]["base64"] = None
    path.write_text(json.dumps(old))
    assert [im.get("reuse") for im in read()["chapterImages"]] == [None, 0, 0]
    assert details()["missingImages"] == 1
    print("Old duplicate payloads, incomplete positions and missing unrelated art resolved offline")

    first = server.routes["/art/first"]
    # Absent or truncated earlier pictures are omitted from the reply.
    server.routes["/art/first"] = first.replace('<img src="panel.png">', '<img src="lost.png"><img src="panel.png">')
    shifted = run(worker, "content", **key, refresh=True, accept_image_refs=True)
    assert [im.get("reuse") for im in shifted["chapterImages"]] == [None, None, 0, 0]
    server.images["/art/lost.png"] = b"\x89PNG\r\n\x1a\ntruncated"
    server.routes["/art/first"] = server.routes["/art/first"].replace("</article>", '<img src="lost.png"></article>')
    broken = run(worker, "content", **key, refresh=True, accept_image_refs=True)
    assert [im.get("reuse") for im in broken["chapterImages"]] == [None, None, 0, 0]
    assert details()["missingImages"] == 2
    # Even if the cache claims an invalid payload was verified, the native
    # reader must reject it without shifting later references.
    edited = json.loads(path.read_bytes())
    invalid = b64encode(server.images["/art/lost.png"]).decode()
    edited[0]["images"][0].update(base64=invalid, checked=md5(invalid.encode()).hexdigest())
    path.write_text(json.dumps(edited))
    assert [im.get("reuse") for im in read()["chapterImages"]] == [None, None, 0, None, 1, 1]
    if reader:
        preview(reader, font, root, worker, images=4, planes=2)
    print("Missing and undecodable earlier entries did not shift references")
    server.routes["/art/first"] = (first.replace('<img src="panel.png">', '<img src="panel.png">' * 7)
                                   + '<aside class="appendix"><p>附<img src="extra.png">记〔插图〕。</p></aside>')
    overflow = run(worker, "content", **key, refresh=True, accept_image_refs=True)
    assert overflow["body"].count("〔插图〕") == 9 and len(overflow["chapterImages"]) == 8
    assert original_text(overflow) == plain + "\n附记〔插图〕。"
    assert not server.visits["/art/extra.png"]
    note, = overflow["footnotes"]["references"]
    assert overflow["body"].encode()[note["start"]:note["end"]] == b"1"
    print("Chapter-wide limit applied before inserting placeholders on page two")
    server.routes["/art/first"] = first
    server.images["/art/panel.png"] = large_map(noise=False)
    legacy = run(worker, "content", **key, refresh=True)
    assert len(legacy["chapterImages"]) == 4 and all("base64" in im for im in legacy["chapterImages"])
    server.images["/art/panel.png"] = data
    assert run(worker, "content", **key, refresh=True, accept_image_refs=True) == complete
    # A bad response during a full refresh must not evict valid artwork.
    server.images["/art/panel.png"] = data[:len(data)//2]
    server.images["/art/part/light.bmp"] = server.images["/art/part/light.bmp"][:-300]
    assert run(worker, "content", **key, refresh=True, accept_image_refs=True) == complete
    assert read() == complete and not details().get("missingImages", 0)
    assert position.read_bytes() == before
    print("Refresh kept the previous PNG and BMP after truncated responses")
    return key, complete


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument("--reader", type=Path)
    parser.add_argument("--font", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kl-shared-art-") as directory:
        root = Path(directory)
        os.environ.update(KL_SOURCE_CACHE=str(root/"cache"), KL_SOURCE_SESSION=str(root/"session"))
        worker = [args.worker.resolve(), root / "state"]
        with art_server() as (server, origin):
            key, complete = verify(worker, server, origin, root, args.reader, args.font)
        assert run(worker, "content", **key, cached_read=True, accept_image_refs=True) == complete
        if args.reader:
            for _ in range(2):
                preview(args.reader, args.font, root, worker, images=4, planes=2)
                assert json.loads((root/"position.json").read_bytes())["document"] == document_id(original_text(complete))
            print("Both offline opens rendered four placements with two decoded bitmaps and one footnote")
