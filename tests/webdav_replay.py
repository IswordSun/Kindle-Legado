"""Exercise WebDAV shelf and bookmark sync with two independent Kindle states."""

import argparse
from base64 import b64decode, b64encode
from contextlib import contextmanager
from datetime import date, timedelta
from fcntl import LOCK_EX, flock
from hashlib import md5, sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import shutil
from struct import pack, unpack
import subprocess
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import quote, unquote
from zlib import compress, crc32

from source_replay import request
from local_fb2_replay import fb2, zipped_fb2


DOMAIN = "/dav/kindle-legado/legado/library_v1.json"
ORDER = "/dav/kindle-legado/legado/shelf_order_v1.json"
STATS = "/dav/kindle-legado/legado/reading_stats_v1.json"
FILES = "/dav/kindle-legado/legado/files_v1/"
CLOUD_FILES = "/dav/legado/books/"
LOCATIONS = "/dav/kindle-legado/legado/book_file_"
COVERS = "/dav/kindle-legado/legado/shelf_covers_v1.json"
EDITS = {f"/dav/kindle-legado/legado/{kind}_edits_v1.json" for kind in ("shelf", "source", "cover")}
THUMBNAILS = "/dav/kindle-legado/legado/cover_thumbnail_"
ANCESTORS_MISSING = b'<D:error xmlns:D="DAV:" xmlns:S="urn:nutstore"><S:exception>AncestorsNotFound</S:exception></D:error>'
UNRELATED_CONFLICT = b'<D:error xmlns:D="DAV:" xmlns:S="urn:nutstore"><S:exception>Conflict</S:exception></D:error>'
ONLINE = {
    "name": "同名书", "author": "甲", "source": "sample.legado.json",
    "bookUrl": "https://example.test/book", "tocUrl": "https://example.test/book/toc",
}
PEER = {**ONLINE, "source": "peer.legado.json", "bookUrl": "https://peer.test/book",
        "tocUrl": "https://peer.test/book/toc"}


def binding_id(book):
    identity = json.dumps([book["source"], book["bookUrl"]], ensure_ascii=False, separators=(",", ":"))
    return md5(identity.encode()).hexdigest()


