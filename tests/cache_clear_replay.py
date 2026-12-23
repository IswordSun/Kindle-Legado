"""Verify scoped offline eviction through the worker protocol."""

import argparse
from hashlib import md5
from http.server import ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread

from source_replay import BOOK, ReplayHandler, make_sources, request


class SharedChapterReplay(ReplayHandler):
    routes = {
        **ReplayHandler.routes,
        "/html/peer-toc": '<div class="chapter"><a class="title" href="chapter-2">共用章节</a></div>',
    }

    def do_GET(self):
        self.server.requests += 1
        super().do_GET()


def verify(worker, root, server):
    state = root / "state"
    progress = root / "progress"
    progress.mkdir()
    command = [str(worker.resolve()), str(state)]
    origin = f"http://127.0.0.1:{server.server_port}"

    def require(op, **fields):
        response = request(command, op, **fields)
        assert response["ok"], response
        return response["result"]

    def add(source, book, toc):
        return require("add_book", book={
            "name": BOOK, "author": "测试作者", "source": source,
            "bookUrl": origin + book, "tocUrl": origin + toc,
        })

    def clear(book, **changes):
        fields = {"id": book["id"], "binding": book["bindingId"], "progress": str(progress)}
        return require("clear_book_cache", **(fields | changes))

    html = make_sources(origin)[0]
    alternate = dict(html, bookSourceUrl=origin + "/alternate", bookSourceName="备用书源")
    source, alternate_source = require("import", sources=[html, alternate])["files"]
    book = add(source, "/html/book", "/html/toc")
    peer = add(source, "/html/peer", "/html/peer-toc")
    other = add(alternate_source, "/html/book", "/html/toc")
    first, shared = [origin + f"/html/chapter-{i}" for i in (1, 2)]
    for row in (book, peer, other):
        require("toc", source=row["source"], url=row["tocUrl"])
    for active in (source, alternate_source):
        for chapter in (first, shared):
            require("content", source=active, url=chapter)
    require("content", source=source, url=shared, shelf_id=peer["id"])

    position = progress / (book["id"] + ".json")
    checkpoint = position.with_suffix(".json.download")
    position.write_bytes(b"original bookmark")
    checkpoint.write_bytes(b"completed offline download")
    peer_toc = f'kindle:{len(source)}:{source}{peer["tocUrl"]}'
    [peer_catalog] = state.rglob(md5(peer_toc.encode()).hexdigest() + ".json")
    contents = peer_catalog.read_bytes()
    peer_catalog.unlink()
    require("remove_book", id=peer["id"], binding=peer["bindingId"])
    before = server.requests
    assert clear(book) == {"status": "other_catalog_missing"}
    assert checkpoint.is_file() and position.read_bytes() == b"original bookmark"
    assert server.requests == before
    peer_catalog.write_bytes(contents)

    raw_chapters = sorted(state.rglob(md5(first.encode()).hexdigest() + ".txt"))
    assert len(raw_chapters) == 2
    for path in raw_chapters:
        path.with_suffix(".notes").write_bytes(b"[]")
    shelf = require("shelf")
    checkpoint.unlink()
    checkpoint.mkdir()
    blocked = request(command, "clear_book_cache", id=book["id"], binding=book["bindingId"], progress=str(progress))
    assert not blocked["ok"] and all(path.is_file() for path in raw_chapters)
    checkpoint.rmdir()
    checkpoint.write_bytes(b"completed offline download")
    assert clear(book) == {"status": "cleared", "removed": 1, "shared": 1}
    assert clear(book) == {"status": "cleared", "removed": 0, "shared": 1}
    assert server.requests == before
    assert [path.is_file() for path in raw_chapters].count(True) == 1
    for path in raw_chapters:
        assert path.with_suffix(".notes").is_file() == path.is_file()
        assert path.with_suffix(".provenance").is_file() == path.is_file()
    assert not checkpoint.exists() and position.read_bytes() == b"original bookmark"
    assert require("shelf") == shelf
    assert require("cache_info", source=source, url=book["tocUrl"], kind="toc")["state"] == "current"
    assert require("cache_info", source=source, url=first, kind="content")["state"] == "missing"
    assert require("cache_info", source=source, url=shared, kind="content")["state"] == "current"
    assert require("cache_info", source=alternate_source, url=first, kind="content")["state"] == "current"
    assert server.requests == before
    [retained] = [path for path in raw_chapters if path.is_file()]
    require("content", source=source, url=first)
    assert require("cache_info", source=source, url=first, kind="content")["state"] == "current"

    # Fail after deleting the primary body, while its provenance remains on disk.
    [rewritten] = [path for path in raw_chapters if path != retained and path.is_file()]
    rewritten.with_suffix(".notes").mkdir()
    checkpoint.write_bytes(b"completed offline download")
    before = server.requests
    interrupted = request(command, "clear_book_cache", id=book["id"], binding=book["bindingId"],
                          progress=str(progress))
    assert not interrupted["ok"] and not checkpoint.exists()
    assert not rewritten.exists() and rewritten.with_suffix(".provenance").is_file()
    assert retained.is_file() and position.read_bytes() == b"original bookmark"
    rewritten.with_suffix(".notes").rmdir()
    assert clear(book) == {"status": "cleared", "removed": 0, "shared": 1}
    assert not rewritten.with_suffix(".provenance").exists()
    assert require("shelf") == shelf and server.requests == before


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-cache-clear-") as tmp, \
            ThreadingHTTPServer(("127.0.0.1", 0), SharedChapterReplay) as server:
        server.requests = 0
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            verify(args.worker, Path(tmp), server)
        finally:
            server.shutdown()
            thread.join()
    print("Scoped clearing, shared chapters, interrupted checkpoint reset, and download again passed")


if __name__ == "__main__":
    main()
