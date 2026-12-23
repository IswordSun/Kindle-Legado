"""Replay online chapter titles extracted from the first content page."""

import argparse
from contextlib import contextmanager
from http.server import ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread

from source_replay import ReplayHandler, make_sources, request


BOOK = "章首标题回放"
TOC_TITLE = "目录题名"
PAGE_TITLE = "海港夜航"
BODY = "雨停了。\n海面亮起一盏灯。"


class ChapterTitleHandler(ReplayHandler):
    def do_GET(self):
        self.routes = self.server.routes
        super().do_GET()


def html_source(origin):
    source = make_sources(origin)[0]
    source.update(bookSourceName=BOOK, bookSourceUrl=origin + "/title",
                  searchUrl=origin + "/title/search?q={{key}}&page={{page}}")
    source["ruleContent"].update(content="@css:article@text", nextContentUrl="@css:.next@href",
                                 title="@css:h2.page-title@text")
    return source


@contextmanager
def title_server(port=0):
    with ThreadingHTTPServer(("127.0.0.1", port), ChapterTitleHandler) as server:
        server.routes = {
            "/title/search": f'<div class="result"><a class="name" href="book">{BOOK}</a><span class="author">测试作者</span></div>',
            "/title/book": f'<h1>{BOOK}</h1><span class="author">测试作者</span><a class="toc" href="toc">目录</a>',
            "/title/toc": f'<div class="chapter"><a class="title" href="first">{TOC_TITLE}</a></div>'
                          '<div class="chapter"><a class="title" href="other">另一章</a></div>',
            "/title/first": f'<h2 class="page-title">{PAGE_TITLE}</h2><article>雨停了。</article>'
                            '<a class="next" href="tail">下一页</a>',
            "/title/tail": '<h2 class="page-title">次页标题</h2><article>海面亮起一盏灯。</article>',
            "/title/other": '<article>这章沿用目录题名。</article>',
            "/title/script": {"body": "脚本样本。", "heading": "风从南边来"},
        }
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server
        finally:
            server.shutdown()
            thread.join()


def verify(command, origin, server):
    def result(op, **fields):
        reply = request(command, op, **fields)
        assert reply["ok"], reply
        return reply["result"]

    spec = html_source(origin)
    source, = result("import", sources=spec)["files"]
    catalog = {"source": source, "url": origin + "/title/toc"}
    chapters = result("toc", **catalog)
    assert [chapter["name"] for chapter in chapters] == [TOC_TITLE, "另一章"]
    first = dict(source=source, url=origin + "/title/first", next=origin + "/title/other")
    # An upgrade can retain a complete body from before titles were saved.
    title_rule = spec["ruleContent"].pop("title")
    assert result("import", sources=spec)["files"] == [source]
    assert result("content", **first) == {"body": BODY}
    spec["ruleContent"]["title"] = title_rule
    assert result("import", sources=spec)["files"] == [source]
    assert result("content", cached_read=True, **first) == {"body": BODY}
    original = result("content", refresh=True, **first)
    assert original == {"body": BODY, "chapterPageTitle": PAGE_TITLE}, original
    assert result("content", source=source, url=first["next"]) == {"body": "这章沿用目录题名。"}

    # A same-text refresh can change the chapter title without affecting its locator.
    updated_title = "雨后的海港"
    server.routes["/title/first"] = server.routes["/title/first"].replace(PAGE_TITLE, updated_title)
    assert result("content", cached_read=True, **first) == original
    updated = result("content", refresh=True, **first)
    assert updated == {"body": BODY, "chapterPageTitle": updated_title}, updated
    assert result("toc", **catalog) == chapters

    tail = server.routes.pop("/title/tail")
    assert not request(command, "content", refresh=True, **first)["ok"]
    assert result("content", cached_read=True, **first) == updated
    server.routes["/title/tail"] = tail

    script = dict(source=source, url=origin + "/title/script")
    spec["ruleContent"] = {"content": "$.body", "title": "@js:JSON.parse(result).heading"}
    assert result("import", sources=spec)["files"] == [source]
    scripted = result("content", **script)
    assert scripted == {"body": "脚本样本。", "chapterPageTitle": "风从南边来"}, scripted
    for rule in ("@js:throw new Error('optional title failure')", "@webjs:document.title"):
        spec["ruleContent"]["title"] = rule
        assert result("import", sources=spec)["files"] == [source]
        fallback = result("content", refresh=True, **script)
        assert fallback == {"body": "脚本样本。"}, fallback
        assert result("content", cached_read=True, **script) == fallback
    return first, updated


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-chapter-title-") as state:
        command = [str(args.worker.resolve()), state]
        with title_server() as server:
            first, cached = verify(command, f"http://127.0.0.1:{server.server_port}", server)
        assert request(command, "content", cached_read=True, **first)["result"] == cached
    print("First-page chapter titles, catalog identity, same-body refresh, fallback and offline cache verified")


if __name__ == "__main__":
    main()