class Dav(BaseHTTPRequestHandler):
    credentials = b"reader:example"

    def log_message(self, *args):
        pass

    def respond(self, status, body=b"", **headers):
        self.send_response(status)
        for name, value in headers.items():
            for field in value if isinstance(value, tuple) else (value,):
                self.send_header(name, field)
        self.end_headers()
        self.wfile.write(body)

    def authorize(self):
        credentials = getattr(self.server, "credentials", self.credentials)
        authenticated = self.headers.get("Authorization") == "Basic " + b64encode(credentials).decode()
        if not authenticated:
            self.respond(401, **{"WWW-Authenticate": 'Basic realm="Kindle-Legado test"'})
        return authenticated

    def do_PROPFIND(self):
        if self.authorize():
            if self.path == "/dav/":
                self.respond(getattr(self.server, "base_status", 207))
            elif self.path == CLOUD_FILES and self.headers.get("Depth") == "1":
                rows = ''.join(f'<response><href>{quote(self.path+name)}</href>'
                               '<propstat><prop><resourcetype/></prop>'
                               '<status>HTTP/1.1 200 OK</status></propstat></response>'
                               for name in self.server.cloud_files)
                self.respond(207, f'<multistatus xmlns="DAV:">{rows}</multistatus>'.encode())
            else:
                self.respond(207 if self.path in self.server.collections else 404)

    def do_MKCOL(self):
        if self.authorize():
            assert self.path in {"/dav/kindle-legado/", "/dav/kindle-legado/legado/", FILES, "/dav/legado/", CLOUD_FILES}, self.path
            self.server.collections.add(self.path)
            self.respond(201)

    def snapshot_etag(self):
        return f"revision-{self.server.version}" if getattr(self.server, "bare_etag", False) else f'"{self.server.version}"'

    def do_GET(self):
        if not self.authorize():
            return
        if self.path in EDITS or self.path == COVERS or self.path.startswith(THUMBNAILS):
            self.server.__dict__.setdefault("cover_reads", []).append(self.path)
            entry = self.server.__dict__.setdefault("covers", {}).get(self.path)
            if entry is None:
                self.respond(404)
            else:
                version, data = entry
                self.respond(200, data, ETag=f'"cover-{version}"')
            return
        if self.path == ORDER:
            order = getattr(self.server, "shelf_order", None)
            if order is None:
                self.respond(404)
            else:
                self.respond(200, json.dumps(order).encode(), ETag=f'"order-{self.server.order_revision}"')
            return
        if self.path == STATS:
            revision, data = getattr(self.server, "reading_stats", (0, b""))
            if revision:
                self.respond(200, data, ETag=f'"stats-{revision}"')
            else:
                self.respond(404)
            return
        if self.path.startswith((FILES, CLOUD_FILES)):
            cloud = self.path.startswith(CLOUD_FILES)
            files = self.server.__dict__.setdefault("cloud_files", {}) if cloud else self.server.files
            data = files.get(unquote(self.path).removeprefix(CLOUD_FILES if cloud else FILES))
            if data is None:
                self.respond(404)
            else:
                self.respond(200, data[:8] if self.server.interrupt_file else data,
                             **{"Content-Length": len(data)})
            return
        if self.path.startswith(LOCATIONS):
            entry = self.server.__dict__.setdefault("locations", {}).get(self.path)
            if entry is None:
                self.respond(404)
            else:
                version, data = entry
                self.respond(200, data, ETag=f'"book-{version}"')
            return
        if self.path != DOMAIN:
            self.respond(404)
            return
        self.server.snapshot_reads += 1
        conflict = getattr(self.server, "snapshot_conflict", None)
        if conflict is None and getattr(self.server, "nutstore", False) and self.path.rsplit("/", 1)[0] + "/" not in self.server.collections:
            conflict = ANCESTORS_MISSING
        if conflict is not None:
            self.respond(409, conflict, **{"Content-Type": "application/xml; charset=utf-8"})
            return
        if self.server.before_get is not None:
            callback, self.server.before_get = self.server.before_get, None
            callback()
        if self.server.data is None:
            self.respond(404)
        else:
            etag = self.snapshot_etag()
            weak = self.server.weak or self.server.weak_reads_remaining > 0
            if self.server.weak_reads_remaining:
                self.server.weak_reads_remaining -= 1
            forced = getattr(self.server, "forced_etag", None)
            self.respond(200, json.dumps(self.server.data).encode(),
                         ETag=forced if forced is not None else ("W/" + etag if weak else etag))

    def do_PUT(self):
        if not self.authorize():
            return
        server = self.server
        raw = self.rfile.read(int(self.headers["Content-Length"]))
        if getattr(server, "read_only", False):
            self.respond(403)
            return
        if self.path in EDITS or self.path == COVERS or self.path.startswith(THUMBNAILS):
            covers = server.__dict__.setdefault("covers", {})
            race = getattr(server, "edit_race", None)
            if race and self.path == race[0]:
                server.edit_race = None
                covers[self.path] = (1, json.dumps(race[1]).encode())
            version, _ = covers.get(self.path, (0, None))
            valid = (self.headers.get("If-Match") == f'"cover-{version}"' if version
                     else self.headers.get("If-None-Match") == "*")
            if not valid:
                self.respond(412)
                return
            covers[self.path] = (version + 1, raw)
            self.respond(201)
            return
        if self.path == ORDER:
            revision = getattr(server, "order_revision", 0)
            expected = (self.headers.get("If-Match") == f'"order-{revision}"' if revision
                        else self.headers.get("If-None-Match") == "*")
            if not expected:
                self.respond(412)
                return
            server.shelf_order = json.loads(raw)
            server.order_revision = revision + 1
            self.respond(201)
            return
        if self.path == STATS:
            revision, _ = getattr(server, "reading_stats", (0, b""))
            expected = (self.headers.get("If-Match") == f'"stats-{revision}"' if revision
                        else self.headers.get("If-None-Match") == "*")
            if getattr(server, "replay_stats_conflict", False):
                server.replay_stats_conflict = False
                expected = False
            if not expected:
                self.respond(412)
                return
            server.reading_stats = (revision + 1, raw)
            self.respond(201)
            return
        if self.path.startswith(FILES):
            assert FILES in server.collections and self.headers.get("If-None-Match") == "*"
            filename = self.path.removeprefix(FILES)
            if filename in server.files:
                self.respond(412)
                return
            assert sha256(raw).hexdigest() == filename.split(".")[0], filename
            server.files[filename] = raw
            self.respond(201)
            return
        if self.path.startswith(CLOUD_FILES):
            assert CLOUD_FILES in server.collections and self.headers.get("If-None-Match") == "*"
            name = unquote(self.path.removeprefix(CLOUD_FILES))
            files = server.__dict__.setdefault("cloud_files", {})
            if name in files:
                self.respond(412)
            else:
                files[name] = raw
                self.respond(201)
            return
        if self.path.startswith(LOCATIONS):
            locations = server.__dict__.setdefault("locations", {})
            version, _ = locations.get(self.path, (0, None))
            if (self.headers.get("If-Match") == f'"book-{version}"' if version else
                self.headers.get("If-None-Match") == "*"):
                locations[self.path] = (version + 1, raw)
                self.respond(201)
            else:
                self.respond(412)
            return
        assert self.path == DOMAIN
        status = getattr(server, "snapshot_put_status", None)
        if status is not None:
            self.respond(status)
            return
        submitted = json.loads(raw)
        if server.race:
            server.race = False
            server.data["books"][binding_id(PEER)] = {
                "name": PEER["name"], "author": PEER["author"],
                "binding": {key: PEER[key] for key in ("source", "bookUrl", "tocUrl")}, "positions": {},
            }
            server.version += 1
        if hasattr(server, "conditions"):
            server.conditions.append((self.headers.get("If-Match"), self.headers.get("If-None-Match")))
        if server.data is None:
            assert self.headers.get("If-None-Match") == "*"
        elif self.headers.get("If-Match") != self.snapshot_etag():
            server.rejected += 1
            self.respond(412)
            return
        drop, server.drop_put = server.drop_put, None
        if drop == "before":
            return
        server.data = submitted
        server.version += 1
        if drop is None:
            self.respond(201)


@contextmanager
def server():
    with ThreadingHTTPServer(("127.0.0.1", 0), Dav) as http:
        http.version, http.rejected = 0, 0
        http.data, http.weak, http.race = None, False, False
        http.shelf_order, http.order_revision = None, 0
        http.bare_etag, http.forced_etag, http.conditions = False, None, []
        http.snapshot_reads, http.weak_reads_remaining = 0, 0
        http.collections = set()
        http.before_get = None
        http.drop_put = None
        http.files, http.interrupt_file = {}, False
        http.cloud_files, http.locations = {}, {}
        thread = Thread(target=http.serve_forever, daemon=True)
        thread.start()
        try:
            yield http
        finally:
            http.shutdown()
            thread.join()


class Device:
    def __init__(self, path, worker, http):
        self.state, self.progress, self.inbox = path / "state", path / "progress", path / "inbox"
        self.books = self.inbox / "books"
        self.progress.mkdir(parents=True)
        self.books.mkdir(parents=True)
        self.worker = [str(worker), str(self.state)]
        self.config = self.inbox / "webdav.json"
        self.config.write_text(json.dumps({
            "url": f"http://127.0.0.1:{http.server_port}/dav/",
            "username": "reader", "password": "example", "allowHttp": True,
        }))

    def require(self, op, **fields):
        reply = request(self.worker, op, **fields)
        assert reply["ok"], (op, reply)
        return reply["result"]

    def sync(self, expect_error=False, background=False):
        reply = request(self.worker, "sync_webdav", config=str(self.config), progress=str(self.progress),
                        background=background)
        if expect_error:
            assert not reply["ok"], reply
            return reply
        assert reply["ok"], reply
        return reply["result"]

    def transfer(self, book, upload):
        return self.require("transfer_webdav_book", config=str(self.config), progress=str(self.progress),
                            id=book["id"], binding=book["bindingId"], upload=upload)

    def bookmark(self, book):
        return self.progress / (binding_id(book) + ".json")

    def shelf(self):
        return self.require("shelf")

    def save_position(self, book, offset, context, px=42):
        saved = dict(version=1, source=book["source"], toc=book["tocUrl"],
                     chapter=book["bookUrl"] + "/0", document="0000000000000000",
                     offset=offset, context=context, px=px)
        self.bookmark(book).write_text(json.dumps(saved, ensure_ascii=False))

    def position(self, book):
        return json.loads(self.bookmark(book).read_text())


