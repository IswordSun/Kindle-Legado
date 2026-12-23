"""Verify the default Android WebDAV book collection and Kindle original-file transfer."""

import argparse
from contextlib import contextmanager
from hashlib import sha256
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
from subprocess import PIPE, Popen
from tempfile import TemporaryDirectory
from threading import Thread
from time import monotonic, sleep
from urllib.parse import quote, unquote
from xml.sax.saxutils import escape

from large_epub_replay import make_book
from source_replay import request
from webdav_replay import Dav, binding_id


ROOT = "/dav/阅读/books/"
FOLDER = ROOT + "样本 #1/"
NAME = "旅途 + 归来.TXT"
ORIGINAL = ("第一章 归来\n\n远山之外的灯慢慢亮了。\n" * 4).encode()


class AndroidDav(Dav):
    def collection(self, path):
        return path if path.endswith("/") else path + "/"

    def do_PROPFIND(self):
        if not self.authorize():
            return
        length = int(self.headers.get("Content-Length", 0))
        self.rfile.read(length)
        path = self.collection(unquote(self.path))
        if path not in self.server.collections:
            self.respond(404)
            return
        contents = [self.entry(path, True)]
        if self.headers.get("Depth") == "1":
            for location in sorted(self.server.collections):
                if location != path and location.startswith(path) and "/" not in location[len(path):-1]:
                    contents.append(self.entry(location, True))
            for location, payload in sorted(self.server.files.items()):
                if location.startswith(path) and "/" not in location[len(path):]:
                    contents.append(self.entry(location, False, len(payload)))
            contents.extend(self.server.extra_responses)
        response = '<D:multistatus xmlns:D="DAV:">' + "".join(contents) + "</D:multistatus>"
        self.respond(207, response.encode(), **{"Content-Type": "application/xml; charset=utf-8"})

    @staticmethod
    def entry(path, collection, size=0, status="200 OK", encode=True):
        href = quote(path, safe="/") if encode else path
        name = path.rstrip("/").rsplit("/", 1)[-1]
        resource = "<D:collection/>" if collection else ""
        return (f'<D:response><D:href>{escape(href)}</D:href><D:propstat><D:prop>'
                f'<D:displayname>{escape(name)}</D:displayname><D:resourcetype>{resource}</D:resourcetype>'
                f'<D:getcontentlength>{size}</D:getcontentlength><D:getlastmodified>Mon, 1 Jun 2026 00:00:00 GMT'
                f'</D:getlastmodified></D:prop><D:status>HTTP/1.1 {status}</D:status></D:propstat></D:response>')

    def do_OPTIONS(self):
        if self.authorize():
            self.respond(200, DAV="1, 2", Allow="OPTIONS, PROPFIND, MKCOL, GET, PUT")

    def do_MKCOL(self):
        if not self.authorize():
            return
        folder = self.collection(unquote(self.path))
        if folder in self.server.collections:
            self.respond(405)
        elif folder.rstrip("/").rsplit("/", 1)[0] + "/" not in self.server.collections:
            self.respond(409)
        else:
            self.server.collections.add(folder)
            self.respond(201)

    def do_GET(self):
        if not self.authorize():
            return
        path = unquote(self.path)
        self.server.gets.append(path)
        if path not in self.server.files:
            self.respond(404)
            return
        data = self.server.files[path]
        delay = self.server.delays.get(path, 0)
        if delay:
            self.respond(200, **{"Content-Length": len(data), "Content-Type": "application/octet-stream"})
            chunk = (len(data) + 3) // 4
            for offset in range(0, len(data), chunk):
                self.wfile.write(data[offset:offset + chunk])
                self.wfile.flush()
                sleep(delay)
            return
        body = data[:8] if path in self.server.interrupt else data
        self.respond(200, body, **{"Content-Length": len(data), "Content-Type": "application/octet-stream"})

    def do_PUT(self):
        if not self.authorize():
            return
        path = unquote(self.path)
        body = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.puts.append((path, self.headers.get("If-None-Match")))
        if path.rsplit("/", 1)[0] + "/" not in self.server.collections:
            self.respond(409)
        elif self.headers.get("If-None-Match") == "*" and path in self.server.files:
            self.respond(412)
        else:
            self.server.files[path] = body
            self.respond(201)


