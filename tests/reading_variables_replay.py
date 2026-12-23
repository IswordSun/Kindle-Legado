"""Verify per-work and per-chapter state from detail through the native reader."""

from argparse import ArgumentParser
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import urlsplit

from source_replay import request


class Pages(BaseHTTPRequestHandler):
    def do_GET(self):
        _, work, route = urlsplit(self.path).path.split("/", 2)
        if route == "entry":
            self.send_response(302)
            self.send_header("Location", f"/{work}/detail")
            self.end_headers()
            return
        label = "甲" if work == "alpha" else "乙"
        values = {
            "detail": {"name": "同名网文", "id": label, "toc": f"/{work}/catalog"},
            "catalog": {"chapters": [
                {"name": "上章", "url": f"/{work}/one?token={label}上"},
                {"name": "下章", "url": f"/{work}/two?token={label}下"},
            ]},
            "one": {"body": "跨进程正文", "next": f"/{work}/one-next"},
            "one-next": {"body": "跨分页正文"},
            "two": {"body": "下一章正文"},
        }
        data = json.dumps(values[route], ensure_ascii=False).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *_):
        pass


@contextmanager
def replay():
    with ThreadingHTTPServer(("127.0.0.1", 0), Pages) as server:
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server.server_port
        finally:
            server.shutdown()
            thread.join()


def config(origin):
    return {
        "bookSourceName": "隔离作品验证",
        "bookSourceUrl": origin,
        "bookSourceType": 0,
        "searchUrl": f"{origin}/alpha/catalog",
        "ruleBookInfo": {
            "name": "$.name", "tocUrl": "$.toc",
            "intro": """@js:(function(){
                const id = JSON.parse(result).id;
                if (!book.bookUrl.endsWith('/entry') || !book.putVariable('work', id)) throw Error('unbound work');
                return book.getVariable('work');
            })()""",
        },
        "ruleToc": {
            "chapterList": "$.chapters", "chapterName": "$.name", "chapterUrl": "$.url",
            "formatJs": """if (!book.getVariable('work') || !chapter.putVariable('page', title)) {
                throw Error('variables unavailable in catalog');
            }
            title + book.getVariable('work');""",
        },
        "ruleContent": {
            "content": """@js:(function() {
                const bookToken = book.getVariable('work');
                const chapterToken = chapter.getVariable('page');
                if (!bookToken || !chapterToken || !book.tocUrl.endsWith('/catalog')) throw Error('state missing');
                return bookToken + chapterToken + JSON.parse(result).body;
            })()""",
            "nextContentUrl": "$.next",
        },
    }


def details(call, origin):
    source, = call("import", sources=config(origin))["files"]
    works = []
    for slug, label in (("alpha", "甲"), ("beta", "乙")):
        url = f"{origin}/{slug}/entry"
        detail = call("detail", source=source, url=url)
        assert detail["intro"] == label, detail
        works.append((source, slug, label, url, detail["tocUrl"]))
    return works


def check(call, work, *, refresh=False):
    source, _, label, book_url, toc_url = work
    chapters = call("toc", source=source, url=toc_url, book_url=book_url, refresh=refresh)
    assert [item["name"] for item in chapters] == [f"上章{label}", f"下章{label}"], chapters
    first, second = [item["url"] for item in chapters]
    body = call("content", source=source, url=first, next=second, book_url=book_url,
                toc_url=toc_url, refresh=refresh)["body"]
    assert body == f"{label}上章跨进程正文\n{label}上章跨分页正文", body
    second_body = call("content", source=source, url=second, book_url=book_url,
                       toc_url=toc_url, refresh=refresh)["body"]
    assert second_body == f"{label}下章下一章正文", second_body
    return chapters, body


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument("--reader", type=Path)
    parser.add_argument("--font", type=Path)
    args = parser.parse_args()
    if bool(args.reader) != bool(args.font):
        parser.error("--reader and --font are used together")
    worker = str(args.worker.resolve())
    with TemporaryDirectory(prefix="kindle-reading-vars-") as tmp:
        root = Path(tmp)

        def call(op, **fields):
            result = request(["env", f"KL_SOURCE_CACHE={root / 'private'}", worker, str(root / "state")], op, **fields)
            assert result["ok"], (op, result)
            return result["result"]

        with replay() as port:
            works = details(call, f"http://127.0.0.1:{port}")
            if args.reader:
                source, _, _, book_url, toc_url = works[0]
                manifest = root / "book.json"
                manifest.write_text(json.dumps(dict(source=source, bookUrl=book_url, tocUrl=toc_url)))
                command = [str(args.reader.resolve()), "--book", str(args.font.resolve()), str(manifest),
                           worker, str(root / "state"), str(root / "position.json"), str(root / "page.pgm")]
                result = subprocess.run(command, env={**os.environ, "KL_SOURCE_CACHE": str(root / "private")},
                                        capture_output=True, text=True, timeout=35)
                assert result.returncode == 0 and (root / "page.pgm").stat().st_size > 100, result.stderr
            online = [check(call, work, refresh=True) for work in works]
            assert len(list((root / "private").glob("book-variables-*.json"))) == 2
            assert len(list((root / "private").glob("chapter-variables-*.json"))) == 4
        assert [check(call, work) for work in works] == online
    print("work and chapter variables across detail, catalog formatting, chapter pages and offline cache passed")


if __name__ == "__main__":
    main()
