"""Keep two works with the same directory and chapter addresses independent."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from hashlib import md5
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread

from source_replay import request


class Pages(BaseHTTPRequestHandler):
    def send_value(self, body, *, kind, headers=()):
        data = body.encode()
        self.send_response(200)
        self.send_header("Content-Type", kind + "; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        for key, value in headers:
            self.send_header(key, value)
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if self.path in ("/alpha", "/beta"):
            title = {"name": "同名作品", "id": self.path[1:], "toc": "/catalog"}
            self.send_value(json.dumps(title, ensure_ascii=False), kind="application/json")
        elif self.path == "/catalog":
            work = self.headers.get("X-Work", "legacy")
            conditional = self.headers.get("If-None-Match")
            self.server.catalog_requests.append((work, conditional))
            pruned = work == "alpha" and getattr(self.server, "pruned", False)
            etag = '"pruned"' if pruned else '"same-etag"'
            if conditional == etag:
                self.send_response(304)
                self.send_header("ETag", etag)
                self.end_headers()
                return
            payload = {"chapters": [{"name": work, "url": "/remaining" if pruned else "/chapter"}]}
            self.send_value(json.dumps(payload), kind="application/json", headers=[("ETag", etag)])
        elif self.path in ("/chapter", "/remaining"):
            if self.server.fail:
                self.send_error(503)
                return
            self.send_value(
                '<article><p>作品正文起始<sup id="ref" class="reference">'
                '<a href="#cite_note-1">[1]</a></sup>继续阅读。</p>'
                '<ol><li id="cite_note-1"><a href="#ref">↑</a>'
                '<span class="reference-text">作品注释说明。</span></li></ol></article>',
                kind="text/html",
            )
        elif self.path == "/peer-catalog":
            self.send_value('{"chapters":[{"name":"另一章","url":"/peer-chapter"}]}', kind="application/json")
        else:
            self.send_error(404)

    def log_message(self, *_):
        pass


@contextmanager
def replay():
    with ThreadingHTTPServer(("127.0.0.1", 0), Pages) as server:
        server.catalog_requests = []
        server.fail = False
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server
        finally:
            server.shutdown()
            thread.join()


def config(origin):
    return {
        "bookSourceName": "同址缓存验证",
        "bookSourceUrl": origin,
        "bookSourceType": 0,
        "searchUrl": origin + "/catalog",
        "header": '@js:JSON.stringify({"X-Work": book.getVariable("owner") || "legacy"})',
        "ruleBookInfo": {
            "name": "$.name", "tocUrl": "$.toc",
            "intro": "@js:source.getKey(); book.putVariable('owner', JSON.parse(result).id); '介绍'",
        },
        "ruleToc": {"chapterList": "$.chapters", "chapterName": "$.name", "chapterUrl": "$.url"},
        "ruleContent": {
            "content": '@css:article@html@js:result.replace(/作品/g, book.getVariable("owner") || "legacy")',
        },
    }


def require(call, op, **fields):
    outcome = call(op, **fields)
    assert outcome["ok"], (op, outcome)
    return outcome["result"]


def add(call, origin, source, slug):
    shelf = require(call, "add_book", book={
        "source": source, "bookUrl": f"{origin}/{slug}", "tocUrl": f"{origin}/catalog",
        "name": "同名作品", "author": ""
    })
    require(call, "detail", source=source, url=shelf["bookUrl"])
    return shelf


def chapter_fields(shelf, url):
    return dict(source=shelf["source"], book_url=shelf["bookUrl"], toc_url=shelf["tocUrl"], url=url)


def assert_chapter(result, want):
    assert result["body"].startswith(want + "正文起始[1]"), result
    ref, = result["footnotes"]["references"]
    assert ref["text"] == f"[1] {want}注释说明。", ref
    assert result["body"].encode()[ref["start"]:ref["end"]] == b"[1]", ref
    return result


def verify(call, progress, server):
    origin = f"http://127.0.0.1:{server.server_port}"
    source, = require(call, "import", sources=config(origin))["files"]
    alpha, beta = [add(call, origin, source, slug) for slug in ("alpha", "beta")]
    toc, url = alpha["tocUrl"], f"{origin}/chapter"
    a, b = [chapter_fields(shelf, url) for shelf in (alpha, beta)]

    # Leave an old address-only copy on disk before loading the work-specific data.
    assert require(call, "toc", source=source, url=toc)[0]["name"] == "legacy"
    assert_chapter(require(call, "content", source=source, url=url), "legacy")
    for book in (alpha, beta):
        key = dict(source=source, url=toc, book_url=book["bookUrl"])
        want = book["bookUrl"].rsplit("/", 1)[-1]
        catalog = require(call, "toc", **key)
        assert (catalog[0]["name"], catalog[0]["url"]) == (want, url), catalog
        assert require(call, "toc", **key, refresh=True) == catalog
        assert server.catalog_requests[-2:] == [(want, None), (want, '"same-etag"')], server.catalog_requests

    with ThreadPoolExecutor(max_workers=2) as group:
        first = group.submit(require, call, "content", **a)
        second = group.submit(require, call, "content", **b, cache_only=True)
        saved = assert_chapter(first.result(), "alpha")
        assert second.result() == {"cached": True}
    saved_beta = assert_chapter(require(call, "content", **b), "beta")

    server.fail = True
    assert not call("content", refresh=True, **a)["ok"]
    assert not call("content", refresh=True, **b)["ok"]
    assert require(call, "content", **a) == saved
    assert require(call, "content", **b) == saved_beta
    assert require(call, "cache_info", kind="content", **a)["state"] == "current"
    assert require(call, "cache_info", kind="content", **b)["state"] == "current"

    bookmark = progress / f"{alpha['id']}.json"
    checkpoint = bookmark.with_suffix(".json.download")
    bookmark.write_text("bookmark")
    checkpoint.write_text("complete")
    result = require(call, "clear_book_cache", id=alpha["id"], binding=alpha["bindingId"], progress=str(progress))
    assert result["status"] == "cleared" and result["removed"] == 1, result
    assert not checkpoint.exists() and bookmark.read_text() == "bookmark"
    assert require(call, "cache_info", kind="content", **a)["state"] == "missing"
    assert not call("content", **a)["ok"]
    assert require(call, "content", **b) == saved_beta
    assert_chapter(require(call, "content", source=source, url=url), "legacy")
    server.fail = False
    assert require(call, "content", **a) == saved
    return a, b, saved, saved_beta


def seed_legacy(call, server):
    origin = f"http://127.0.0.1:{server.server_port}"
    source, = require(call, "import", sources=config(origin))["files"]
    alpha = add(call, origin, source, "alpha")
    generic = dict(source=source, url=f"{origin}/chapter")
    require(call, "toc", source=source, url=alpha["tocUrl"])
    old = assert_chapter(require(call, "content", **generic), "legacy")
    return chapter_fields(alpha, generic["url"]), old


def verify_legacy_eviction(call, progress, server):
    fields, old = seed_legacy(call, server)
    source = fields["source"]
    origin = f"http://127.0.0.1:{server.server_port}"
    alpha, = require(call, "shelf")
    peer = require(call, "add_book", book={
        "source": source, "bookUrl": origin + "/beta", "tocUrl": origin + "/peer-catalog",
        "name": "目录待更新", "author": "",
    })
    require(call, "mark_book_opened", id=peer["id"], binding=peer["bindingId"])
    require(call, "toc", source=source, book_url=fields["book_url"], url=fields["toc_url"], refresh=True)
    assert_chapter(require(call, "content", refresh=True, **fields), "alpha")
    outcome = require(call, "clear_book_cache", id=alpha["id"], binding=alpha["bindingId"], progress=str(progress))
    assert outcome == {"status": "cleared", "removed": 1, "shared": 1}, outcome
    assert require(call, "content", source=source, url=fields["url"]) == old

    # Once the other catalog arrives, the retained legacy chapter would ordinarily be eligible.
    # The per-book clear must still prevent that chapter from silently coming back.
    require(call, "toc", source=source, book_url=peer["bookUrl"], url=peer["tocUrl"])
    server.fail = True
    try:
        assert require(call, "cache_info", kind="content", **fields)["state"] == "missing"
        assert not call("content", **fields)["ok"]
    finally:
        server.fail = False


def make_caller(worker, directory, *, progress=None):
    def call(op, **fields):
        env = ["env", f"KL_SOURCE_CACHE={directory / 'private'}"]
        if progress is not None:
            env.append(f"KL_PROGRESS={progress}")
        command = [*env, worker, str(directory / "library")]
        return request(command, op, **fields)
    return call


def verify_legacy_with_unopened_peer(call, progress, server):
    fields, original = seed_legacy(call, server)
    alpha, = require(call, "shelf")
    origin = f"http://127.0.0.1:{server.server_port}"
    peer = require(call, "add_book", book={
        "source": fields["source"], "bookUrl": origin + "/beta", "tocUrl": origin + "/peer-catalog",
        "name": "尚未阅读的同源书", "author": "",
    })
    def check_coverage(owned):
        details = require(call, "shelf_details", id=alpha["id"], binding=alpha["bindingId"], progress=str(progress))
        assert details["cached"] == details["continuous"] == int(owned), details
        assert not details.get("unreadable"), details
        window = require(call, "toc", source=fields["source"], book_url=fields["book_url"],
                         url=fields["toc_url"], offline_window={"anchor": fields["url"], "count": 10})
        assert bool(window[0].get("offlineReady")) == owned, window

    server.fail = True
    try:
        assert require(call, "content", **fields) == original
        check_coverage(True)
        assert require(call, "cache_info", kind="content", **fields)["state"] == "current"
        position = progress / f"{peer['id']}.json"
        checkpoint = position.with_suffix(".json.download")
        for path in (position, checkpoint):
            path.write_text("previous reading data")
            assert require(call, "cache_info", kind="content", **fields)["state"] == "missing"
            check_coverage(False)
            path.unlink()
            check_coverage(True)
        require(call, "mark_book_opened", id=peer["id"], binding=peer["bindingId"])
        assert not call("content", **fields)["ok"]
    finally:
        server.fail = False


def verify_pruned_catalog(call, progress, server):
    origin = f"http://127.0.0.1:{server.server_port}"
    source, = require(call, "import", sources=config(origin))["files"]
    alpha, beta = [add(call, origin, source, slug) for slug in ("alpha", "beta")]
    old, remaining = origin + "/chapter", origin + "/remaining"
    a, b = [chapter_fields(book, old) for book in (alpha, beta)]
    toc = dict(source=source, url=alpha["tocUrl"], book_url=alpha["bookUrl"])
    assert require(call, "toc", **toc)[0]["url"] == old
    assert_chapter(require(call, "content", **a), "alpha")
    retained = assert_chapter(require(call, "content", **b), "beta")
    server.pruned = True
    try:
        assert require(call, "toc", **toc, refresh=True)[0]["url"] == remaining
        active = chapter_fields(alpha, remaining)
        assert_chapter(require(call, "content", **active), "alpha")
        result = require(call, "clear_book_cache", id=alpha["id"], binding=alpha["bindingId"], progress=str(progress))
        assert result == {"status": "cleared", "removed": 2, "shared": 0}, result
        assert require(call, "cache_info", kind="content", **a)["state"] == "missing"
        assert require(call, "cache_info", kind="content", **active)["state"] == "missing"
        assert require(call, "content", **b) == retained
        assert require(call, "toc", **toc)[0]["url"] == remaining
    finally:
        server.pruned = False


def verify_missing_catalog(call, state, progress, server):
    origin = f"http://127.0.0.1:{server.server_port}"
    source, = require(call, "import", sources=config(origin))["files"]
    book = add(call, origin, source, "alpha")
    fields = chapter_fields(book, origin + "/chapter")
    book_url, toc = book["bookUrl"], book["tocUrl"]
    require(call, "toc", source=source, url=toc, book_url=book_url)
    assert_chapter(require(call, "content", **fields), "alpha")
    key = f"work-toc:{len(source)}:{source}{len(book_url)}:{book_url}{toc}"
    catalog, = state.rglob(md5(key.encode()).hexdigest() + ".json")
    catalog.unlink()
    body, = state.rglob(md5(fields["url"].encode()).hexdigest() + ".txt")
    files = [body.with_suffix(extension) for extension in (".txt", ".notes", ".provenance")]
    assert all(file.is_file() for file in files)
    clear_fields = dict(id=book["id"], binding=book["bindingId"], progress=str(progress))
    work_dir = body.parent
    moved = work_dir.with_name("other-work-cache")
    work_dir.rename(moved)
    work_dir.symlink_to(moved, target_is_directory=True)
    assert not call("clear_book_cache", **clear_fields)["ok"]
    assert all((moved / file.name).is_file() for file in files)
    work_dir.unlink()
    moved.rename(work_dir)
    result = require(call, "clear_book_cache", **clear_fields)
    assert result == {"status": "cleared", "removed": 1, "shared": 0}, result
    assert not any(file.exists() for file in files)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    worker = str(args.worker.resolve())
    with TemporaryDirectory(prefix="kindle-book-cache-") as tmp:
        root = Path(tmp)
        call = make_caller(worker, root / "scoped")
        legacy = make_caller(worker, root / "legacy")
        progress = root / "progress"
        progress.mkdir()
        with replay() as server:
            a, b, first, second = verify(call, progress, server)
            legacy_fields, original = seed_legacy(legacy, server)
            # The first fixture deliberately left an invalid bookmark for the same title.
            unopened = root / "unopened-progress"
            unopened.mkdir()
            verify_legacy_with_unopened_peer(make_caller(worker, root / "unopened", progress=unopened), unopened, server)
            verify_legacy_eviction(make_caller(worker, root / "eviction"), progress, server)
            verify_pruned_catalog(make_caller(worker, root / "pruned"), progress, server)
            verify_missing_catalog(make_caller(worker, root / "missing"), root / "missing/library", progress, server)
        assert require(call, "content", **a) == first
        assert require(call, "content", **b) == second
        assert require(legacy, "toc", source=legacy_fields["source"],
                       url=legacy_fields["toc_url"], book_url=legacy_fields["book_url"])[0]["name"] == "legacy"
        assert require(legacy, "content", **legacy_fields) == original
    print("Same-address catalog, validators, chapter, footnotes, download, clearing and legacy offline upgrade passed")


if __name__ == "__main__":
    main()