@contextmanager
def android_dav():
    with ThreadingHTTPServer(("127.0.0.1", 0), AndroidDav) as server:
        server.collections = {"/dav/", "/dav/阅读/", ROOT, FOLDER}
        server.files = {}
        server.gets, server.puts, server.extra_responses = [], [], []
        server.interrupt = set()
        server.delays = {}
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server
        finally:
            server.shutdown()
            thread.join()


def verify(worker, temp, server):
    state = temp / "state"
    config = temp / "webdav.json"
    settings = dict(url=f"http://127.0.0.1:{server.server_port}/dav/", username="reader",
                    password="example", allowHttp=True, androidProgress={"directory": "阅读"})
    config.write_text(json.dumps(settings))
    command = [str(worker), str(state)]

    def response(op, **fields):
        return request(command, op, **fields)

    def require(op, **fields):
        reply = response(op, **fields)
        assert reply["ok"], (op, reply)
        return reply["result"]

    def remote(op, **fields):
        return require(op, config=str(config), **fields)

    server.files[FOLDER + NAME] = ORIGINAL
    server.files[FOLDER + "目录.json"] = b"{}"
    server.files.update({ROOT + f"{index}.epub": b"book" for index in range(7)})
    server.extra_responses = [
        AndroidDav.entry("/dav/other/outside.txt", False),
        AndroidDav.entry("https://outside.invalid" + ROOT + "other.epub", False, encode=False),
        AndroidDav.entry(quote(ROOT) + "embedded%2Fpath.txt", False, encode=False),
        AndroidDav.entry(ROOT + "/not-a-direct-child.txt", False),
        AndroidDav.entry(ROOT + "failed.txt", False, status="404 Not Found"),
    ]
    first = remote("list_android_books", folder=[], offset=0)
    assert first["rows"][0] == {"name": "样本 #1", "directory": True}
    assert first["total"] == 8 and len(first["rows"]) == 6
    assert [book["name"] for book in remote("list_android_books", folder=[], offset=6)["rows"]] == ["5.epub", "6.epub"]
    assert len(remote("list_android_books", folder=[], offset=0, page_size=13)["rows"]) == 8
    page = remote("list_android_books", folder=[], offset=7, page_size=5)
    assert page["offset"] == 5 and [book["name"] for book in page["rows"]] == ["4.epub", "5.epub", "6.epub"]
    assert not response("list_android_books", config=str(config), folder=[], offset=0, page_size=33)["ok"]
    assert remote("list_android_books", folder=["样本 #1"], offset=0)["rows"] == [{"name": NAME, "directory": False}]
    assert remote("list_android_books", folder=["缺失"], offset=0) == {"status": "missing_folder"}
    assert not response("import_android_book", config=str(config), path=["..", "outside.txt"])["ok"]

    server.interrupt.add(FOLDER + NAME)
    assert not response("import_android_book", config=str(config), path=["样本 #1", NAME])["ok"]
    assert require("shelf") == []
    staging = state / "books" / ".webdav-download"
    assert list(staging.iterdir()) == []
    (staging / "abandoned-download").write_bytes(b"incomplete")
    server.interrupt.clear()
    assert remote("import_android_book", path=["样本 #1", NAME]) == {"status": "downloaded", "sha256": sha256(ORIGINAL).hexdigest()}
    assert list(staging.iterdir()) == []
    [book] = require("shelf")
    assert book["bookUrl"].endswith(sha256(ORIGINAL).hexdigest())
    chapter = require("toc", source=book["source"], url=book["tocUrl"])[0]
    assert "远山之外" in require("content", source=book["source"], url=chapter["url"])["body"]

    server.files[ROOT + "改名后.txt"] = server.files.pop(FOLDER + NAME)
    assert remote("import_android_book", path=["改名后.txt"])["status"] == "already_local"
    assert require("shelf") == [book]
    assert remote("import_android_book", path=["样本 #1", NAME]) == {"status": "missing_file"}
    fields = {"id": book["id"], "binding": book["bindingId"]}
    uploaded = remote("upload_android_book", **fields)
    assert uploaded["status"] == "uploaded"
    path = ROOT + uploaded["file"]
    assert server.files[path] == ORIGINAL
    assert server.puts[-1] == (path, "*")
    assert remote("upload_android_book", **fields)["status"] == "already_uploaded"
    server.files[path] = b"different original"
    assert remote("upload_android_book", **fields)["status"] == "name_conflict"
    assert server.files[path] == b"different original"
    assert not any("bookProgress" in path or "kindle-legado" in path for path in server.gets)

    # The new limit applies to both WebDAV directions. Preserve the original
    # bytes (including CRLF) even though local reading uses normalized UTF-8.
    large = b"line\r\n" * (3 * 1024 * 1024) + "第二章 大书\r\n末尾".encode("gb18030")
    server.files[ROOT + "大书.txt"] = large
    assert remote("import_android_book", path=["大书.txt"])["status"] == "downloaded"
    [novel] = [entry for entry in require("shelf") if entry["name"] == "大书"]
    toc = require("toc", source="local-book", url=novel["tocUrl"])
    assert require("content", source="local-book", url=toc[-1]["url"])["body"] == "第二章 大书\n末尾"
    del server.files[ROOT + "大书.txt"]
    uploaded = remote("upload_android_book", id=novel["id"], binding=novel["bindingId"])
    assert uploaded["status"] == "uploaded" and server.files[ROOT + uploaded["file"]] == large

    # Splitting long chapters is local to the reader. A WebDAV round trip
    # must keep the book identity and the publisher's original archive.
    epub = temp / "长章节.epub"
    make_book(epub)
    original = epub.read_bytes()
    server.files[ROOT + epub.name] = original
    assert remote("import_android_book", path=[epub.name])["status"] == "downloaded"
    url = "local://" + sha256(original).hexdigest()
    [entry] = [b for b in require("shelf") if b["bookUrl"] == url]
    del server.files[ROOT + epub.name]
    uploaded = remote("upload_android_book", id=entry["id"], binding=entry["bindingId"])
    assert uploaded["status"] == "uploaded" and server.files[ROOT + uploaded["file"]] == original
    print("EPUB round trip preserved original bytes after local chapter splitting")

    server.collections.update({"/dav/legado/", "/dav/legado/books/", "/dav/books/"})
    server.files["/dav/legado/books/默认书库.txt"] = ORIGINAL
    server.files["/dav/books/直接使用服务器地址.txt"] = ORIGINAL
    config.write_text(json.dumps({key: value for key, value in settings.items() if key != "androidProgress"}))
    assert remote("list_android_books", folder=[], offset=0)["rows"] == [{"name": "默认书库.txt", "directory": False}]
    config.write_text(json.dumps({**settings, "androidProgress": {"directory": ""}}))
    assert remote("list_android_books", folder=[], offset=0)["rows"] == [{"name": "直接使用服务器地址.txt", "directory": False}]

    config.write_text(json.dumps({**settings, "password": "incorrect"}))
    assert response("list_android_books", config=str(config), folder=[], offset=0)["errorCode"] == "WEBDAV_AUTH_FAILED"