def credentials(root, worker):
    with server() as http:
        device = Device(root, worker, http)
        config = json.loads(device.config.read_text())
        config.update(username="Reader.Test@Example", password='Aa9^`\\"_~: Z')
        http.credentials = f"{config['username']}:{config['password']}".encode()
        device.config.write_text(json.dumps({"password": config["password"]}))
        assert device.sync() == {"status": "unconfigured"}

        device.require("add_book", book=ONLINE)
        device.save_position(ONLINE, 3, "她把门推开。")
        device.config.write_text(json.dumps({**config, "password": config["password"].lower()}))
        assert device.sync(expect_error=True)["errorCode"] == "WEBDAV_AUTH_FAILED"
        assert http.data is None

        device.config.write_text(json.dumps(config))
        http.read_only = True
        assert device.sync(expect_error=True)["errorCode"] == "WEBDAV_FORBIDDEN"
        assert http.data is None
        http.read_only = False
        assert device.sync()["status"] == "synced" and http.data["books"]


def missing_directory(root, worker):
    with server() as http:
        device = Device(root, worker, http)
        config = {**json.loads(device.config.read_text()), "autoSync": True}
        invalid = {**config, "url": config["url"].replace("/dav/", "/typo/")}
        device.config.write_text(json.dumps(invalid))
        assert device.sync(expect_error=True)["errorCode"] == "WEBDAV_DIRECTORY_MISSING"
        assert device.sync(expect_error=True, background=True)["errorCode"] == "WEBDAV_DIRECTORY_MISSING"
        assert http.data is None and not http.collections
        device.config.write_text(json.dumps(config))
        assert device.sync()["status"] == "synced" and http.data is None
        assert device.sync(background=True)["status"] == "synced" and http.data is None
        device.require("add_book", book=ONLINE)
        device.config.write_text(json.dumps(invalid))
        assert device.sync(expect_error=True)["errorCode"] == "WEBDAV_DIRECTORY_MISSING"
        assert http.data is None and not http.collections


def connection_check(root, worker):
    with server() as http:
        device = Device(root, worker, http)
        config = json.loads(device.config.read_text())
        device.config.write_text(json.dumps({**config, "password": "wrong"}))
        fields = {"config": str(device.config)}
        assert request(device.worker, "check_webdav", **fields)["errorCode"] == "WEBDAV_AUTH_FAILED"

        # An exactly entered account is sent verbatim even when the password is blank.
        config.update(username=" ", password="")
        http.credentials = b" :"
        device.config.write_text(json.dumps(config))
        for status, code in [(403, "WEBDAV_FORBIDDEN"), (404, "WEBDAV_DIRECTORY_MISSING"),
                             (200, "WEBDAV_ENDPOINT_INVALID"), (302, "WEBDAV_ENDPOINT_INVALID")]:
            http.base_status = status
            assert request(device.worker, "check_webdav", **fields)["errorCode"] == code
        http.base_status = 200
        assert device.sync(expect_error=True)["errorCode"] == "WEBDAV_ENDPOINT_INVALID"

        http.base_status = 207
        device.require("add_book", book=ONLINE)
        reads = http.snapshot_reads
        assert device.require("check_webdav", **fields) == {"status": "connected"}
        assert http.snapshot_reads == reads and http.data is None and not http.collections
        assert not (device.state / "kindle-webdav.json").exists()

def nutstore_first_sync(root, worker):
    with server() as http:
        http.nutstore = True
        http.bare_etag = True
        a, b = (Device(root / side, worker, http) for side in ("a", "b"))
        a.require("add_book", book=ONLINE)
        a.save_position(ONLINE, 3, "她把门推开。")
        assert a.require("check_webdav", config=str(a.config)) == {"status": "connected"}
        assert not http.collections
        assert a.sync()["status"] == "synced"
        assert http.conditions == [(None, "*")]
        assert b.sync()["positions"] == 1 and b.position(ONLINE) == a.position(ONLINE)
        a.save_position(ONLINE, 18, "天已经黑了。")
        assert a.sync()["status"] == "synced"
        assert http.conditions[-1] == ("revision-1", None)

        a.save_position(ONLINE, 42, "她听到了脚步声。")
        saved = json.dumps(http.data)
        conditions = list(http.conditions)
        http.snapshot_conflict = UNRELATED_CONFLICT
        reply = a.sync(expect_error=True)
        assert (reply["errorCode"], reply["httpMethod"], reply["httpStatus"]) == ("WEBDAV_DIRECTORY_CONFLICT", "GET", 409)
        assert http.conditions == conditions and json.dumps(http.data) == saved
        http.snapshot_conflict = None
        for status, code in [(429, "WEBDAV_RATE_LIMITED"), (503, "WEBDAV_SERVER_ERROR"),
                             (507, "WEBDAV_STORAGE_FULL"), (412, "WEBDAV_CHANGED")]:
            http.snapshot_put_status = status
            reply = a.sync(expect_error=True)
            assert (reply["errorCode"], reply["httpMethod"], reply["httpStatus"]) == (code, "PUT", status)
            assert json.dumps(http.data) == saved and a.position(ONLINE)["offset"] == 42
        http.snapshot_put_status = None
        assert a.sync()["status"] == "synced"
        assert b.sync()["positions"] == 1 and b.position(ONLINE)["offset"] == 42


