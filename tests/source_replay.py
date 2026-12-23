#!/usr/bin/env python3
"""Run the same synthetic Legado sources on any kindle-worker executable."""

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import re
import subprocess
import tempfile
from threading import Thread
from urllib.parse import parse_qs, urlsplit

KEYWORD = "灯塔"
# The Android parity suite uses /js/search for an ordinary JSON query.
CONVERSION_SEARCH = "/js-conversion/search"
BOOK = "灯塔上的信"
AUTHOR = "测试作者"
CHAPTERS = [
    ("第一章 海风", "雾从海面升起。\n灯塔的灯依旧亮着。"),
    ("第二章 来信", "她拆开没有署名的信。\n船只在黎明前靠岸。"),
]


def make_sources(origin):
    return [
        {
            "bookSourceName": "HTML 回放",
            "bookSourceUrl": origin + "/html",
            "bookSourceType": 0,
            "searchUrl": origin + "/html/search?q={{key}}&page={{page}}",
            "ruleSearch": {
                "bookList": "@css:.result",
                "name": "@css:.name@text",
                "author": "@css:.author@text",
                "bookUrl": "@css:.name@href",
            },
            "ruleBookInfo": {
                "name": "@css:h1@text",
                "author": "@css:.author@text",
                "tocUrl": "@css:.toc@href",
            },
            "ruleToc": {
                "chapterList": "@css:.chapter",
                "chapterName": "@css:.title@text",
                "chapterUrl": "@css:.title@href",
            },
            "ruleContent": {"content": "@css:article@textNodes"},
        },
        {
            "bookSourceName": "JSON 回放",
            "bookSourceUrl": origin + "/json",
            "bookSourceType": 0,
            "searchUrl": origin + "/json/search?q={{key}}&page={{page}}",
            "ruleSearch": {
                "bookList": "$.items[*]", "name": "$.title",
                "author": "$.writer", "bookUrl": "$.url",
            },
            "ruleBookInfo": {
                "name": "$.title", "author": "$.writer", "tocUrl": "$.toc",
            },
            "ruleToc": {
                "chapterList": "$.items[*]", "chapterName": "$.title",
                "chapterUrl": "$.url",
            },
            "ruleContent": {"content": "$.body"},
        },
    ]


def make_routes():
    routes = {
        "/html/search": f'<div class="result"><a class="name" href="book">{BOOK}</a>'
                        f'<span class="author">{AUTHOR}</span></div>',
        "/html/book": f'<h1>{BOOK}</h1><span class="author">{AUTHOR}</span>'
                      '<a class="toc" href="toc">目录</a>',
        "/html/toc": "".join(
            f'<div class="chapter"><a class="title" href="chapter-{i}">{title}</a></div>'
            for i, (title, _) in enumerate(CHAPTERS, start=1)
        ),
        "/json/search": {"items": [{"title": BOOK, "writer": AUTHOR, "url": "book"}]},
        "/json/book": {"title": BOOK, "writer": AUTHOR, "toc": "toc"},
        "/json/toc": {"items": [
            {"title": title, "url": f"chapter-{i}"}
            for i, (title, _) in enumerate(CHAPTERS, start=1)
        ]},
        CONVERSION_SEARCH: {"items": [{"title": BOOK, "url": "book"}]},
    }
    for i, (_, body) in enumerate(CHAPTERS, start=1):
        routes[f"/html/chapter-{i}"] = "<article>" + "<br>".join(body.splitlines()) + "</article>"
        routes[f"/json/chapter-{i}"] = {"body": body}
    routes["/json/empty"] = {"body": ""}
    return routes


class ReplayHandler(BaseHTTPRequestHandler):
    routes = make_routes()

    def do_GET(self):
        url = urlsplit(self.path)
        if url.path.endswith("/search"):
            keyword = "图书馆" if url.path == CONVERSION_SEARCH else KEYWORD
            if parse_qs(url.query) != {"q": [keyword], "page": ["1"]}:
                self.send_error(400, "unexpected search request")
                return
        if url.path == CONVERSION_SEARCH:
            agent = self.headers.get("X-Source-User-Agent")
            if not agent or agent != self.headers.get("User-Agent"):
                self.send_error(400, "source user agent missing")
                return
        if url.path not in self.routes:
            self.send_error(404)
            return
        body = self.routes[url.path]
        content_type = "text/html" if isinstance(body, str) else "application/json"
        if isinstance(body, str):
            body = "<!doctype html><html><body>" + body + "</body></html>"
        else:
            body = json.dumps(body, ensure_ascii=False)
        payload = body.encode()
        self.send_response(200)
        self.send_header("Content-Type", f"{content_type}; charset=utf-8")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def log_message(self, *args):
        pass


