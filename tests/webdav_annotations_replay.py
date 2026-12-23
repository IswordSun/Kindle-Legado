"""Replay the Kindle annotation domain across independent reading libraries."""

import argparse
from contextlib import contextmanager
from fcntl import LOCK_EX, flock
from http.server import ThreadingHTTPServer
import json
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread

from webdav_replay import Dav, Device, ONLINE, PEER


ANNOTATIONS = "/dav/kindle-legado/legado/annotations_v1.json"
SHELF = "/dav/kindle-legado/legado/shelf_data_v1.json"


class AnnotationDav(Dav):
    def do_GET(self):
        if self.path == SHELF:
            if self.authorize():
                if getattr(self.server, "before_shelf_data", None):
                    action, self.server.before_shelf_data = self.server.before_shelf_data, None
                    action()
                data, version = self.server.shelf_data
                if data is None:
                    self.respond(404)
                else:
                    self.respond(200, json.dumps(data).encode(), ETag=f'"shelf-{version}"')
            return
        if self.path != ANNOTATIONS:
            return super().do_GET()
        if not self.authorize():
            return
        server = self.server
        if server.before_annotations_get:
            action, server.before_annotations_get = server.before_annotations_get, None
            action()
        if server.annotations is None:
            self.respond(404)
        else:
            self.respond(200, json.dumps(server.annotations).encode(), ETag=f'"{server.mark_version}"')

    def do_PUT(self):
        if self.path == SHELF:
            if self.authorize():
                data, version = self.server.shelf_data
                if data is None:
                    assert self.headers["If-None-Match"] == "*"
                else:
                    assert self.headers["If-Match"] == f'"shelf-{version}"'
                body = self.rfile.read(int(self.headers["Content-Length"]))
                self.server.shelf_data = (json.loads(body), version + 1)
                self.respond(201)
            return
        if self.path != ANNOTATIONS:
            return super().do_PUT()
        if not self.authorize():
            return
        server = self.server
        submitted = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if server.mark_race:
            server.mark_race = False
            server.mark_version += 1
        status = 201
        if server.annotations is None:
            assert self.headers.get("If-None-Match") == "*"
        elif self.headers.get("If-Match") != f'"{server.mark_version}"':
            status = 412
        if status != 201:
            server.mark_rejected += 1
            self.respond(status)
            return
        server.annotations = submitted
        server.mark_version += 1
        if server.drop_mark_put:
            server.drop_mark_put = False
        else:
            self.respond(201)


@contextmanager
def server():
    with ThreadingHTTPServer(("127.0.0.1", 0), AnnotationDav) as http:
        http.version = http.rejected = http.snapshot_reads = http.weak_reads_remaining = 0
        http.data = http.before_get = http.drop_put = None
        http.weak = http.race = http.interrupt_file = False
        http.collections, http.files = set(), {}
        http.cloud_files, http.locations = {}, {}
        http.annotations = http.before_annotations_get = None
        http.shelf_data = (None, 0)
        http.mark_version = http.mark_rejected = 0
        http.mark_race = http.drop_mark_put = False
        thread = Thread(target=http.serve_forever, daemon=True)
        thread.start()
        try:
            yield http
        finally:
            http.shutdown()
            thread.join()


def annotation(chapter, note, text, start=15, bookmark=False, nonce=None):
    mark = dict(chapter=chapter, document="123456789abcdef0", start=start,
                end=start if bookmark else start + len(text.encode()), quote=text, note=note,
                before="", after="", uniqueQuote=True)
    if nonce is not None:
        mark["syncNonce"] = f"{nonce:032x}"
    return mark


def marks(device, book):
    return device.progress / f"{book['id']}.json.annotations.json"


def items(path):
    return json.loads(path.read_text())["items"] if path.exists() else []


def replace(path, entries):
    content = json.loads(path.read_text()) if path.exists() else dict(version=1, androidImports=[], items=[])
    content["items"] = entries
    path.write_text(json.dumps(content, ensure_ascii=False))


def same(path, notes):
    assert sorted(mark["note"] for mark in items(path)) == sorted(notes), items(path)