def verify_download_all(worker, temp, server):
    state = temp / "state"
    config = temp / "webdav.json"
    config.write_text(json.dumps(dict(url=f"http://127.0.0.1:{server.server_port}/dav/", username="reader",
                                      password="example", allowHttp=True, androidProgress={"directory": "阅读"})))
    expected = {ROOT + f"{i:02d}.txt": f"第一章\n\n第 {i} 本书。\n".encode() for i in range(16)}
    expected[FOLDER + NAME] = ORIGINAL
    server.files.update(expected)
    server.files[ROOT + "破损.txt"] = b""
    server.files[FOLDER + "略过.json"] = b"{}"

    # Start with an already synced shelf row. Fetching the original must change
    # its availability without adding a second shelf entry or resetting reading order.
    address = "local://" + sha256(expected[ROOT + "00.txt"]).hexdigest()
    book = {"bookUrl": address, "tocUrl": address, "source": "local-book",
            "name": "云端原有书籍", "author": "", "lastOpened": 12, "cloudOnly": True}
    book["id"] = binding_id(book)
    state.mkdir()
    (state / "kindle-shelf.json").write_text(json.dumps([book]))
    command = [str(worker), str(state)]
    response = request(command, "download_all_cloud_books", config=str(config), folder=[])
    assert response == {"ok": True, "result": {"status": "complete", "downloaded": 17, "alreadyLocal": 0, "failed": 1}}, response
    assert set(server.gets) == set(expected) | {ROOT + "破损.txt"}
    shelf = request(command, "shelf")["result"]
    assert len(shelf) == 17 and not any(row.get("cloudOnly") for row in shelf)
    [installed] = [row for row in shelf if row["id"] == book["id"]]
    assert installed["lastOpened"] == 12
    for payload in expected.values():
        target = state / "books" / sha256(payload).hexdigest()
        assert (target / "body.txt").is_file()

    # Retry the folder after removing the failed remote file.
    del server.files[ROOT + "破损.txt"]
    response = request(command, "download_all_cloud_books", config=str(config), folder=[])
    assert response["result"] == {"status": "complete", "downloaded": 0, "alreadyLocal": 17, "failed": 0}
    assert len(request(command, "shelf")["result"]) == 17