def bare_etag_roundtrip(root, worker):
    with server() as http:
        http.bare_etag = True
        a, b = (Device(root / side, worker, http) for side in ("a", "b"))
        a.require("add_book", book=ONLINE)
        a.save_position(ONLINE, 3, "她把门推开。")
        assert a.sync()["status"] == "synced"
        assert b.sync()["positions"] == 1 and b.position(ONLINE) == a.position(ONLINE)

        http.race = True
        version = http.version
        a.save_position(ONLINE, 18, "天已经黑了。")
        assert a.sync()["status"] == "synced"
        assert http.rejected == 1 and binding_id(PEER) in http.data["books"]
        assert http.conditions[:3] == [(None, "*"), (f"revision-{version}", None),
                                       (f"revision-{version + 1}", None)]
        b.sync()
        assert b.position(ONLINE)["offset"] == 18

        b.save_position(ONLINE, 42, "她听到了脚步声。")
        snapshot = json.dumps(http.data)
        writes = len(http.conditions)
        for broken in ("*", "tag,another", "tag not single", 'a"b', "W/revision-4",
                       'w/"revision-4"', ("revision-4", "revision-4")):
            http.forced_etag = broken
            assert b.sync(expect_error=True)["errorCode"] == "WEBDAV_STRONG_ETAG_REQUIRED", broken
            assert json.dumps(http.data) == snapshot and len(http.conditions) == writes
            assert b.position(ONLINE)["offset"] == 42
        http.forced_etag = None
        assert b.sync()["status"] == "synced"
        a.sync()
        assert a.position(ONLINE)["offset"] == 42


def lost_response(root, worker, *, peer_reads):
    with server() as http:
        a, b = (Device(root / letter, worker, http) for letter in ("a", "b"))
        a.require("add_book", book=ONLINE)
        a.save_position(ONLINE, 3, "她把门推开。")
        a.sync()
        b.sync()

        def offsets():
            positions = http.data["books"][binding_id(ONLINE)]["positions"]
            return sorted(anchor["offset"] for anchor in positions.values())

        a.save_position(ONLINE, 18, "天已经黑了。")
        http.drop_put = "after"
        a.sync(expect_error=True)
        assert offsets() == [18]
        if peer_reads:
            b.save_position(ONLINE, 36, "屋里点着灯。", px=53)
            b.sync()
            assert offsets() == [18, 36]

        a.save_position(ONLINE, 42, "她听到了脚步声。")
        http.drop_put = "before"
        a.sync(expect_error=True)
        assert offsets() == ([18, 36] if peer_reads else [18])
        assert a.position(ONLINE)["offset"] == 42
        assert a.sync()["conflicts"] == int(peer_reads)
        assert offsets() == ([36, 42] if peer_reads else [42])
        assert b.sync()["conflicts"] == int(peer_reads)
        assert b.position(ONLINE)["offset"] == (36 if peer_reads else 42)


def background_sync(a, b, http):
    profile = json.loads(a.config.read_text())
    a.config.write_text(json.dumps({**profile, "autoSync": False}))
    assert a.sync(background=True) == {"status": "disabled"}
    a.config.write_text(json.dumps(profile))
    assert a.sync(background=True)["status"] == "synced"
    for device in (a, b):
        profile = json.loads(device.config.read_text())
        profile["autoSync"] = True
        device.config.write_text(json.dumps(profile))

    incoming = a.position(ONLINE)
    a.save_position(ONLINE, incoming["offset"] + 12, "门外传来一声轻响。")
    a.sync()
    original = b.position(ONLINE)
    lock = b.state / "kindle-reading.lock"
    with lock.open("ab") as reading:
        flock(reading, LOCK_EX)
        result = b.sync(background=True)
        assert result["positions"] == 0
        assert b.position(ONLINE) == original
    result = b.sync(background=True)
    assert result["positions"] == 1 and result["changed"]
    assert b.position(ONLINE)["offset"] == incoming["offset"] + 12
    assert b.position(ONLINE)["px"] == original["px"]
    journal = b.state / "kindle-webdav.json"
    written = journal.stat().st_mtime_ns
    assert not b.sync(background=True)["changed"]
    assert journal.stat().st_mtime_ns == written

    # The reader can move again while an earlier snapshot is in flight.
    with lock.open("ab") as reading:
        flock(reading, LOCK_EX)
        b.save_position(ONLINE, 71, "桥对面还亮着。")
        http.before_get = lambda: b.save_position(ONLINE, 86, "电话铃响起来。")
        assert not b.sync(background=True)["conflicts"]
        assert b.position(ONLINE)["offset"] == 86
        assert not b.sync(background=True)["conflicts"]
        [saved] = http.data["books"][binding_id(ONLINE)]["positions"].values()
        assert saved["offset"] == 86
    assert a.sync(background=True)["positions"] == 1
    assert a.position(ONLINE)["offset"] == 86


