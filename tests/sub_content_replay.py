"""Replay Android Legado subContent rules against the Kindle chapter worker."""

import argparse
from collections import Counter
from contextlib import contextmanager
from http.server import ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import urlsplit

from source_replay import ReplayHandler, make_routes, make_sources, request


TITLE = "灯塔副文回放"
CHAPTER = "夜潮"
PARAGRAPHS = ["潮水漫过石阶。", "灯塔照亮了海面。", "附记：灯塔每晚点亮。"]


class SupplementalHandler(ReplayHandler):
    def do_GET(self):
        self.routes = self.server.routes
        self.server.visits[urlsplit(self.path).path] += 1
        super().do_GET()


def html_source(origin):
    source = make_sources(origin)[0]
    source.update(bookSourceName=TITLE, bookSourceUrl=origin + "/supplement",
                  searchUrl=origin + "/supplement/search?q={{key}}&page={{page}}")
    source["ruleContent"].update(content="@css:article@text", nextContentUrl="@css:.next@href",
                                 subContent="@css:aside.note@text", replaceRegex="##作者的话：##附记：")
    return source


@contextmanager
def supplemental_server(port=0):
    with ThreadingHTTPServer(("127.0.0.1", port), SupplementalHandler) as server:
        server.visits = Counter()
        server.routes = {
            **make_routes(),
            "/supplement/search": f'<div class="result"><a class="name" href="book">{TITLE}</a><span class="author">测试作者</span></div>',
            "/supplement/book": f'<h1>{TITLE}</h1><span class="author">测试作者</span><a class="toc" href="toc">目录</a>',
            "/supplement/toc": f'<div class="chapter"><a class="title" href="first">{CHAPTER}</a></div>',
            "/supplement/first": f'<article>{PARAGRAPHS[0]}</article><aside class="note">作者的话：灯塔每晚点亮。</aside>'
                                 '<a class="next" href="tail">下一页</a>',
            "/supplement/tail": f'<article>{PARAGRAPHS[1]}</article><aside class="note">次页附记，用于检查提取范围。</aside>',
            "/supplement/plain": '<article>没有附记的章节。</article>',
            "/supplement/note-only": '<aside class="note">独立附记。</aside>',
            "/supplement/script": {"body": "正文前段。", "next": "script-tail", "note": "作者说："},
            "/supplement/script-tail": {"body": "正文后段。", "note": "应忽略此段。"},
            "/supplement/extra-note": {"body": "此处原为渡口。"},
        }
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server
        finally:
            server.shutdown()
            thread.join()


def verify(command, origin, server):
    def call(op, **fields):
        reply = request(command, op, **fields)
        assert reply["ok"], reply
        return reply["result"]

    spec = html_source(origin)
    source, = call("import", sources=spec)["files"]
    first = dict(source=source, url=origin + "/supplement/first", next=origin + "/supplement/first")
    complete = call("content", **first)
    assert complete["body"].splitlines() == PARAGRAPHS, complete
    assert call("content", source=source, url=origin + "/supplement/plain")["body"] == "没有附记的章节。"

    # A failed refresh must leave the last complete chapter and its appendix.
    second = server.routes.pop("/supplement/tail")
    assert not request(command, "content", refresh=True, **first)["ok"]
    assert call("content", **first) == complete
    server.routes["/supplement/tail"] = second

    spec["ruleContent"].pop("content")
    assert call("import", sources=spec)["files"] == [source]
    assert call("content", source=source, url=origin + "/supplement/note-only")["body"] == "独立附记。"

    spec["ruleContent"] = {"content": "$.body", "nextContentUrl": "$.next",
                           "subContent": "@js:JSON.parse(result).note + JSON.parse(java.ajax("
                                         + repr(origin + "/supplement/extra-note") + ")).body"}
    assert call("import", sources=spec)["files"] == [source]
    scripted = dict(source=source, url=origin + "/supplement/script", next=origin + "/supplement/script")
    baseline = server.visits.copy()
    with_note = call("content", **scripted)
    assert with_note["body"].splitlines() == ["正文前段。", "正文后段。", "作者说：此处原为渡口。"], with_note
    assert server.visits - baseline == Counter({
        "/supplement/script": 1, "/supplement/script-tail": 1, "/supplement/extra-note": 1,
    }), server.visits
    second = server.routes.pop("/supplement/script-tail")
    assert not request(command, "content", refresh=True, **scripted)["ok"]
    assert server.visits["/supplement/extra-note"] == 1, server.visits
    assert call("content", **scripted) == with_note
    server.routes["/supplement/script-tail"] = second

    for rule, error in (("@js:throw new Error('subtitle failure')", None), ("@webjs:document.title", "WEBVIEW_REQUIRED")):
        spec["ruleContent"]["subContent"] = rule
        assert call("import", sources=spec)["files"] == [source]
        failed = request(command, "content", refresh=True, **scripted)
        assert not failed["ok"] and (error is None or failed["errorCode"] == error), failed
        assert call("content", **scripted) == with_note

    return first, complete, scripted, with_note


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-sub-content-") as state:
        command = [str(args.worker.resolve()), state]
        with supplemental_server() as server:
            html_query, html_chapter, js_query, js_chapter = verify(
                command, f"http://127.0.0.1:{server.server_port}", server,
            )
        assert request(command, "content", **html_query)["result"] == html_chapter
        assert request(command, "content", **js_query)["result"] == js_chapter
    print("First-page HTML and JavaScript supplements, chapter-wide replacement, failed refresh, and offline caches verified")


if __name__ == "__main__":
    main()
