"""Two readers, one WebDAV library. Resume and undo must work offline."""
import json
import sys
from fcntl import LOCK_EX, flock
from pathlib import Path
from tempfile import TemporaryDirectory

from link_resolution_replay import site
from source_replay import make_sources
from webdav_annotations_replay import annotation, marks, replace, server
from webdav_replay import Device
from webdav_resume_replay import resume


def fields(device, book):
    return dict(id=book["id"], binding=book["bindingId"], progress=str(device.progress))


def details(device, book):
    return device.require("shelf_details", **fields(device, book))


def restore(device, book, token, expected="restored"):
    reply = device.require("restore_reading_position", token=token, **fields(device, book))
    assert reply == {"status": expected}, reply


def save(device, book, chapter, point, text, px):
    device.save_position(book, point, text, px)
    pos = dict(device.position(book), chapter=chapter, document="123456789abcdef0")
    device.bookmark(book).write_text(json.dumps(pos))


def exercise(root, worker, http):
    a, b = (Device(root / model, worker, http) for model in ("left", "right"))
    for d in (a, b):
        text = "".join(f"第{n}章 {name}\n" + ("海风拂过白色灯塔。\n" * 360)
                       for n, name in enumerate(("归港", "听潮", "远航"), 1))
        (d.books / "海岛纪事.txt").write_text(text)
        assert d.require("import_local_books", inbox=str(d.inbox))["added"] == 1
    book, = b.shelf()
    chapters = a.require("toc", source=book["source"], url=book["tocUrl"])
    home, tide, sea = [entry["url"] for entry in chapters]
    save(b, book, home, 120, "离开本机前的第一段。", 62)
    assert "resume" not in details(b, book)
    b.sync()
    a.sync()
    assert "token" not in details(a, book)["resume"]
    save(a, book, tide, 300, "第二章中途。", 32)
    a.sync()
    assert b.sync(background=True)["positions"] == 1
    old = details(b, book)["resume"]["token"]
    save(a, book, sea, 600, "船驶进了雾中。", 32)
    quote = annotation(sea, "思考", "风向变了。", start=650, nonce=1)
    replace(marks(a, book), [
        quote, annotation(tide, "", "另一章", start=600, nonce=2),
        annotation(sea, "", "书签", start=600, bookmark=True, nonce=3),
        dict(annotation(sea, "", "旧版", start=600, nonce=4), document="a" * 16),
        annotation(sea, "", "过远", start=5100, nonce=5),
    ])
    a.sync()
    assert resume(b, book)["position"]
    info = details(b, book)["resume"]
    assert all(s in info["text"] for s in ("归港", "远航", "风向变了", "船驶进", "第一段")), info
    assert not any(s in info["text"] for s in ("听潮", "另一章", "书签", "旧版", "过远"))
    assert not info["atPrevious"] and b.position(book)["px"] == 62
    assert not resume(b, book)["position"]
    assert details(b, book)["resume"] == info
    restore(b, book, old, "changed")
    for lock in ("kindle-reading.lock", "kindle-webdav.lock", "kindle-shelf.lock"):
        with (b.state / lock).open("w") as lease:
            flock(lease, LOCK_EX)
            restore(b, book, info["token"], "busy")
    assert b.position(book)["offset"] == 600
    print("Full refresh, quick refresh, original local position, nearest valid highlight and leases passed")

    before = json.dumps(http.data, sort_keys=True)
    marks_before = marks(b, book).read_bytes()
    save(b, book, sea, 720, "刚刚翻页。", 62)
    restore(b, book, info["token"], "changed")
    assert b.position(book)["offset"] == 720
    restore(b, book, details(b, book)["resume"]["token"])
    assert b.position(book)["offset"] == 120 and b.position(book)["px"] == 62
    assert not resume(b, book)["position"]
    back = details(b, book)["resume"]
    assert back["atPrevious"] and back["continued"] and "刚刚翻页" in back["text"]
    assert back["token"] != info["token"]
    restore(b, book, back["token"])
    assert b.position(book)["offset"] == 720 and marks(b, book).read_bytes() == marks_before
    assert json.dumps(http.data, sort_keys=True) == before
    print("Stale panel rejected, round trip kept local size and notes, no upload until normal sync")

    save(b, book, home, 420, "另一端并发之前。", 62)
    save(a, book, sea, 930, "冲突中选择的位置。", 32)
    a.sync()
    assert b.sync()["conflicts"] == 1
    restore(b, book, details(b, book)["resume"]["token"], "changed")
    choices = b.require("sync_positions", **fields(b, book))["choices"]
    remote = next(c for c in choices if not c["local"])
    b.require("choose_sync_position", **fields(b, book), revision=remote["id"])
    current = details(b, book)["resume"]
    assert "另一端并发之前" in current["text"] and "冲突中选择" in current["text"]
    restore(b, book, current["token"])
    assert not b.sync()["conflicts"] and not a.sync()["conflicts"]
    assert a.position(book)["offset"] == 420 and a.position(book)["px"] == 32
    assert b.position(book)["px"] == 62
    print("Explicit conflict choice reversible, subsequent synchronization converged on both devices")
    return b, book