def book_file_transfer(a, b, http):
    novel = "第一章 初见\r\n\r\n檐下落雨。\r\n\r\n第二章 来信\r\n\r\n窗里还亮着灯。"
    raw = b"\xef\xbb\xbf" + novel.encode()
    (a.books / "雨.txt").write_bytes(raw)
    assert a.require("import_local_books", inbox=str(a.inbox))["added"] == 1
    local = next(book for book in a.shelf() if book["source"] == "local-book")
    a.save_position(local, 3, "下落雨。")
    hash_value = sha256(raw).hexdigest()
    original = a.state / "books" / hash_value / "original.txt"
    assert original.read_bytes() == raw
    # Simulate an import from the builds that only kept the normalized text.
    original.unlink()
    assert a.transfer(local, True) == {"status": "original_missing"}
    assert a.require("import_local_books", inbox=str(a.inbox))["unchanged"] == 1
    assert original.read_bytes() == raw
    a.sync()
    assert b.sync()["missingLocal"] == 1
    cloud = next(book for book in b.shelf() if book["id"] == local["id"])
    assert cloud["remoteFile"] and b.transfer(cloud, False) == {"status": "not_uploaded"}
    assert a.transfer(local, True) == {"status": "uploaded", "synced": True}
    assert a.transfer(local, True) == {"status": "uploaded", "synced": True}
    assert http.cloud_files == {"雨.txt": raw} and not http.files
    assert b.require("list_android_books", config=str(b.config), folder=[], offset=0)["rows"] == [{"name": "雨.txt", "directory": False}]
    http.cloud_files["雨.txt"] = b"a conflicting original"
    assert a.transfer(local, True)["status"] == "name_conflict"
    assert http.cloud_files["雨.txt"] == b"a conflicting original"
    http.cloud_files["雨.txt"] = raw
    http.interrupt_file = True
    result = request(b.worker, "transfer_webdav_book", config=str(b.config),
                     progress=str(b.progress), id=cloud["id"], binding=cloud["bindingId"], upload=False)
    assert not result["ok"], result
    http.interrupt_file = False
    http.cloud_files["雨.txt"] = b"corrupt data"
    assert b.transfer(cloud, False) == {"status": "invalid_file"}
    assert not (b.state / "books" / hash_value).exists()
    assert not b.bookmark(cloud).exists()
    profile = b.config.read_text()
    b.config.write_text(profile.replace('"reader"', '"other"'))
    assert b.transfer(cloud, False) == {"status": "sync_required"}
    b.config.write_text(profile)
    http.cloud_files["雨.txt"] = raw
    assert b.transfer(cloud, False) == {"status": "downloaded", "synced": True}
    assert b.position(local) == a.position(local)
    assert (b.state / "books" / hash_value / "original.txt").read_bytes() == raw
    assert next(book for book in b.shelf() if book["id"] == local["id"]).get("remoteFile") is None

    saved = a.bookmark(local).read_bytes()
    annotations = a.bookmark(local).with_suffix(".json.annotations.json")
    notes = b'{"version":1,"items":[],"androidImports":[]}'
    annotations.write_bytes(notes)
    selection = dict(id=local["id"], binding=local["bindingId"])
    a.require("remove_book", **selection)
    assert original.exists()
    assert a.require("import_local_books", inbox=str(a.inbox))["added"] == 1
    assert a.require("remove_book", delete_local=True, **selection)["deletedLocal"]
    assert not original.parent.exists()
    assert not any(book["id"] == local["id"] for book in a.shelf())
    assert a.bookmark(local).read_bytes() == saved and annotations.read_bytes() == notes
    assert (a.books / "雨.txt").read_bytes() == http.cloud_files["雨.txt"] == raw
    assert (b.state / "books" / hash_value / "original.txt").read_bytes() == raw
    assert a.require("import_local_books", inbox=str(a.inbox))["added"] == 1
    assert any(book["id"] == local["id"] for book in a.shelf())
    assert original.read_bytes() == raw and a.bookmark(local).read_bytes() == saved

    remote = Device(a.state.parent.parent / "legacy-files", Path(a.worker[0]), http)
    del http.locations[f"{LOCATIONS}{hash_value}.json"]
    http.files[f"{hash_value}.txt"] = http.cloud_files.pop("雨.txt")
    remote.sync()
    parked = next(book for book in remote.shelf() if book["id"] == local["id"])
    assert remote.transfer(parked, False) == {"status": "downloaded", "synced": True}
    assert remote.position(local) == a.position(local)


def fb2_file_transfer(a, b, http):
    for extension, raw in [("fb2", fb2()), ("fbz", zipped_fb2(fb2()))]:
        (a.books / f"夜雨.{extension}").write_bytes(raw)
        assert a.require("import_local_books", inbox=str(a.inbox))["added"] == 1
        fingerprint = sha256(raw).hexdigest()
        local = next(book for book in a.shelf() if book["bookUrl"] == "local://" + fingerprint)
        assert a.transfer(local, True) == {"status": "uploaded", "synced": True}
        assert any(name.endswith(f".{extension}") and data == raw for name,data in http.cloud_files.items())
        b.sync()
        cloud = next(book for book in b.shelf() if book["id"] == local["id"])
        assert cloud["remoteFile"] and b.transfer(cloud, False) == {"status": "downloaded", "synced": True}
        assert (b.state / "books" / fingerprint / f"original.{extension}").read_bytes() == raw
        toc = b.require("toc", source=local["source"], url=local["tocUrl"])
        assert [item["name"] for item in toc["chapters"]] == ["第一章", "第二章"]