def automatic_lifecycle(root, worker, http):
    a, b = (Device(root / name, worker, http) for name in ("first", "second"))
    sync = lambda device, **flags: device.require("sync_webdav", config=str(device.config),
                                                  progress=str(device.progress), background=True, **flags)
    raw = "第一章 出发\n\n阅读设备之间自动同步。\n"
    (a.books / "自动同步.txt").write_text(raw)
    assert a.require("import_local_books", inbox=str(a.inbox))["added"] == 1
    [local] = a.shelf()
    selection = dict(id=local["id"], binding=local["bindingId"])
    response = a.require("shelf_edit", edit=dict(action="create", name="测试分组"))
    [group] = response["groups"]
    a.require("shelf_edit", edit=dict(action="set_membership", group=group["id"], present=True, books=[selection]))
    chapter = local["bookUrl"] + "/0"
    a.save_position(local, 3, "阅读")
    note = annotation(chapter, "第一台的笔记", "阅读", start=3, nonce=1)
    replace(marks(a, local), [note])
    assert sync(a, shelf_data=True)["status"] == "synced"
    assert a.require("publish_webdav_books", config=str(a.config))["uploaded"] == 1
    assert a.require("publish_webdav_books", config=str(a.config))["uploaded"] == 0
    assert http.cloud_files == {"自动同步.txt": raw.encode()}
    assert sync(b, shelf_data=True)["shelfData"]["changed"]
    shelf = b.require("shelf_view")
    [cloud] = shelf["books"]
    assert cloud["remoteFile"] and cloud["groupMask"] == 1 and shelf["groups"] == [group]
    assert not marks(b, cloud).exists()

    result = b.require("transfer_webdav_book", config=str(b.config), progress=str(b.progress),
                       upload=False, temporary=True, **selection)
    assert result["status"] == "downloaded" and result["synced"], result
    assert b.shelf()[0]["remoteFile"] and b.position(cloud)["offset"] == 3
    assert items(marks(b, cloud)) == [note]
    b.save_position(cloud, 9, "设备之间")
    bookmark = annotation(chapter, "", "设备", start=9, bookmark=True, nonce=2)
    replace(marks(b, cloud), [note, bookmark])
    assert sync(b, checkpoint=True)["annotations"]["status"] == "synced"
    assert sync(a)["positions"] == 1 and a.position(local)["offset"] == 9
    assert bookmark in items(marks(a, local))
    a.save_position(local, 15, "自动")
    newer = annotation(chapter, "回书架保存", "自动", start=15, nonce=3)
    replace(marks(a, local), [note, bookmark, newer])
    sync(a, shelf_data=True)
    assert sync(b, checkpoint=True)["positions"] == 0
    assert b.position(cloud)["offset"] == 9 and newer not in items(marks(b, cloud))
    sync(b)
    assert b.position(cloud)["offset"] == 15 and newer in items(marks(b, cloud))
    # Removing only the note keeps the original underline, including its exact byte range.
    underline = {**newer, "note": "", "syncNonce": "d" * 32}
    replace(marks(b, cloud), [note, bookmark, underline])
    assert sync(b, checkpoint=True)["annotations"]["status"] == "synced"
    sync(a)
    assert underline in items(marks(a, local)) and newer not in items(marks(a, local))
    replace(marks(a, local), [note, bookmark])
    sync(a)
    sync(b)
    assert len(items(marks(b, cloud))) == 2 and note in items(marks(b, cloud)) and bookmark in items(marks(b, cloud))
    # Older shelves may still have a book in multiple groups. Unlink only
    # the open group on the remote shelf, then check the original device.
    groups = a.require("shelf_edit", edit=dict(action="create", name="保留分组"))["groups"]
    other = next(g for g in groups if g["id"] != group["id"])
    a.require("shelf_edit", edit=dict(action="set_membership", group=other["id"], present=True, books=[selection]))
    sync(a, shelf_data=True)
    sync(b, shelf_data=True)
    assert b.require("shelf_view")["books"][0]["groupMask"] == 3
    for removed, remaining in [(group, [other]), (other, [])]:
        b.require("shelf_edit", edit=dict(action="set_membership", group=removed["id"], present=False, books=[selection]))
        sync(b, shelf_data=True)
        sync(a, shelf_data=True)
        for device, original in [(a, local), (b, cloud)]:
            view = device.require("shelf_view")
            [book] = view["books"]
            assert book["bindingId"] == original["bindingId"] and len(view["groups"]) == 2
            assert [g for i, g in enumerate(view["groups"]) if book["groupMask"] & (1 << i)] == remaining
            assert device.position(book)["offset"] == 15
            assert note in items(marks(device, book)) and bookmark in items(marks(device, book))
    assert http.cloud_files == {"自动同步.txt": raw.encode()}
    (a.books / "另一本.txt").write_text("自动同步缓存轮换验收。\n")
    assert a.require("import_local_books", inbox=str(a.inbox))["added"] == 1
    another = next(book for book in a.shelf() if book["id"] != local["id"])
    sync(a, shelf_data=True)
    assert a.require("publish_webdav_books", config=str(a.config))["uploaded"] == 1
    sync(b, shelf_data=True)
    assert b.require("transfer_webdav_book", config=str(b.config), progress=str(b.progress), upload=False,
                     temporary=True, id=another["id"], binding=another["bindingId"])["status"] == "downloaded"
    assert not (b.state / "books" / local["bookUrl"].rsplit("/", 1)[-1]).exists()
    assert b.require("transfer_webdav_book", config=str(b.config), progress=str(b.progress),
                     upload=False, temporary=True, **selection)["status"] == "downloaded"
    config = b.config.read_bytes()
    b.config.unlink()
    assert b.require("transfer_webdav_book", config=str(b.config), progress=str(b.progress),
                     upload=False, temporary=True, **selection)["status"] == "downloaded"
    b.config.write_bytes(config)
    assert b.require("keep_webdav_book", **selection)["status"] == "downloaded"
    assert not next(book for book in b.shelf() if book["id"] == local["id"]).get("remoteFile")
    print("Automatic WebDAV lifecycle: group, original, transient read, pin, progress and notes in both directions")


