"""Verify request encodings and same-address POST pagination through the Kindle worker."""

import argparse
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import quote_plus

from source_replay import AUTHOR, BOOK, KEYWORD, ReplayHandler, make_sources, request

FORM = "application/x-www-form-urlencoded; charset=utf-8"
JSON = "application/json; charset=UTF-8"
CUSTOM = "application/vnd.reader+json"
SEARCH = {"items": [{"title": BOOK, "writer": AUTHOR, "url": "/json/book"}]}
GET_GBK_PATH = f"/wire/get-gbk?q={quote_plus(KEYWORD, encoding='gbk')}&page=2"
OLD_GBK_PATH = GET_GBK_PATH.replace("/get-gbk?", "/old-gbk?")
OLD_HEADERS_PATH = GET_GBK_PATH.replace("/get-gbk?", "/old-headers?")


def post(address, body, **options):
    return address + "," + json.dumps(
        {"method": "POST", "body": body, **options}, ensure_ascii=False, separators=(",", ":")
    )


def wire_sources(origin):
    default = "q={{key}}&page={{page}}&trace=a%2Fb&label=试 读&same=first&same=second"
    gbk = "q={{key}}&page={{page}}&label=试 读&symbol=✨&token=a+b"
    forms = [
        ("form", default, {}, FORM, "utf-8",
         f"q={quote_plus(KEYWORD)}&page=1&trace=a%2Fb&label={quote_plus('试 读')}&same=first&same=second"),
        ("gbk", gbk, {"charset": "GBK"}, FORM, "gbk",
         f"q={quote_plus(KEYWORD, encoding='gbk')}&page=1&label={quote_plus('试 读', encoding='gbk')}&symbol=%3F&token=a%2Bb"),
        ("escape", "q={{key}}&legacy=😀.", {"charset": "escape"}, FORM, "utf-8",
         "q=%u706f%u5854&legacy=%ud83d%ude00%2e"),
        ("json", {"page": "{{page}}", "query": "{{key}}"}, {}, JSON, "utf-8",
         f'{{"page":"1","query":"{KEYWORD}"}}'),
        ("explicit", ' {"q":"{{key}}","token":"a%2Fb#c"} ',
         {"headers": {"Content-Type": CUSTOM}}, CUSTOM, "utf-8",
         f' {{"q":"{KEYWORD}","token":"a%2Fb#c"}} '),
    ]
    for kind, body, options, mime, charset, expected in forms:
        query = "channel=中文+版" if kind == "gbk" else "channel=demo"
        path = f"/wire/{kind}?{query}"
        source = make_sources(origin)[1]
        source.update(bookSourceName=f"POST {kind}", bookSourceUrl=origin + "/wire/" + kind,
                      searchUrl=post(origin + path, body, retry=0, **options))
        expected_path = path if kind != "gbk" else "/wire/gbk?channel=%E4%B8%AD%E6%96%87+%E7%89%88"
        yield source, (expected_path, mime, expected.encode()), charset


def page(address, number, chapter=None, fragment=""):
    body = {"key": "marker#inside", "page": number}
    if chapter is not None:
        body["chapter"] = chapter
    return post(address + fragment, body, retry=0)


class PostReplay(ReplayHandler):
    def reply(self, data, charset="utf-8"):
        payload = json.dumps(data, ensure_ascii=False).encode(charset)
        self.send_response(200)
        self.send_header("Content-Type", f"application/json; charset={charset}")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def do_GET(self):
        self.server.calls.append(self.path)
        if self.path in (GET_GBK_PATH, OLD_GBK_PATH):
            self.reply(SEARCH, "gbk")
        elif self.path == OLD_HEADERS_PATH and (
            self.headers.get("X-First"), self.headers.get("X-Second")
        ) == ("a<b", "c"):
            self.reply(SEARCH, "gbk")
        else:
            self.send_error(404)

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
        call = (self.path, self.headers.get("Content-Type"), body)
        self.server.calls.append(call)
        if not self.server.online:
            self.send_error(503)
        elif self.path in self.server.wire:
            self.reply(SEARCH, self.server.wire[self.path])
        elif self.path == "/post/search":
            self.reply({"items": [{"title": BOOK, "writer": AUTHOR, "url": page("book", 1)}]})
        elif self.path == "/post/book":
            self.reply({"title": BOOK, "writer": AUTHOR, "toc": page("toc", 1)})
        elif self.path == "/post/toc":
            self.send_response(307)
            self.send_header("Location", "catalog")
            self.send_header("Content-Length", "0")
            self.end_headers()
        elif self.path == "/post/catalog":
            number = json.loads(body)["page"]
            self.reply({
                "items": [{"title": ("海风", "来信")[number - 1], "url": page("read", 1, number)}],
                "next": [page("catalog", 2) if number == 1 else page("catalog", 1, fragment="#loop")],
            })
        elif self.path == "/post/read":
            query = json.loads(body)
            number, chapter = query["page"], query["chapter"]
            if chapter == 1 and number == 1:
                self.reply({"body": "本章上半页。", "next": [page("read", 2, 1), page("read", 1, 2)]})
            elif chapter == 1 and number == 2:
                if self.server.fail_tail:
                    self.send_error(503)
                else:
                    loop = post("read#loop", {"page": 1, "chapter": 1, "key": "marker#inside"}, retry=0)
                    self.reply({"body": "本章下半页。", "next": [loop]})
            elif chapter == 2 and number == 1:
                previous = post("read#top", {"chapter": 1, "key": "marker#inside", "page": 1}, retry=0)
                self.reply({"body": "下一章正文。", "next": [previous]})
            else:
                self.send_error(400)
        else:
            self.send_error(404)