def real_book(root, args, a, b, sample):
    shutil.copyfile(sample, a.books / sample.name)
    a.require("import_local_books", inbox=str(a.inbox))
    book_url = "local://" + sha256(sample.read_bytes()).hexdigest()
    book = next(entry for entry in a.shelf() if entry["bookUrl"] == book_url)
    manifest = root / "book.json"
    manifest.write_text(json.dumps({"source": book["source"], "tocUrl": book["tocUrl"]}))
    image = root / "page.pgm"

    def preview(device):
        run = subprocess.run([str(args.reader), "--book", str(args.font), str(manifest),
                              *device.worker, str(device.bookmark(book)), str(image)],
                             check=True, capture_output=True, text=True, timeout=30)
        return run.stdout, device.position(book)

    _, origin = preview(a)
    toc = a.require("toc", source=book["source"], url=book["tocUrl"])
    chapters = toc["chapters"] if isinstance(toc, dict) else toc
    assert len(chapters) >= 2, chapters
    target = 1
    fixed = isinstance(toc, dict) and toc.get("fixedLayout") is True
    if isinstance(toc, dict) and toc.get("fixedEpub") and not fixed:
        fixed = not bool(chapters[0].get("fixedPage"))
        target = next(i for i, chapter in enumerate(chapters) if bool(chapter.get("fixedPage")) == fixed)
    origin.update(chapter=chapters[target]["url"], offset=0, context="")
    a.bookmark(book).write_text(json.dumps(origin))
    _, origin = preview(a)
    assert a.transfer(book, True) == {"status": "uploaded", "synced": True}
    b.sync()
    cloud = next(entry for entry in b.shelf() if entry["id"] == book["id"])
    assert cloud["remoteFile"]
    assert b.transfer(cloud, False) == {"status": "downloaded", "synced": True}
    received = b.position(book)
    assert received == origin
    extension = sample.suffix.lower()
    if extension == ".htm":
        extension = ".html"
    if fixed:
        screen, _ = preview(b)
        assert f"fixed page={target + 1}/" in screen, screen
    else:
        b.bookmark(book).write_text(json.dumps({**received, "px": 55}))
        screen, _ = preview(b)
        assert f"chapter={target + 1} page=1 offset=0 px=55" in screen, screen
    archived_name = "book.epub" if extension == ".epub" else f"original{extension}"
    imported = b.state / "books" / book_url.removeprefix("local://") / archived_name
    if not imported.exists():
        imported = imported.with_name("body.txt")
    assert imported.read_bytes() == sample.read_bytes()
    if isinstance(toc, dict) and (toc.get("fixedLayout") or toc.get("fixedEpub")):
        pages = {index for index, entry in enumerate(chapters)
                 if toc.get("fixedLayout") or entry.get("fixedPage")}
        flow_choices = [index for index in range(len(chapters)) if index != target and index not in pages]
        fixed_choices = sorted(pages - {target})
        if fixed_choices and (flow_choices or len(fixed_choices) > 1):
            indices = [fixed_choices[0], (flow_choices or fixed_choices[1:])[0]]
            anchors = []
            for device, index in zip((a, b), indices):
                device.bookmark(book).write_text(json.dumps({**device.position(book),
                    "chapter": chapters[index]["url"], "context": "", "offset": 0}))
                _, anchor = preview(device)
                anchors.append(anchor)
            a.sync()
            assert b.sync()["conflicts"] == 1
            request = {"id": book["id"], "binding": book["bindingId"], "progress": str(b.progress)}
            local, remote = b.require("sync_positions", **request)["choices"]
            assert local["local"] and not remote["local"]
            assert remote["preview"] == f"第 {indices[0] + 1} 页", remote
            if indices[1] in pages:
                assert local["preview"] == f"第 {indices[1] + 1} 页", local
            elif anchors[1]["context"]:
                assert local["preview"] == anchors[1]["context"].replace("\r", " ").replace("\n", " ").replace("\t", " ")
            b.require("choose_sync_position", revision=remote["id"], **request)
            screen, selected = preview(b)
            assert f"fixed page={indices[0] + 1}/" in screen and selected["chapter"] == anchors[0]["chapter"]
            assert b.sync()["conflicts"] == a.sync()["conflicts"] == 0
            assert a.position(book)["chapter"] == selected["chapter"]
            print(f"{sample.name} 已验证冲突页码和选择后续读")
    if extension != ".txt":
        print(f"{sample.name} 已下载原始文件并续读")
        return
    for index, chapter in enumerate(chapters):
        if chapter["url"] == origin["chapter"]:
            continue
        text = a.require("content", source=book["source"], url=chapter["url"])["body"]
        if len(text) > 1600:
            break
    else:
        raise AssertionError("choose a sample with a chapter longer than 1600 characters")
    origin.update(chapter=chapter["url"], offset=len(text[:1150].encode()),
                  document="0000000000000000", context=text[1150:1173])
    a.bookmark(book).write_text(json.dumps(origin))
    _, origin = preview(a)
    assert origin["offset"] > 0, origin
    a.sync()
    b.sync()
    received = b.position(book)
    assert received["chapter"] == origin["chapter"] and received["offset"] == origin["offset"]
    assert received["document"] == origin["document"] and received["px"] == 55
    screen, _ = preview(b)
    assert f"chapter={index + 1} page=" in screen and "px=55" in screen, screen
    assert "page=1 " not in screen, screen
    print(f"{sample.name} 已下载原始 TXT 并用 55 号字续读")


def cloud_cover_roundtrip(root, worker):
    with server() as http:
        a, b = (Device(root / side, worker, http) for side in ("owner", "cloud"))
        fingerprint = sha256(b"book with an embedded cover").hexdigest()
        empty = sha256(b"book without a cover").hexdigest()
        name = "1" * 32 + ".png"
        book = {"name": "有封面的书", "author": "", "source": "local-book",
                "bookUrl": "local://" + fingerprint, "tocUrl": "local://" + fingerprint, "coverFile": name}
        bare = {**book, "name": "无封面的书", "bookUrl": "local://" + empty,
                "tocUrl": "local://" + empty, "coverFile": None}
        directory = a.state / "reader/cache/covers"
        directory.mkdir(parents=True)
        (a.state / "kindle-shelf.json").write_text(json.dumps(
            [{**entry, "id": binding_id(entry)} for entry in (book, bare)]))

        def chunk(kind, data):
            return pack(">I", len(data)) + kind + data + pack(">I", crc32(kind + data))

        rgba = bytes([10, 60, 110, 128]) * 800
        source = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", pack(">IIBBBBB", 800, 1200, 8, 6, 0, 0, 0))
                  + chunk(b"IDAT", compress((b"\0" + rgba) * 1200)) + chunk(b"IEND", b""))
        (directory / name).write_bytes(source)

        def sync(device):
            return device.require("sync_webdav", config=str(device.config), progress=str(device.progress),
                                  background=True, shelf_data=True)

        assert sync(a)["covers"] == {"published": 1, "received": 0}
        cover_index = json.loads(http.covers[COVERS][1])
        assert set(cover_index) == {fingerprint}
        image = cover_index[fingerprint]
        path = THUMBNAILS + image + ".json"
        version, raw = http.covers[path]
        thumbnail = b64decode(json.loads(raw), validate=True)
        assert sha256(thumbnail).hexdigest() == image and unpack(">II", thumbnail[16:24]) == (360, 540)
        assert thumbnail[25] == 0  # 8-bit grayscale

        http.covers[path] = (version, json.dumps(b64encode(b"damaged").decode()).encode())
        assert sync(b)["added"] == 2 and all(not row.get("coverFile") for row in b.shelf())
        http.covers[path] = (version, raw)
        reply = sync(b)
        assert reply["covers"] == {"published": 0, "received": 1} and reply["changed"]
        by_id = {row["id"]: row for row in b.shelf()}
        assert all(row["cloudOnly"] for row in by_id.values())
        cover = by_id[binding_id(book)]["coverFile"]
        assert (b.state / "reader/cache/covers" / cover).read_bytes() == thumbnail
        assert not (b.state / "books").exists() and not http.cloud_files and not http.files

        reads = http.cover_reads.count(path)
        assert sync(b)["covers"]["received"] == 0
        assert http.cover_reads.count(path) == reads
        (b.state / "reader/cache/covers" / cover).unlink()
        assert sync(b)["changed"] and http.cover_reads.count(path) == reads + 1


