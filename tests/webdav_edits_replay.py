"""Replay shelf, source and custom-cover edits with two independent Kindle states."""

import argparse
from base64 import b64decode
from hashlib import sha256
import json
from pathlib import Path
from struct import pack, unpack
from tempfile import TemporaryDirectory
from zlib import compress, crc32

from source_replay import make_sources
from webdav_annotations_replay import annotation, marks, server
from webdav_replay import Device, ONLINE, PEER, THUMBNAILS


def png(shade):
    def chunk(kind, data):
        return pack(">I", len(data)) + kind + data + pack(">I", crc32(kind + data))

    row = b"\0" + bytes([shade, 0, 100]) * 480
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", pack(">IIBBBBB", 480, 720, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", compress(row * 720)) + chunk(b"IEND", b""))


class Local(Device):
    @staticmethod
    def write(path, data):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)

    @staticmethod
    def read(path):
        return path.read_bytes()


def sync(device, **flags):
    result = device.require("sync_webdav", config=str(device.config), progress=str(device.progress),
                            background=True, shelf_data=True, **flags)
    assert result["status"] == "synced" and result.get("shelfData", {}).get("status", "synced") == "synced", result
    return result


def ref(book):
    return {"id": book["id"], "binding": book["bindingId"]}


def cover(device, book, shade):
    edit = dict(action="reset")
    if shade is not None:
        device.write(device.inbox / "covers/sample.png", png(shade))
        edit = dict(action="choose", name="sample.png")
    status = device.require("set_shelf_cover", inbox=str(device.inbox), edit=edit, **ref(book))
    assert status["status"] == ("reset" if shade is None else "saved"), status


def roundtrip(a, b, http):
    first, second = make_sources("https://example.test")
    imported = a.require("import", sources=[first, second])
    file, other = imported["files"]
    online = dict(ONLINE, source=file)
    origin = a.require("add_book", book=online)
    anchor = dict(version=1, source=file, toc=online["tocUrl"], chapter=online["bookUrl"] + "/0",
                  document="0000000000000000", offset=12, context="海港", px=42)
    a.write(a.bookmark(online), json.dumps(anchor).encode())
    mark = annotation(anchor["chapter"], "保留笔记", "海港", start=12, nonce=8)
    a.write(marks(a, origin), json.dumps(dict(version=1, androidImports=[], items=[mark])).encode())
    sync(a)
    assert sync(b)["shelfData"]["sources"] == 2
    assert {r["source"] for r in b.require("sources")} == {file, other}
    changed = dict(first, bookSourceName="Renamed", searchUrl="/new?q={{key}}")
    assert a.require("import", sources=changed)["updated"] == 1
    b.require("set_source", source=file, enabled=False)
    sync(a)
    assert sync(b)["shelfData"]["updated"] == 1
    assert sync(a)["shelfData"]["updated"] == 1
    for d in a, b:
        row = next(r for r in d.require("sources") if r["source"] == file)
        assert row["name"] == "Renamed" and not row["enabled"], row
    assert http.shelf_data[0]["sources"][first["bookSourceUrl"]]["searchUrl"] == changed["searchUrl"]
    print("Rule update + offline toggle merged without renaming the book binding")

    assert b.require("delete_sources", sources=[file, other])["removed"] == 2
    sync(b)
    assert sync(a)["shelfData"]["removed"] == 2
    assert not a.require("sources") and not http.shelf_data[0]["sources"] and a.shelf()
    assert a.require("import", sources=first)["added"] == 1
    sync(a)
    assert sync(b)["shelfData"]["sources"] == 1
    assert [r["source"] for r in b.require("sources")] == [file]
    print("Batch source delete + intentional reimport passed")

    a.require("remove_book", **ref(origin))
    sync(a)
    assert sync(b)["removed"] == 1 and not b.shelf()
    assert json.loads(b.read(b.bookmark(online)))["offset"] == 12
    assert json.loads(b.read(marks(b, origin)))["items"][0]["note"] == "保留笔记"
    b.require("add_book", book=online)
    peer = b.require("add_book", book=PEER)
    sync(b)
    assert sync(a)["added"] == 2
    a.require("shelf_edit", edit=dict(action="remove", books=[ref(origin), ref(peer)]))
    sync(a)
    assert sync(b)["removed"] == 2 and not b.shelf()
    print("Removal, re-add, retained progress/notes and bulk removal passed")

    raw = "第一章 出发\n\n海风穿过港口。\n".encode()
    a.write(a.books / "sample.txt", raw)
    assert a.require("import_local_books", inbox=str(a.inbox))["added"] == 1
    [local] = a.shelf()
    cover(a, local, 45)
    sync(a)
    assert sync(b)["customCovers"] == 1
    [cloud] = b.shelf()
    name = local["id"] + ".img"
    assert cloud["remoteFile"] and cloud["coverFile"] == name
    assert a.read(a.state / "covers" / name) == png(45)
    received = b.read(b.state / "covers" / name)
    assert unpack(">II", received[16:24]) == (360, 540)
    assert received == b64decode(json.loads(http.covers[THUMBNAILS + sha256(received).hexdigest() + ".json"][1]))
    assert not http.files and not http.cloud_files
    cover(b, cloud, 200)
    sync(b)
    assert sync(a)["customCovers"] == 1
    assert a.read(a.state / "covers" / name) not in (received, png(45))
    cover(a, local, None)
    sync(a)
    assert sync(b)["customCovers"] == 1 and not b.shelf()[0].get("coverFile")
    assert not sync(a)["changed"] and not sync(b)["changed"]
    print("Custom cover on cloud-only book, reverse replacement, reset and idle replay passed")

    assert a.require("publish_webdav_books", config=str(a.config))["uploaded"] == 1
    assert a.require("remove_book", **ref(local), delete_local=True)["deletedLocal"]
    sync(a)
    sync(b)
    assert b.shelf() and not a.shelf() and raw in http.cloud_files.values()
    print("Deleting a device copy preserved the other shelf and original")