def request(command, op, **fields):
    completed = subprocess.run(
        command, input=json.dumps({"op": op, **fields}, ensure_ascii=False),
        encoding="utf-8", capture_output=True, check=True, timeout=30,
    )
    try:
        return json.loads(completed.stdout)
    except ValueError as error:
        raise RuntimeError(completed.stderr or completed.stdout) from error


def verify_source_test(command, origin, routes):
    spec = make_sources(origin)[1]
    source, = request(command, "import", sources=spec)["result"]["files"]
    chapter = f"{origin}/json/chapter-1"
    book = f"{origin}/json/book"
    toc = f"{origin}/json/toc"
    fields = dict(source=source, book_url=book)

    def test(passed, problem=None):
        response = request(command, "test_source", source=source, key=KEYWORD)
        assert response["ok"], response
        result = response["result"]
        assert (result["passed"], result["failure"]) == (passed, problem), result
        return result

    result = test(4)
    assert (result["book"], result["chapter"], result["chapters"]) == (BOOK, CHAPTERS[0][0], 2), result
    for kind, url in (("toc", toc), ("content", chapter)):
        response = request(command, "cache_info", source=source, kind=kind, url=url, book_url=book)
        assert response["result"]["state"] == "missing", response
    assert request(command, "shelf")["result"] == []

    saved = request(command, "content", **fields, url=chapter, toc_url=toc)
    assert saved["ok"], saved
    for path, value, passed, failure in (
        ("/json/search", {"items": []}, 0, "SOURCE_TEST_NO_BOOK"),
        ("/json/book", None, 1, "SOURCE_HTTP_FAILED"),
        ("/json/toc", {"items": []}, 2, "SOURCE_PARSE_FAILED"),
        ("/json/chapter-1", {"body": ""}, 3, "SOURCE_TEST_NO_CONTENT"),
        ("/json/chapter-1", {"body": "服务器上的新正文"}, 4, None),
    ):
        previous = routes.pop(path)
        if value is not None:
            routes[path] = value
        try:
            test(passed, failure)
        finally:
            routes[path] = previous
    assert request(command, "content", **fields, url=chapter, toc_url=toc, cached_read=True) == saved

    invalid_script = dict(spec, searchUrl='@js:throw new Error("invalid search rule")')
    assert request(command, "import", sources=invalid_script)["result"]["files"] == [source]
    test(0, "SOURCE_SCRIPT_FAILED")
    assert request(command, "set_source", source=source, enabled=False)["ok"]
    test(0, "SOURCE_NOT_FOUND")
    assert request(command, "set_source", source=source, enabled=True)["ok"]
    assert request(command, "import", sources=spec)["ok"]
    print("source test: all four stages, script failure, disabled source and offline cache preservation passed")


def verify_source_js(command, origin):
    spec = {
        "bookSourceName": "JS 请求头与繁简转换回放",
        "bookSourceUrl": origin + "/js-conversion",
        "header": (
            '@js:const ua = java.getWebViewUA(); '
            'JSON.stringify({"User-Agent": ua, "X-Source-User-Agent": ua})'
        ),
        "searchUrl": (
            '@js:' + json.dumps(origin + CONVERSION_SEARCH + "?q=")
            + ' + encodeURIComponent(java.t2s(key)) + "&page=" + page'
        ),
        "ruleSearch": {
            "bookList": "<js>result = java.s2t(result);</js>$.items[*]",
            "name": "$.title",
            "bookUrl": "$.url",
        },
    }
    source, = request(command, "import", sources=spec)["result"]["files"]
    response = request(command, "search", source=source, key="圖書館", page=1)
    assert response["ok"], response
    book, = response["result"]
    assert (book["name"], book["bookUrl"]) == ("燈塔上的信", origin + "/js-conversion/book"), book
    print("source JS: request user agent and both Chinese conversion directions passed")


