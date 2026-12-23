"""An offline reopen of a differently formatted serial must not publish a page turn."""
import json
import os
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

from reading_resume_replay import details, fields, restore
from source_chapter_art_replay import art_server
from source_illustrations_replay import document_id, fixture, original_text
from webdav_annotations_replay import annotation, marks, replace, server
from webdav_replay import Device
from webdav_resume_replay import resume


def exercise(root, worker, reader, font, dav):
    a, b = (Device(root / name, worker, dav) for name in ("plain", "illustrated"))
    with art_server() as (site, url):
        spec = fixture(site, url)
        site.routes["/art/part/tail"] = site.routes["/art/part/tail"].replace(
            "</article>", "".join(f"<p>第{i}段，海风吹过灯塔。</p>" for i in range(1, 40)) + "</article>")
        source, = b.require("import", sources=spec)["files"]
        spec = dict(source=source, name="灯塔来信", author="青禾", bookUrl=url+"/art/book", tocUrl=url+"/art/toc")
        manifest = root / "book.json"
        manifest.write_text(json.dumps(spec))
        for device in (a, b):
            device.require("add_book", book=spec)
        book, = b.shelf()
        toc = b.require("toc", source=source, book_url=book["bookUrl"], url=book["tocUrl"])
        key = dict(source=source, book_url=book["bookUrl"], toc_url=book["tocUrl"],
                   url=toc[0]["url"], next=toc[1]["url"])
        b.require("content", cache_only=True, **key)
        chapter = b.require("content", cached_read=True, **key)
        local = original_text(chapter)
        plain = "旧版序言。\n" + local.replace("灯。\n小船", "灯。　　小船")

    def set_position(device, text, phrase):
        offset = text.encode().index(phrase.encode())
        saved = dict(version=1, source=source, toc=book["tocUrl"], chapter=key["url"],
                     document=document_id(text), offset=offset, px=42 if device is a else 48,
                     context=text.encode()[offset:offset+96].decode(errors="ignore"))
        device.bookmark(book).write_text(json.dumps(saved))
        return offset

    def reopen(phrase):
        shown = chapter["body"].encode().index(phrase.encode())
        for _ in range(2):
            result = subprocess.run([reader, "--book", font, manifest, *b.worker, b.bookmark(book),
                                     root/"page.pgm"], text=True, check=True, capture_output=True, timeout=30)
            assert f"offset={shown} px=" in result.stdout and "chapter images=3" in result.stdout, result.stdout
            here = b.position(book)
            assert here["document"] == document_id(local) and here["px"] == 48, here
            assert here["offset"] == local.encode().index(phrase.encode()), here

    previous = set_position(b, local, "第2段")
    b.sync()
    a.sync()
    set_position(a, plain, "海面")
    a.sync()
    assert resume(b, book)["position"]
    token = details(b, book)["resume"]["token"]
    version = dav.version
    reopen("海面")
    assert not b.sync(background=True)["conflicts"]
    assert dav.version == version, "an offline reopen rewrote the WebDAV library"
    assert details(b, book)["resume"]["token"] == token
    assert not resume(b, book)["position"]
    print("Offline reopen kept the shared position and the original local return point")

    # A note may have been created before or after relocation. Do not compare
    # an offset from one version against text from another.
    for text in (plain, local):
        start = text.encode().index("海面".encode())
        mark = annotation(key["url"], "笔记", "海面亮起一盏灯。", start=start, nonce=17)
        replace(marks(b, book), [dict(mark, document=document_id(text))])
        info = details(b, book)["resume"]
        assert "附近划线\n「海面亮起一盏灯。」" in info["text"], info
        assert info["token"] == token
    replace(marks(b, book), [dict(mark, document="1234567890abcdef")])
    assert "附近划线" not in details(b, book)["resume"]["text"]
    replace(marks(b, book), [])
    print("Nearby highlights resolve on either side of a verified relocation")

    set_position(a, plain, "第7段")
    a.sync()
    assert resume(b, book)["position"]
    reopen("第7段")
    restore(b, book, token, "changed")
    restore(b, book, details(b, book)["resume"]["token"])
    assert b.position(book)["offset"] == previous
    restore(b, book, details(b, book)["resume"]["token"])
    reopen("第7段")
    set_position(a, plain, "第10段")
    a.sync()
    result = b.sync()
    assert result["positions"] == 1 and not result["conflicts"], result
    print("Quick refresh, undo and full sync followed a real page turn on the other reader")

    reopen("第10段")
    saved = b.position(book)
    # Finishing the book is an independent change, even at the same passage.
    saved["finishedChapter"] = toc[-1]["url"]
    b.bookmark(book).write_text(json.dumps(saved))
    assert not b.sync()["conflicts"]
    a.sync()
    assert a.position(book)["finishedChapter"] == toc[-1]["url"]
    assert a.position(book)["document"] == document_id(plain)
    assert "relocated" not in json.dumps(dav.data)
    print("Completion propagated without publishing local relocation metadata")

    # If the user moves while the server is replying, even a valid relocation
    # from the snapshot before the GET must not be used to replace the new page.
    set_position(a, plain, "第11段")
    a.sync()
    dav.before_get = lambda: set_position(b, local, "第12段")
    assert not resume(b, book)["position"]
    assert b.position(book)["context"].startswith("第12段")
    b.bookmark(book).write_text(json.dumps(saved))
    assert resume(b, book)["position"]
    reopen("第11段")
    saved = b.position(book)
    actual = set_position(b, local, "第12段")
    # A stale optional marker must not hide an edit by another progress writer.
    b.bookmark(book).write_text(json.dumps({**saved, **b.position(book)}))
    assert not b.sync()["conflicts"]
    a.sync()
    assert a.position(book)["offset"] == actual
    assert "relocated" not in json.dumps(dav.data)
    set_position(a, plain, "第15段")
    set_position(b, local, "第16段")
    a.sync()
    assert b.sync()["conflicts"] == 1
    choices = b.require("sync_positions", **fields(b, book))["choices"]
    assert len(choices) == 2 and sum(c["local"] for c in choices) == 1
    print("Stale marker ignored, real local movement published, independent offline turns preserved")


if __name__ == "__main__":
    with TemporaryDirectory(prefix="kl-reflow-dav-") as folder, server() as dav:
        root = Path(folder)
        os.environ.update(KL_SOURCE_CACHE=str(root/"cache"), KL_SOURCE_SESSION=str(root/"session"))
        exercise(root, *(Path(path).resolve() for path in sys.argv[1:]), dav)