def retry_and_upgrade(root, worker):
    with server() as http:
        a, b, c = (Local(root / name, worker, http) for name in "abc")
        one = a.require("add_book", book=ONLINE)
        two = a.require("add_book", book=PEER)
        sync(a)
        sync(b)
        # The archive on 0.6.1 predates explicit, account-bound removal records.
        b.require("remove_book", **ref(one))
        (b.state / "kindle-shelf_edits_v1.json").unlink()
        b.write(b.state / "covers" / (two["id"] + ".img"), png(80))
        sync(b)
        assert sync(a)["customCovers"] == 1 and len(a.shelf()) == 2 and len(b.shelf()) == 1
        sync(c)

        cover(a, one, 5)
        cover(a, two, 180)
        sync(a)
        index = json.loads(http.covers["/dav/kindle-legado/legado/cover_edits_v1.json"][1])
        path = THUMBNAILS + index[two["id"]]["value"] + ".json"
        original = http.covers[path]
        prior = c.read(c.state / "covers" / (two["id"] + ".img"))
        http.covers[path] = (original[0], b'"AAAA"')
        response = sync(c)
        assert response["coversFailed"] and response["customCovers"] == 1
        assert c.read(c.state / "covers" / (two["id"] + ".img")) == prior
        http.covers[path] = original
        assert sync(c)["customCovers"] == 1
        assert c.read(c.state / "covers" / (two["id"] + ".img")) != prior

        # Another writer removed the second book between our GET and PUT.
        a.require("remove_book", **ref(one))
        path = "/dav/kindle-legado/legado/shelf_edits_v1.json"
        http.edit_race = (path, {two["bindingId"]: {"revision": 1, "value": True}})
        flags = c.inbox / "webdav-sync.json"
        c.write(flags, b'{"library":false}')
        assert sync(a)["removed"] == 1 and not a.shelf()
        assert set(json.loads(http.covers[path][1])) == {one["id"], two["id"]}
        sync(c)
        assert len(c.shelf()) == 2
        c.write(flags, b'{}')
        assert sync(c)["removed"] == 2 and not c.shelf()
        assert not sync(c)["changed"]
        print("0.6.1 archive, legacy cover, damaged image, retry, 412 merge and library opt-out passed")


def stale_sources(root, worker):
    with server() as http:
        a, b, c = (Local(root / name, worker, http) for name in "abc")
        first, _ = make_sources("https://example.test")
        [name] = a.require("import", sources=first)["files"]
        sync(a)
        sync(b)
        b.require("import", sources=dict(first, bookSourceName="Offline B"))
        a.require("import", sources=dict(first, bookSourceName="Changed A"))
        sync(a)
        assert sync(b)["shelfData"]["conflicts"] == 1
        assert b.require("sources")[0]["name"] == "Changed A"
        assert sync(c)["shelfData"]["sources"] == 1 and c.require("sources")[0]["source"] == name

        # The cloud request is in flight when a local source is toggled.
        http.before_shelf_data = lambda: b.require("set_source", source=name, enabled=False)
        result = b.require("sync_webdav", config=str(b.config), progress=str(b.progress),
                           background=True, shelf_data=True)
        assert result["shelfData"]["status"] == "failed" and not b.require("sources")[0]["enabled"]
        sync(b)
        sync(a)
        assert not a.require("sources")[0]["enabled"]
        flags = b.inbox / "webdav-sync.json"
        b.write(flags, b'{"shelfData":false}')
        a.require("delete_sources", sources=[name])
        sync(a)
        sync(b)
        assert b.require("sources")
        c.require("import", sources=dict(first, bookSourceName="Offline C"))
        assert sync(c)["shelfData"]["removed"] == 1
        assert not c.require("sources") and not http.shelf_data[0]["sources"]
        b.write(flags, b'{}')
        assert sync(b)["shelfData"]["removed"] == 1
        renamed = dict(first, bookSourceName="Different name")
        assert b.require("import", sources=renamed)["files"] == [name]
        sync(b)
        assert sync(a)["shelfData"]["sources"] == 1
        assert a.require("sources")[0]["source"] == name and a.require("sources")[0]["name"] == "Different name"
        print("Source race, stale offline rule, opt-out, conflict policy and renamed re-import passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=lambda path: Path(path).resolve())
    args = parser.parse_args()
    with TemporaryDirectory() as tmp, server() as http:
        roundtrip(Local(Path(tmp) / "a", args.worker, http), Local(Path(tmp) / "b", args.worker, http), http)
    with TemporaryDirectory() as tmp:
        retry_and_upgrade(Path(tmp) / "retry", args.worker)
        stale_sources(Path(tmp) / "sources", args.worker)