def conflict_panel(root, worker, http):
    a, b = (Device(root / name, worker, http) for name in ("left", "right"))
    text = "".join(f"第{n}章 {title}\n" + "风从海面吹来。\n" * 240
                   for n, title in enumerate(("港口", "出海", "归来"), 1))
    for d in (a, b):
        (d.books / "海风.txt").write_text(text)
        assert d.require("import_local_books", inbox=str(d.inbox))["added"] == 1
    book, = b.shelf()
    start, away, home = [c["url"] for c in b.require("toc", source=book["source"], url=book["tocUrl"])]
    save(b, book, start, 100, "开头。", 52)
    b.sync()
    a.sync()
    save(a, book, home, 600, "风从海面吹来。", 32)
    save(b, book, away, 200, "风从海面吹来。", 52)
    a.sync()
    assert b.sync()["conflicts"] == 1
    request = fields(b, book)
    local, cloud = b.require("sync_positions", **request)["choices"]
    assert local["local"] and not cloud["local"] and local["preview"] == cloud["preview"]
    print("Same passage, two chapters", local.get("chapter"), cloud.get("chapter"))
    save(b, book, away, 440, "面板打开后读到这里。", 52)
    def choose(pick):
        return b.require("choose_sync_position", **request, revision=pick["id"])["status"]
    stale = choose(cloud)
    print("Stale choice", stale, "local offset", b.position(book)["offset"])
    assert stale == "changed" and b.position(book)["offset"] == 440
    assert "出海" in local["chapter"] and "归来" in cloud["chapter"]
    assert b.shelf()[0]["syncConflict"]
    choices = b.require("sync_positions", **request)["choices"]
    updated, = [row for row in choices if "归来" in row["chapter"]]
    assert updated["id"] != cloud["id"]
    for name in ("kindle-webdav.lock", "kindle-shelf.lock", "kindle-reading.lock"):
        with (b.state / name).open("w") as lease:
            flock(lease, LOCK_EX)
            assert choose(updated) == "busy"
        assert b.position(book)["offset"] == 440
    assert choose(updated) == "selected"
    assert choose(updated) == "changed"
    assert b.position(book)["offset"] == 600 and b.position(book)["px"] == 52
    restore(b, book, details(b, book)["resume"]["token"])
    assert b.position(book)["offset"] == 440
    print("Stale choice rejected, valid choice reversible to the updated position")
    b.sync()
    a.sync()
    save(a, book, home, 120, "风从海面吹来。", 32)
    save(b, book, home, 780, "风从海面吹来。", 52)
    a.sync()
    assert b.sync()["conflicts"] == 1
    here, other = b.require("sync_positions", **request)["choices"]
    assert here["place"] == "本章较后" and other["place"] == "本章较前"
    assert here["chapter"] == other["chapter"] and here["preview"] == other["preview"]
    assert choose(here) == "selected" and b.position(book)["offset"] == 780
    print("Repeated passage within one chapter ordered by original offset")