def shelf_order_roundtrip(root, worker):
    with server() as http:
        kv, pw3 = (Device(root / name, worker, http) for name in ("kv", "pw3"))
        books = [ONLINE, PEER, *({**ONLINE, "name": f"样书 {i}",
                                  "bookUrl": f"https://example.test/book/{i}"} for i in range(3))]
        first, second, third, fourth, fifth = map(binding_id, books)

        # Both devices already have the same books, with different physical shelf order.
        for book in books:
            kv.require("add_book", book=book)
        for book in reversed(books):
            pw3.require("add_book", book=book)
        def stored_order(device, stamps):
            path = device.state / "kindle-shelf.json"
            rows = json.loads(path.read_text())
            for row in rows:
                row["lastOpened"] = stamps.get(row["id"], 0)
            path.write_text(json.dumps(rows))

        def order(device):
            return [row["id"] for row in device.shelf()]

        stored_order(kv, {third: 14, first: 10, fifth: 7})
        stored_order(pw3, {second: 99})
        initial = [third, first, fifth, fourth, second]
        assert order(kv) == initial and order(pw3) != initial
        kv.sync(background=True)
        assert http.shelf_order == {"books": [
            {"book": book, "lastOpened": value} for book, value in zip(initial, [14, 10, 7, 0, 0])
        ]}
        assert pw3.sync(background=True)["changed"]
        assert order(pw3) == initial
        assert pw3.shelf()[0]["lastOpened"] == 14 and not pw3.bookmark(books[2]).exists()
        revision = http.order_revision
        assert not pw3.sync(background=True)["changed"] and http.order_revision == revision

        pw3.require("mark_book_opened", id=second, binding=second)
        assert pw3.require("sync_webdav", config=str(pw3.config), progress=str(pw3.progress),
                           background=True, checkpoint=True)["status"] == "synced"
        assert kv.sync(background=True)["changed"]
        assert order(kv) == [second, third, first, fifth, fourth]

        # Each side opens a different book before it sees the other update.
        # Upload the newer activity first, then bring the earlier one online.
        kv.require("mark_book_opened", id=fourth, binding=fourth)
        pw3.require("mark_book_opened", id=first, binding=first)
        pw3.sync(background=True)
        assert kv.sync(background=True)["changed"]
        assert pw3.sync(background=True)["changed"]
        assert order(kv) == order(pw3) == [first, fourth, second, third, fifth]

        # Removal beats a stale rank and propagates without erasing the progress archive.
        pw3.require("remove_book", id=third, binding=third)
        pw3.sync(background=True)
        assert order(pw3) == [first, fourth, second, fifth]
        assert kv.sync(background=True)["removed"] == 1
        assert order(kv) == order(pw3)
        assert not kv.sync(background=True)["changed"]