def verify(command, origin, text_dir):
    def require(op, **fields):
        response = request(command, op, **fields)
        assert response.get("ok"), (op, response)
        return response["result"]

    sources = make_sources(origin)
    sources[0]["bookUrlPattern"] = re.escape(origin) + r"/html/book"
    imported = require("import", sources=sources)
    assert imported["imported"] == 2 and not imported["errors"], imported
    downloaded = []
    for protocol, source in zip(("html", "json"), imported["files"], strict=True):
        results = require("search", source=source, key=KEYWORD, page=1)
        assert len(results) == 1, results
        book = results[0]
        assert (book["name"], book["author"], book["bookUrl"]) == (
            BOOK, AUTHOR, f"{origin}/{protocol}/book"
        ), book
        detail = require("detail", source=source, url=book["bookUrl"])
        assert (detail["name"], detail["author"], detail["tocUrl"]) == (
            BOOK, AUTHOR, f"{origin}/{protocol}/toc"
        ), detail
        chapters = require("toc", source=source, url=detail["tocUrl"])
        assert [chapter["name"] for chapter in chapters] == [
            title for title, _ in CHAPTERS
        ], chapters
        for i, (chapter, (_, expected)) in enumerate(zip(chapters, CHAPTERS, strict=True), start=1):
            assert chapter["url"] == f"{origin}/{protocol}/chapter-{i}", chapter
            body = require("content", source=source, url=chapter["url"])["body"]
            assert body.split() == expected.split(), (chapter, body)
            downloaded.append((source, chapter["url"], body))
            if text_dir:
                (text_dir / f"{protocol}-chapter-{i}.txt").write_text(body, encoding="utf-8")
        print(f"{protocol}: search, detail, TOC and two full chapters passed")

    empty = request(command, "content", source=imported["files"][1], url=origin + "/json/empty")
    assert empty == {"ok": False, "error": "empty chapter content"}, empty
    assert not request(command, "search", source="../missing.legado.json", key=KEYWORD, page=1)["ok"]
    assert require("import", sources=sources[0])["imported"] == 1
    assert require("preview_book_link", text="file:///tmp/book.txt")["status"] == "invalid"
    assert require("preview_book_link", text="https://unrelated.invalid/book")["status"] == "unmatched"
    assert require("preview_book_link", text=origin + "/html/chapter-1")["status"] in ("unmatched", "unavailable")
    shared = f"分享《{BOOK}》\n链接：{origin}/html/book#catalog"
    preview = require("preview_book_link", text=shared)
    assert preview["status"] == "matched" and preview["source"] == imported["files"][0], preview
    assert (preview["name"], preview["author"], preview["bookUrl"], preview["chapters"]) == (
        BOOK, AUTHOR, origin + "/html/book", len(CHAPTERS)
    ), preview
    assert not preview["onShelf"] and require("shelf") == []
    require("add_book", book={key: preview[key] for key in ("source", "bookUrl", "tocUrl", "name", "author")})
    assert require("preview_book_link", text=shared)["onShelf"] and len(require("shelf")) == 1
    return downloaded


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--text-dir", type=Path, help="write the verified chapter inputs for C")
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    if args.text_dir:
        args.text_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="kindle-legado-replay-") as state:
        command = [str(args.worker.resolve()), state]
        with ThreadingHTTPServer(("127.0.0.1", 0), ReplayHandler) as server:
            thread = Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                origin = f"http://127.0.0.1:{server.server_port}"
                verify_source_js(command, origin)
                verify_source_test(command, origin, ReplayHandler.routes)
                downloaded = verify(command, origin, args.text_dir)
            finally:
                server.shutdown()
                thread.join()
        for source, url, body in downloaded:
            assert request(command, "content", source=source, url=url) == {
                "ok": True, "result": {"body": body}
            }
        missing = request(command, "content", source=downloaded[0][0], url=origin + "/html/missing")
        assert not missing["ok"] and missing["errorCode"] == "NETWORK_FAILED", missing
        print("four cached chapters reopened in new processes with the HTTP server off")


if __name__ == "__main__":
    main()
