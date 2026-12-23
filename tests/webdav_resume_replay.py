"""Book opening is a bounded, read-only refresh, independent of shelf sync."""
from copy import deepcopy
from fcntl import LOCK_EX, flock
from pathlib import Path
from tempfile import TemporaryDirectory
from time import monotonic, sleep
from unittest.mock import patch
import json
import sys

from webdav_annotations_replay import ANNOTATIONS, AnnotationDav, annotation, items, marks, replace, server
from webdav_replay import DOMAIN, Device, ONLINE, PEER


def resume(device, book):
    return device.require("resume_webdav_book", config=str(device.config), progress=str(device.progress),
                          id=book["id"], binding=book["bindingId"])


def exercise(root, worker, http, requests):
    a, b = (Device(root / name, worker, http) for name in ("a", "b"))
    for spec in (ONLINE, PEER):
        a.require("add_book", book=spec)
    books = sorted(a.shelf(), key=lambda row: row["bookUrl"])
    first, other = books
    a.save_position(first, 10, "开篇")
    a.save_position(other, 16, "另一书")
    chapter = first["bookUrl"] + "/0"
    note = annotation(chapter, "笔记", "第一句", nonce=1)
    bookmark = annotation(chapter, "书签", "第二句", start=32, bookmark=True, nonce=2)
    pa, pb = marks(a, first), marks(b, first)
    replace(pa, [note])
    a.sync()
    b.sync()
    b.save_position(first, 10, "开篇", px=68)
    a.save_position(first, 45, "下一节")
    a.save_position(other, 64, "不应影响另一本")
    replace(pa, [note, bookmark])
    a.sync()
    requests.clear()
    result = resume(b, first)
    assert result == dict(status="checked", position=True, annotations=True), result
    assert sorted(requests) == sorted([("GET", DOMAIN), ("GET", ANNOTATIONS)]), requests
    assert b.position(first)["offset"] == 45 and b.position(first)["px"] == 68
    assert b.position(other)["offset"] == 16 and sorted(items(pb), key=lambda m: m["start"]) == [note, bookmark]
    before = [p.stat().st_mtime_ns for p in (b.bookmark(first), pb, b.state / "kindle-webdav.json")]
    assert resume(b, first) == dict(status="checked", position=False, annotations=False)
    assert before == [p.stat().st_mtime_ns for p in (b.bookmark(first), pb, b.state / "kindle-webdav.json")]
    print("single book, GET only, typography, idempotent re-open passed")

    # Pending deletion and offline addition survive a remote deletion and addition.
    left = annotation(chapter, "本机新增", "上句", nonce=3)
    right = annotation(chapter, "另一台新增", "下句", nonce=4)
    replace(pb, [bookmark, left])
    replace(pa, [note, right])
    a.sync()
    assert resume(b, first)["annotations"]
    assert items(pb) == [left, right]
    assert not resume(b, first)["annotations"]
    b.sync()
    a.sync()
    assert items(pa) == [right, left] and items(pb) == [left, right]
    print("unsent additions, deletions, peer tombstones, subsequent full exchange passed")

    # The fast path must not consume a conflict or replace a manual selection.
    b.save_position(first, 80, "乙")
    a.save_position(first, 90, "甲")
    a.sync()
    assert not resume(b, first)["position"] and b.position(first)["offset"] == 80
    assert b.sync()["conflicts"] == 1
    assert not resume(b, first)["position"] and b.position(first)["offset"] == 80
    fields = dict(progress=str(b.progress), id=first["id"], binding=first["bindingId"])
    choices = b.require("sync_positions", **fields)["choices"]
    assert len(choices) == 2
    b.require("choose_sync_position", **fields, revision=next(c["id"] for c in choices if c["local"]))
    assert not resume(b, first)["position"] and b.position(first)["offset"] == 80
    b.sync()
    a.sync()
    assert a.position(first)["offset"] == 80
    print("offline divergence and manual choice passed")

    a.save_position(first, 114, "新位置")
    replace(pa, [right, left, dict(note, syncNonce="f" * 32)])
    a.sync()
    settings = b.config.read_bytes()
    switches = b.inbox / "webdav-sync.json"
    requests.clear()
    b.config.write_text(json.dumps({**json.loads(settings), "autoSync": False}))
    assert resume(b, first)["status"] == "disabled"
    b.config.write_bytes(settings)
    switches.write_text('{"library":false,"annotations":false}')
    assert resume(b, first)["status"] == "disabled"
    switches.unlink()
    with (b.state / "kindle-reading.lock").open("w") as lease:
        flock(lease, LOCK_EX)
        assert resume(b, first)["status"] == "deferred"
    assert not requests, requests
    http.before_get = lambda: switches.write_text('{"library":false}')
    assert resume(b, first)["status"] == "deferred"
    switches.unlink()
    http.before_get = lambda: b.config.write_text(json.dumps({**json.loads(settings), "username": "other"}))
    assert resume(b, first)["status"] == "deferred"
    b.config.write_bytes(settings)
    assert b.position(first)["offset"] == 80 and items(pb) == [left, right]
    requests.clear()
    switches.write_text('{"library":false}')
    assert resume(b, first)["annotations"] and requests == [("GET", ANNOTATIONS)]
    assert b.position(first)["offset"] == 80
    requests.clear()
    switches.write_text('{"annotations":false}')
    assert resume(b, first)["position"] and requests == [("GET", DOMAIN)]
    switches.unlink()
    print("disabled switches, active reader, config changed during HTTP, independent domains passed")

    a.save_position(first, 140, "更新")
    a.sync()
    with (b.state / "kindle-reading.lock").open("w") as lease:
        http.before_get = lambda: flock(lease, LOCK_EX)
        assert resume(b, first)["status"] == "deferred"
    assert b.position(first)["offset"] == 114
    http.before_get = lambda: b.save_position(first, 132, "刚刚翻页")
    assert not resume(b, first)["position"] and b.position(first)["offset"] == 132
    b.save_position(first, 114, "新位置")
    data = deepcopy(http.data)
    http.data["books"][first["bindingId"]]["positions"] = {"bad": {}}
    assert resume(b, first)["status"] == "partial" and b.position(first)["offset"] == 114
    http.data = data
    # A large shared domain belongs to background sync, even on a fast LAN.
    http.data["books"][other["bindingId"]]["name"] = "x" * (1024 * 1024)
    assert resume(b, first)["status"] == "partial" and b.position(first)["offset"] == 114
    http.data["books"][other["bindingId"]]["name"] = other["name"]
    # A damaged save can be recovered separately. Do not treat it as a new book.
    saved = b.bookmark(first).read_bytes()
    b.bookmark(first).write_bytes(b"{")
    assert not resume(b, first)["position"] and b.bookmark(first).read_bytes() == b"{"
    b.bookmark(first).write_bytes(saved)
    # A delayed domain must not hold up a successful read in the other domain.
    http.before_annotations_get = lambda: sleep(2)
    started = monotonic()
    result = resume(b, first)
    duration = monotonic() - started
    assert duration < 1.25 and result["position"] and result["status"] == "partial", (duration, result)
    assert b.position(first)["offset"] == 140
    print(f"mid-request lease, local page turn, invalid remote, 2s annotation delay passed ({duration:.3f}s)")

    # The server accepted a PUT but its reply was lost. Keep the local position
    # until full sync reconciles the attempt with a later edit on the other reader.
    b.save_position(first, 160, "回执丢失")
    http.drop_put = "after"
    b.sync(expect_error=True)
    a.sync()
    a.save_position(first, 190, "另一端翻页")
    a.sync()
    b.save_position(first, 140, "更新")
    pending = (b.state / "kindle-webdav.json").read_bytes()
    assert not resume(b, first)["position"] and b.position(first)["offset"] == 140
    assert (b.state / "kindle-webdav.json").read_bytes() == pending
    print("oversize snapshot, damaged local bookmark, pending PUT protected")


