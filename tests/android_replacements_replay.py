"""Check that legacy global replacement rules no longer alter Kindle reading."""
import json
from base64 import b64decode
from http.server import ThreadingHTTPServer
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from threading import Thread

from epub_footnotes_replay import make_replacement_book
from footnotes_replay import FootnotePages
from source_replay import make_sources, request


def main(worker):
    with TemporaryDirectory(prefix="kindle-retired-replacements-") as directory:
        root = Path(directory)
        state, inbox = root / "state", root / "inbox"
        books = inbox / "books"
        books.mkdir(parents=True)
        txt = books / "Harbor.txt"
        txt.write_text("第一章 海风\n\n旧规则匹配这里，原文继续保留。\n", encoding="utf-8")
        make_replacement_book(books / "灯塔札记.epub")
        command = [str(worker.resolve()), str(state)]

        def call(op, **fields):
            reply = request(command, op, **fields)
            assert reply["ok"], (op, reply)
            return reply["result"]

        assert call("import_local_books", inbox=str(inbox))["added"] == 2

        def local_chapter(book):
            catalog = call("toc", source=book["source"], url=book["tocUrl"], book_name=book["name"])
            chapters = catalog["chapters"] if isinstance(catalog, dict) else catalog
            chapter = chapters[0]
            args = dict(source=book["source"], url=chapter["url"], book_url=book["bookUrl"],
                        toc_url=book["tocUrl"], book_name=book["name"], chapter_name=chapter["name"])
            return catalog, call("content", **args)

        local_books = call("shelf")
        before = {book["name"]: local_chapter(book) for book in local_books}
        assert "旧规则匹配这里" in before["Harbor"][1]["body"]
        assert b"<strong>" in b64decode(before["灯塔札记"][1]["bodyBase64"])
        legacy = state / "android-replace-rules.json"
        rules = [
            dict(id=index, pattern=pattern, replacement="全局替换", isRegex=False,
                 scopeContent=True, scopeTitle=True, order=index)
            for index, pattern in enumerate(("旧规则匹配这里", "引子", "海风", "港口晚风"), 1)
        ]
        legacy_bytes = json.dumps(dict(enabled=True, rules={rule["id"]: rule for rule in rules}),
                                  ensure_ascii=False).encode()
        legacy.write_bytes(legacy_bytes)

        for book in local_books:
            assert local_chapter(book) == before[book["name"]], book["name"]

        with ThreadingHTTPServer(("127.0.0.1", 0), FootnotePages) as server:
            server.routes = FootnotePages.routes
            thread = Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                origin = f"http://127.0.0.1:{server.server_port}"
                spec = make_sources(origin)[0]
                spec["ruleContent"].update(content="@css:article@text",
                                           nextContentUrl="@css:a[rel=next]@href",
                                           replaceRegex="##^甲段##引子##继续阅读。##接着读。")
                source, = call("import", sources=spec)["files"]
                url = origin + "/html/notes"
                query = dict(source=source, url=url, next=url, book_name="Online sample")
                result = call("content", **query)
                assert result["body"].startswith("引子真实可见的文字[1]接着读。"), result
                assert "presentation" not in result and "全局替换" not in result["body"]
                assert len(result["footnotes"]["references"]) == 2
                assert call("content", cached_read=True, **query) == result
            finally:
                server.shutdown()
                thread.join(timeout=6)

        assert legacy.read_bytes() == legacy_bytes
        assert not request(command, "android_replacements", inbox=str(inbox),
                           exchange={"action": "status"})["ok"]
    print("Legacy global rules are inert for TXT, EPUB and online chapters. Source cleanup and footnotes still apply.")


if __name__ == "__main__":
    main(Path(sys.argv[1]))