def reading_stats_roundtrip(root, worker):
    with server() as http:
        first, second = (Device(root / name, worker, http) for name in ("first", "second"))
        today = date.today()
        day = today.strftime("%Y%m%d")

        def ledger(duration):
            return (f'1 {duration}\n{day} {duration}\nyears\n{today.year} {duration}\nbooks\n'
                    f'{binding_id(ONLINE)} {duration} "同名书"\t{day}:{duration}\n')

        for device, duration in ((first, 120), (second, 180)):
            device.require("add_book", book=ONLINE)
            (device.state / "reading-time-v2").write_text(ledger(duration))

        def sync(device, checkpoint=False):
            result = device.require("sync_webdav", config=str(device.config), progress=str(device.progress),
                                    background=True, shelf_data=not checkpoint, checkpoint=checkpoint)
            assert result["readingStats"]["status"] == "synced", result
            return result["readingStats"]

        assert sync(first) == {"status": "synced", "devices": 0, "changed": False}
        http.replay_stats_conflict = True
        assert sync(second)["changed"] and sync(first)["changed"]
        for device, own, peer in ((first, 120, 180), (second, 180, 120)):
            assert (device.state / "reading-time-v2").read_text() == ledger(own)
            assert (device.state / "reading-time-peers-v1").read_text() == ledger(peer)
            ranks = device.require("reading_statistics")
            assert ranks["ranking"] == ranks["recent"] == [{"title": "同名书", "seconds": "300"}], ranks
            assert not sync(device)["changed"]
        assert http.reading_stats[0] == 2
        (first.state / "reading-time-v2").write_text(ledger(180))
        sync(first, checkpoint=True)
        assert sync(second)["changed"] and http.reading_stats[0] == 3
        assert second.require("reading_statistics")["ranking"][0]["seconds"] == "360"

        # A malformed peer snapshot must neither replace the last good peer
        # view nor be silently repaired by uploading the new local duration.
        good = http.reading_stats
        peers = second.state / "reading-time-peers-v1"
        saved = peers.read_bytes()
        (second.state / "reading-time-v2").write_text(ledger(200))
        peer_id = "b" * 32
        book = {"title": "同名书", "seconds": 1, "days": {}}
        base = {"total": 20000, "books": {}, "years": {}, "days": {}}
        days = {(today - timedelta(days=i)).strftime("%Y%m%d"): 1 for i in range(931)}
        invalid = [
            dict(base, days=days),
            dict(base, years={str(2000 + i): 1 for i in range(6)}),
            dict(base, books={binding_id(ONLINE): dict(book, days=days, seconds=931)}),
            dict(base, books={f"{i:032x}": book for i in range(16385)}),
        ]
        row = json.dumps(base)
        bodies = [json.dumps({peer_id: entry}) for entry in invalid]
        bodies.append(f'{{"{peer_id}":{row},"{peer_id}":{row}}}')
        bodies.append(json.dumps({peer_id: base}).replace('"days": {}', f'"days": {{"{day}":1,"{day}":2}}'))
        for i, body in enumerate(bodies):
            bad = (10 + i, body.encode())
            http.reading_stats = bad
            result = second.require("sync_webdav", config=str(second.config), progress=str(second.progress),
                                    background=True, checkpoint=True)
            assert result["readingStats"]["status"] == "failed", (i, result)
            assert http.reading_stats == bad and peers.read_bytes() == saved
            assert (second.state / "reading-time-v2").read_text() == ledger(200)
        http.reading_stats = good
        sync(second, checkpoint=True)
        assert sync(first)["changed"]
        assert first.require("reading_statistics")["ranking"][0]["seconds"] == "380"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=lambda value: Path(value).resolve())
    parser.add_argument("--sample", nargs="+", type=Path)
    parser.add_argument("--reader", type=lambda value: Path(value).resolve())
    parser.add_argument("--font", type=lambda value: Path(value).resolve())
    args = parser.parse_args()
    if args.sample and not (args.reader and args.font):
        parser.error("--sample requires --reader and --font")
    with TemporaryDirectory(prefix="kindle-legado-webdav-") as directory, server() as http:
        root = Path(directory)
        cloud_cover_roundtrip(root / "covers", args.worker)
        shelf_order_roundtrip(root / "order", args.worker)
        reading_stats_roundtrip(root / "stats", args.worker)
        credentials(root / "credentials", args.worker)
        missing_directory(root / "missing-directory", args.worker)
        connection_check(root / "connection-check", args.worker)
        bare_etag_roundtrip(root / "bare-etag", args.worker)
        nutstore_first_sync(root / "nutstore", args.worker)
        a, b = (Device(root / letter, args.worker, http) for letter in ("a", "b"))
        assert a.require("sync_webdav", config=str(root / "missing.json"),
                         progress=str(a.progress)) == {"status": "unconfigured"}

        a.require("add_book", book=ONLINE)
        a.save_position(ONLINE, 3, "她把门推开。")
        assert a.sync()["status"] == "synced"
        http.weak_reads_remaining = 1
        before = http.snapshot_reads
        assert b.sync() == {"status": "synced", "added": 1, "positions": 1, "conflicts": 0, "missingLocal": 0}
        assert http.snapshot_reads == before + 2
        assert b.position(ONLINE) == a.position(ONLINE)
        assert b.shelf()[0]["id"] == binding_id(ONLINE)
        assert "password" not in json.dumps(http.data) and "username" not in json.dumps(http.data)
        assert all("px" not in anchor for record in http.data["books"].values()
                   for anchor in record["positions"].values())

        a.save_position(ONLINE, 18, "天已经黑了。")
        b.save_position(ONLINE, 36, "屋里点着灯。", px=53)
        http.race = True
        a.sync()
        assert http.rejected == 1 and len(http.data["books"]) == 2
        assert b.sync()["conflicts"] == 1 and b.position(ONLINE)["offset"] == 36
        assert a.sync()["conflicts"] == 1 and a.position(ONLINE)["offset"] == 18
        assert len(a.shelf()) == 2
        book = next(book for book in b.shelf() if book["source"] == ONLINE["source"])
        assert book["syncConflict"]
        selection = {"id": book["id"], "binding": book["bindingId"], "progress": str(b.progress)}
        choices = b.require("sync_positions", **selection)["choices"]
        assert len(choices) == 2 and choices[0]["local"] and choices[1]["preview"] == "天已经黑了。"
        b.require("choose_sync_position", revision=choices[1]["id"], **selection)
        assert b.position(ONLINE)["offset"] == 18 and b.position(ONLINE)["px"] == 53
        assert b.sync()["conflicts"] == 0 and a.sync()["conflicts"] == 0

        finishing = a.position(ONLINE)
        finishing["finishedChapter"] = finishing["chapter"]
        a.bookmark(ONLINE).write_text(json.dumps(finishing))
        a.sync()
        b.sync()
        assert b.position(ONLINE)["finishedChapter"] == finishing["chapter"]

        # Weak validators must leave both sides at the prior snapshot, even with new local writes.
        b.save_position(ONLINE, 42, "她听到了脚步声。", px=53)
        http.weak = True
        before = http.snapshot_reads
        snapshot = json.dumps(http.data)
        assert b.sync(expect_error=True)["errorCode"] == "WEBDAV_STRONG_ETAG_REQUIRED"
        assert http.snapshot_reads == before + 2 and json.dumps(http.data) == snapshot
        assert b.position(ONLINE)["offset"] == 42
        http.weak = False
        b.sync()
        a.sync()
        assert a.position(ONLINE)["offset"] == 42 and a.position(ONLINE)["px"] == 42

        background_sync(a, b, http)

        book_file_transfer(a, b, http)
        fb2_file_transfer(a, b, http)
        b.require("remove_book", id=book["id"], binding=book["bindingId"])
        b.sync()
        assert all(book["source"] != ONLINE["source"] for book in b.shelf())

        for sample in args.sample or ():
            real_book(root, args, a, b, sample)

        lost_response(root / "lost-response", args.worker, peer_reads=False)
        lost_response(root / "lost-response-with-peer", args.worker, peer_reads=True)

    print("WebDAV replay passed")


if __name__ == "__main__":
    main()