def verify_inline_progress(worker, temp, server):
    state = temp / "state"
    config = temp / "webdav.json"
    config.write_text(json.dumps(dict(url=f"http://127.0.0.1:{server.server_port}/dav/", username="reader",
                                      password="example", allowHttp=True, androidProgress={"directory": "阅读"})))
    server.files[FOLDER + NAME] = ORIGINAL * 384
    server.delays[FOLDER + NAME] = 0.4
    sidecar = temp / "progress"
    command = ["sh", "-c", 'exec 3>"$1"; shift; exec "$@"', "progress", str(sidecar), str(worker), str(state)]
    with Popen(command, stdin=PIPE, stdout=PIPE, stderr=PIPE) as process:
        query = dict(op="import_android_book", config=str(config), path=["样本 #1", NAME], report_progress=True)
        process.stdin.write((json.dumps(query) + "\n").encode())
        process.stdin.close()
        process.stdin = None
        deadline = monotonic() + 5
        while monotonic() < deadline and process.poll() is None:
            progress = sidecar.read_bytes() if sidecar.exists() else b""
            if progress and 0 < progress[0] < 100:
                break
            sleep(0.02)
        else:
            raise AssertionError("download never published an intermediate percentage")
        out, errors = process.communicate(timeout=10)
    reply = json.loads(out)
    assert reply["ok"] and reply["result"]["status"] == "downloaded", (reply, errors)
    assert sidecar.read_bytes() == bytes([100])
    assert len(request([str(worker), str(state)], "shelf")["result"]) == 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=lambda path: Path(path).resolve())
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-android-books-") as temp, android_dav() as server:
        verify(args.worker, Path(temp), server)
    with TemporaryDirectory(prefix="kindle-cloud-download-all-") as temp, android_dav() as server:
        verify_download_all(args.worker, Path(temp), server)
    with TemporaryDirectory(prefix="kindle-cloud-inline-progress-") as temp, android_dav() as server:
        verify_inline_progress(args.worker, Path(temp), server)
    print("WebDAV pagination, inline progress, recursive download, reading order, retry and original hashes passed")


if __name__ == "__main__":
    main()