def serial(root, worker, http):
    with site() as (pages, origin):
        a, b = (Device(root / model, worker, http) for model in ("left", "right"))
        spec = make_sources(origin)[0]
        spec["ruleToc"] = dict(chapterList="@css:a", chapterName="@text", chapterUrl="@href")
        pages.routes["/list"] = '<a href="/one">旧港</a><a href="/two">潮声</a>'
        for d in (a, b):
            source, = d.require("import", sources=spec)["files"]
            book = d.require("add_book", book=dict(source=source, name="旧港", author="落木",
                             bookUrl=origin + "/book", tocUrl=origin + "/list"))
            catalog = dict(source=source, book_url=book["bookUrl"], url=book["tocUrl"])
            d.require("toc", **catalog)
        save(b, book, origin + "/one", 150, "旧位置。", 50)
        b.sync()
        a.sync()
        save(a, book, origin + "/two", 45, "新位置。", 30)
        a.sync()
        b.sync()
        calls = list(pages.calls)
        info = details(b, book)["resume"]
        assert "旧港" in info["text"] and "潮声" in info["text"] and pages.calls == calls
        pages.routes["/list"] = '<a href="/two">潮声</a>'
        b.require("toc", **catalog, refresh=True)
        restore(b, book, info["token"], "changed")
        assert "token" not in details(b, book)["resume"] and b.position(book)["offset"] == 45
        pages.routes["/list"] += '<a href="/one">旧港</a>'
        b.require("toc", **catalog, refresh=True)
        restore(b, book, details(b, book)["resume"]["token"])
        assert details(b, book)["startChapter"] == 2 and b.position(book)["offset"] == 150
        save(b, book, origin + "/two", 123, "潮声。", 50)
        save(a, book, origin + "/one", 765, "旧港。", 30)
        a.sync()
        assert b.sync()["conflicts"] == 1
        request = fields(b, book)
        before = list(pages.calls)
        here, other = b.require("sync_positions", **request)["choices"]
        assert here["chapter"] == "潮声" and other["chapter"] == "旧港" and pages.calls == before
        pages.routes["/list"] = '<a href="/two">潮声</a>'
        b.require("toc", **catalog, refresh=True)
        assert b.require("choose_sync_position", revision=other["id"], **request)["status"] == "missing"
        assert b.position(book)["offset"] == 123 and b.shelf()[0]["syncConflict"]
        here, other = b.require("sync_positions", **request)["choices"]
        assert not here["missing"] and other["missing"]
        pages.routes["/list"] = '<a href="/one">旧港</a><a href="/two">潮声</a>'
        b.require("toc", **catalog, refresh=True)
    here, other = b.require("sync_positions", **request)["choices"]
    assert not other["missing"] and other["chapter"] == "旧港"
    assert b.require("choose_sync_position", revision=other["id"], **request)["status"] == "selected"
    assert b.position(book)["offset"] == 765 and details(b, book)["startChapter"] == 1
    restore(b, book, details(b, book)["resume"]["token"])
    assert details(b, book)["startChapter"] == 2 and b.position(book)["offset"] == 123
    print("Serial: missing chapter protected, reordered URL found without a source connection")


if __name__ == "__main__":
    worker = Path(sys.argv[1]).resolve()
    with TemporaryDirectory() as folder, server() as http:
        conflict_panel(Path(folder), worker, http)
    with TemporaryDirectory() as folder:
        with server() as http:
            b, book = exercise(Path(folder), worker, http)
        restore(b, book, details(b, book)["resume"]["token"])
        assert b.position(book)["offset"] == 930
        pair = b.bookmark(book).with_suffix(".json.resume")
        pair.write_bytes(b"{")
        assert "resume" not in details(b, book) and b.position(book)["offset"] == 930
        print("Offline switch with server stopped, damaged sidecar isolated")
    with TemporaryDirectory() as folder, server() as http:
        serial(Path(folder), worker, http)