def cached_book(root, worker, http, requests):
    a, b = (Device(root / name, worker, http) for name in ("original", "cached"))
    (a.books / "临时阅读.txt").write_text("第一章 开篇\n\n从开篇开始读。\n")
    assert a.require("import_local_books", inbox=str(a.inbox))["added"] == 1
    book, = a.shelf()
    a.save_position(book, 0, "开篇")
    a.sync()
    assert a.require("publish_webdav_books", config=str(a.config))["uploaded"] == 1
    b.sync()
    cloud, = b.shelf()
    assert cloud["remoteFile"]
    transfer = dict(config=str(b.config), progress=str(b.progress), temporary=True,
                    id=cloud["id"], binding=cloud["bindingId"], upload=False)
    assert resume(b, cloud)["status"] == "deferred"
    assert b.require("transfer_webdav_book", **transfer)["synced"]
    a.save_position(book, 12, "续读")
    note = annotation(book["bookUrl"] + "/0", "批注", "开篇", nonce=7)
    replace(marks(a, book), [note])
    a.sync()
    requests.clear()
    assert b.require("transfer_webdav_book", **transfer)["cached"] and not requests
    assert resume(b, cloud) == dict(status="checked", position=True, annotations=True)
    assert sorted(requests) == sorted([("GET", DOMAIN), ("GET", ANNOTATIONS)]), requests
    assert b.position(cloud)["offset"] == 12 and items(marks(b, cloud)) == [note]
    assert b.shelf()[0]["remoteFile"]
    requests.clear()
    b.config.unlink()
    assert b.require("transfer_webdav_book", **transfer)["cached"] and not requests
    print("temporary cloud cache: one download, no second transfer, subsequent refresh, offline re-open passed")


if __name__ == "__main__":
    calls = []
    original = AnnotationDav.authorize

    def track(self):
        calls.append((self.command, self.path))
        return original(self)

    with TemporaryDirectory() as folder, server() as http, patch.object(AnnotationDav, "authorize", track):
        exercise(Path(folder), Path(sys.argv[1]).resolve(), http, calls)
    with TemporaryDirectory() as folder, server() as http, patch.object(AnnotationDav, "authorize", track):
        cached_book(Path(folder), Path(sys.argv[1]).resolve(), http, calls)