def exercise(root, worker, http, reader=None):
    a, b = (Device(root / name, worker, http) for name in ("a", "b"))
    for device in (a, b):
        for book in (ONLINE, PEER):
            device.require("add_book", book=book)
    book_a = next(book for book in a.shelf() if book["source"] == ONLINE["source"])
    book_b = next(book for book in b.shelf() if book["source"] == ONLINE["source"])
    pa, pb = marks(a, book_a), marks(b, book_b)
    untouched = marks(b, next(book for book in b.shelf() if book["source"] == PEER["source"]))
    chapter = "https://example.test/book/1"
    base = annotation(chapter, "旧笔记", "这是一条划线。")
    bookmark = annotation(chapter, "书签备注", "这是一处书签。", start=109, bookmark=True)
    replace(pa, [base, bookmark])
    assert a.sync()["annotations"]["status"] == "synced"
    assert b.sync()["annotations"]["received"] == 2
    assert items(pb) == [base, bookmark] or items(pb) == [bookmark, base]
    assert not untouched.exists()
    first_version = http.mark_version
    assert b.sync()["annotations"]["received"] == 0 and http.mark_version == first_version

    # Dropping one damaged item while retaining its observed revision would
    # tell WebDAV to delete the healthy copy still on the other device.
    replace(pb, [base, {"quote": "broken"}])
    original = pb.read_bytes()
    assert b.sync()["annotations"]["status"] == "partial"
    assert pb.read_bytes() == original and http.mark_version == first_version
    if reader:
        subprocess.run([reader, "--repair-notes", str(pb).removesuffix(".annotations.json")], check=True)
        [backup] = pb.parent.glob(pb.name + ".bak-*")
        assert backup.read_bytes() == original
    else:
        pb.write_text(json.dumps({"version": 1, "items": [base]}))
    assert items(pb) == [base] and "webdavObserved" not in json.loads(pb.read_bytes())
    assert b.sync()["annotations"]["received"] == 1 and http.mark_version == first_version
    assert a.sync()["annotations"]["received"] == 0 and bookmark in items(pa) and bookmark in items(pb)

    # Independent offline edits both survive, even though each replaces the same older revision.
    left = {**base, "note": "甲设备编辑", "syncNonce": "a" * 32}
    right = {**base, "note": "乙设备编辑", "syncNonce": "b" * 32}
    replace(pa, [left, bookmark])
    replace(pb, [right, bookmark])
    a.sync()
    http.mark_race = True
    assert b.sync()["annotations"]["received"] == 1 and http.mark_rejected == 1
    profile = json.loads(a.config.read_text())
    a.config.write_text(json.dumps({**profile, "autoSync": True}))
    with (a.state / "kindle-reading.lock").open("w") as reader:
        flock(reader, LOCK_EX)
        assert a.sync(background=True)["annotations"]["status"] == "deferred"
        same(pa, ["甲设备编辑", "书签备注"])
    a.sync(background=True)
    same(pa, ["甲设备编辑", "乙设备编辑", "书签备注"])
    same(pb, ["甲设备编辑", "乙设备编辑", "书签备注"])

    replace(pa, [right])
    a.sync()
    b.sync()
    assert items(pa) == items(pb) == [right]
    replace(pa, [right, {**bookmark, "syncNonce": "c" * 32}])
    assert a.sync()["annotations"]["status"] == "synced"
    assert b.sync()["annotations"]["received"] == 1
    same(pb, ["乙设备编辑", "书签备注"])

    # A lost PUT reply followed by a local deletion must not bring the mark back.
    new = annotation(chapter, "后来删除", "临时划线。", start=220, nonce=4)
    replace(pa, [*items(pa), new])
    http.drop_mark_put = True
    assert a.sync()["annotations"]["status"] == "failed"
    replace(pa, [item for item in items(pa) if item != new])
    a.sync()
    b.sync()
    same(pb, ["乙设备编辑", "书签备注"])

    # A reader may save after capture. Keep its newer file and retry the remote apply later.
    during = annotation(chapter, "同步途中编辑", "正文还在阅读。", start=370, nonce=5)
    http.before_annotations_get = lambda: replace(pb, [during, *items(pb)])
    assert b.sync()["annotations"]["status"] == "partial"
    assert during in items(pb) and during not in items(pa)
    b.sync()
    a.sync()
    same(pa, ["乙设备编辑", "书签备注", "同步途中编辑"])

    # An EPUB/TXT position is bound to its original file. Leave remote marks pending until installation.
    filename = "离线标注.txt"
    (a.books / filename).write_text("第一章 归来\n第一段还可以在另一台 Kindle 上继续读。\n")
    assert a.require("import_local_books", inbox=str(a.inbox))["added"] == 1
    local = next(book for book in a.shelf() if book["name"] == "离线标注")
    anchored = annotation(local["bookUrl"] + "/0", "本地书笔记", "第一段", start=0, nonce=6)
    replace(marks(a, local), [anchored])
    assert a.transfer(local, True)["annotations"]["status"] == "synced"
    b.sync()
    cloud = next(book for book in b.shelf() if book["id"] == local["id"])
    assert cloud["remoteFile"] and not marks(b, cloud).exists()
    assert b.transfer(cloud, False)["annotations"]["received"] == 1
    assert items(marks(b, cloud)) == [anchored]

    same_highlight = annotation(chapter, "", "两台都划了这句。", start=790, nonce=7)
    replace(pa, [*items(pa), same_highlight])
    replace(pb, [*items(pb), {**same_highlight, "syncNonce": "8" * 32}])
    a.sync()
    b.sync()
    a.sync()
    assert sum(item["quote"] == same_highlight["quote"] for item in items(pa)) == 1
    assert sum(item["quote"] == same_highlight["quote"] for item in items(pb)) == 1

    prior = pa.read_bytes()
    remote = http.annotations["books"][book_a["bindingId"]]["marks"]
    live_id = next(key for key, value in remote.items() if value is not None)
    remote[live_id]["note"] = "校验不匹配"
    assert a.sync()["annotations"]["status"] == "failed" and pa.read_bytes() == prior
    print("Kindle marks: bidirectional notes, bookmarks, deletion, re-add, ETag retry, lost reply, active reader and local file delivery passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=lambda path: Path(path).resolve())
    parser.add_argument("--reader", type=lambda path: Path(path).resolve())
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-mark-sync-") as directory, server() as http:
        exercise(Path(directory), args.worker, http, args.reader)
    with TemporaryDirectory(prefix="kindle-auto-sync-") as directory, server() as http:
        automatic_lifecycle(Path(directory), args.worker, http)