@contextmanager
def replay_server():
    with ThreadingHTTPServer(("127.0.0.1", 0), PostReplay) as server:
        origin = f"http://127.0.0.1:{server.server_port}"
        server.calls = []
        server.wire = {call[0]: charset for _, call, charset in wire_sources(origin)}
        server.online = True
        server.fail_tail = False
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server
        finally:
            server.shutdown()
            thread.join()


def verify(command, origin, server):
    def ask(op, **fields):
        result = request(command, op, **fields)
        assert result["ok"], (op, result)
        return result["result"]

    for rules, expected, _ in wire_sources(origin):
        source, = ask("import", sources=rules)["files"]
        [hit] = ask("search", source=source, key=KEYWORD, page=1)
        assert (hit["name"], hit["author"], hit["bookUrl"]) == (BOOK, AUTHOR, origin + "/json/book"), hit
        assert server.calls == [expected], (rules["bookSourceName"], server.calls, expected)
        server.calls.clear()

    rules = make_sources(origin)[1]
    rules.update(bookSourceName="GET GBK", bookSourceUrl=origin + "/wire/get-gbk",
                 searchUrl=origin + '/wire/get-gbk?q={{key}}&page={1,2},{"charset":"GBK","retry":0}')
    source, = ask("import", sources=rules)["files"]
    [hit] = ask("search", source=source, key=KEYWORD, page=2)
    assert (hit["name"], hit["author"]) == (BOOK, AUTHOR), hit
    assert server.calls == [GET_GBK_PATH], server.calls
    server.calls.clear()

    for path, options in (
        (OLD_GBK_PATH, '<"charset":"GBK","retry":0>'),
        (OLD_HEADERS_PATH, '{"charset":"GBK","retry":0,"headers":<"X-First":"a<b","X-Second":"c">}'),
    ):
        address = origin + path.split("?", 1)[0]
        rules.update(bookSourceUrl=address, searchUrl=address + "?q={{key}}&page=<1,2>")
        source, = ask("import", sources=rules)["files"]
        # Simulate the exact persisted URL shape written by the older importer.
        [source_file] = Path(command[1]).rglob(source)
        saved = json.loads(source_file.read_text())
        saved["searchUrl"] = rules["searchUrl"] + "," + options
        original = json.dumps(saved, ensure_ascii=False)
        source_file.write_text(original)
        [hit] = ask("search", source=source, key=KEYWORD, page=2)
        assert (hit["name"], hit["author"]) == (BOOK, AUTHOR), hit
        assert server.calls == [path], server.calls
        assert source_file.read_text() == original
        server.calls.clear()

    rules = make_sources(origin)[1]
    base = origin + "/post/"
    rules.update(bookSourceName="同一地址 POST 分页", bookSourceUrl=base,
                 searchUrl=post(base + "search", "q={{key}}&page={{page}}", retry=0))
    rules["ruleToc"]["nextTocUrl"] = "$.next[*]"
    rules["ruleContent"]["nextContentUrl"] = "$.next[*]"
    source, = ask("import", sources=rules)["files"]
    [hit] = ask("search", source=source, key=KEYWORD, page=1)
    assert hit["bookUrl"] == page(base + "book", 1), hit
    detail = ask("detail", source=source, url=hit["bookUrl"])
    toc_url = detail["tocUrl"]
    assert toc_url == page(base + "toc", 1), detail
    chapters = ask("toc", source=source, url=toc_url)
    assert [(row["name"], row["url"]) for row in chapters] == [
        ("海风", page(base + "read", 1, 1)), ("来信", page(base + "read", 1, 2)),
    ], chapters
    assert [call[0] for call in server.calls] == [
        "/post/search", "/post/book", "/post/toc", "/post/catalog", "/post/catalog",
    ], server.calls
    assert [json.loads(call[2])["page"] for call in server.calls[1:]] == [1, 1, 1, 2], server.calls
    assert [call[1] for call in server.calls] == [FORM, JSON, JSON, JSON, JSON], server.calls

    first, next_ = (row["url"] for row in chapters)
    prior = dict(source=source, toc_url=toc_url, url=first, next=next_)
    last = dict(source=source, toc_url=toc_url, url=next_)
    server.calls.clear()
    full = ask("content", **prior)
    end = ask("content", **last)
    assert full["body"] == "本章上半页。\n本章下半页。" and end["body"] == "下一章正文。", (full, end)
    assert [(call[0], call[1], json.loads(call[2])) for call in server.calls] == [
        ("/post/read", JSON, {"chapter": chapter, "page": number, "key": "marker#inside"})
        for chapter, number in [(1, 1), (1, 2), (2, 1)]
    ], server.calls
    server.fail_tail = True
    failed = request(command, "content", **prior, refresh=True)
    assert failed.get("errorCode") == "SOURCE_HTTP_FAILED", failed

    server.calls.clear()
    server.online = False
    assert ask("toc", source=source, url=toc_url) == chapters
    assert ask("content", **prior) == full
    assert ask("content", **last) == end
    assert not server.calls, server.calls


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-post-") as state, replay_server() as server:
        verify([str(args.worker.resolve()), state], f"http://127.0.0.1:{server.server_port}", server)
    print("GET and POST encodings, JSON headers, redirects, pagination, and offline cache passed")


if __name__ == "__main__":
    main()
