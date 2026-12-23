"""Exercise announced, streamed, and decoded source response limits."""

import argparse
from collections import Counter
from contextlib import contextmanager, suppress
import gzip
from http.server import ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Event, Thread
from urllib.parse import urlsplit

from source_replay import KEYWORD, ReplayHandler, make_sources, request


LIMIT = 6 * 1024 * 1024
CHUNK = 64 * 1024
PARAGRAPH = '<article>传到下一页的文字。</article>'.encode()
PADDED = PARAGRAPH.ljust(LIMIT, b" ")
OVERSIZED = PADDED + b" " * CHUNK
COMPRESSED = gzip.compress(OVERSIZED)


class SizeHandler(ReplayHandler):
    protocol_version = "HTTP/1.1"
    routes = {
        "/size/toc": '<div class="chapter"><a class="title" href="chapter">第一章</a></div>',
        "/size/chapter": '<article>本章开头。</article><a class="next" href="chapter_2">下一页</a>',
        "/size/chapter_2": '<article>本章结尾。</article>',
        "/size/xpath-overlap": '<div class="chapter">' * 36 + "x" * (256 * 1024)
                               + "正文。" + "</div>" * 36,
    }

    def do_GET(self):
        path = urlsplit(self.path).path
        self.server.visits[path] += 1
        mode = {
            "/size/chapter_2": self.server.tail_mode,
            "/size/search": "declared",
            "/size/auth": "auth",
            "/size/boundary": "boundary",
        }.get(path)
        if mode is None:
            return super().do_GET()
        release = self.server.release
        self.send_response(401 if mode == "auth" else 200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Connection", "close")
        if mode == "auth":
            self.send_header("WWW-Authenticate", 'Basic realm="replay"')
        if mode in ("chunked", "gzip"):
            self.send_header("Transfer-Encoding", "chunked")
        else:
            self.send_header("Content-Length", str(LIMIT if mode == "boundary" else LIMIT + 1))
        if mode == "gzip":
            self.send_header("Content-Encoding", "gzip")
        self.end_headers()
        if mode == "boundary":
            self.wfile.write(PADDED)
            return
        with suppress(BrokenPipeError, ConnectionResetError):
            if mode in ("chunked", "gzip"):
                body = COMPRESSED if mode == "gzip" else OVERSIZED
                for start in range(0, len(body), CHUNK):
                    chunk = body[start:start + CHUNK]
                    self.wfile.write(f"{len(chunk):x}\r\n".encode() + chunk + b"\r\n")
            # Headers-only and chunked fixtures pause before completing the body.
            if not release.wait(timeout=12):
                self.server.body_wait_expired.set()


@contextmanager
def size_server():
    with ThreadingHTTPServer(("127.0.0.1", 0), SizeHandler) as server:
        server.visits = Counter()
        server.release = Event()
        server.body_wait_expired = Event()
        server.tail_mode = None
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server
        finally:
            server.release.set()
            server.shutdown()
            thread.join()


def verify(command, origin, server):
    def finish_response():
        assert not server.body_wait_expired.is_set(), "worker waited for the sender to finish"
        server.release.set()
        server.release = Event()

    spec = make_sources(origin)[0]
    spec.update(bookSourceUrl=origin + "/size", searchUrl=origin + "/size/search?q={{key}}&page={{page}}")
    spec["ruleContent"]["nextContentUrl"] = "@css:a.next@href"
    source, = request(command, "import", sources=spec)["result"]["files"]
    directory = {"source": source, "url": origin + "/size/toc"}
    chapter = {"source": source, "url": origin + "/size/chapter"}
    catalog = request(command, "toc", **directory)
    full = request(command, "content", **chapter)
    assert catalog["ok"] and full["result"]["body"] == "本章开头。\n本章结尾。", (catalog, full)
    for mode in ("declared", "chunked", "gzip"):
        server.tail_mode = mode
        failed = request(command, "content", **chapter, refresh=True)
        assert not failed["ok"] and failed["errorCode"] == "SOURCE_PAGE_TOO_LARGE", (mode, failed)
        finish_response()
        assert request(command, "content", **chapter) == full
    assert server.visits["/size/chapter_2"] == 4, server.visits
    page = request(command, "content", source=source, url=origin + "/size/boundary")
    assert page["ok"] and page["result"]["body"] == "传到下一页的文字。", page
    denied = request(command, "detail", source=source, url=origin + "/size/auth")
    assert not denied["ok"] and denied["errorCode"] == "SOURCE_LOGIN_REQUIRED", denied
    finish_response()
    search = request(command, "search_sources", source=source, key=KEYWORD, page=1)["result"]
    assert search["books"] == [] and search["oversizedResponses"] == search["failed"] == 1, search
    finish_response()

    # Overlapping XPath elements can serialize many times the size of one HTTP response.
    # Bound that intermediate output even when an inline rule would shrink the final text.
    expanded = {"source": source, "url": origin + "/size/xpath-overlap"}
    elements = "//div[@class='chapter']"
    for selector in (
        elements,
        f"({elements})[position()<=18]&&({elements})[position()>18]",
    ):
        spec["ruleContent"]["content"] = f"@XPath:{selector}##x+##"
        assert request(command, "import", sources=spec)["result"]["files"] == [source]
        assert not request(command, "content", **expanded)["ok"]
        assert request(command, "cache_info", kind="content", **expanded)["result"]["state"] == "missing"
    return directory, catalog, chapter, full


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-body-limit-") as state:
        command = [str(args.worker.resolve()), state]
        with size_server() as server:
            directory, catalog, chapter, full = verify(command, f"http://127.0.0.1:{server.server_port}", server)
        assert request(command, "toc", **directory) == catalog
        assert request(command, "content", **chapter) == full
    print("Announced, streamed, and gzip response limits plus exact boundary, XPath expansion, and offline cache verified")


if __name__ == "__main__":
    main()
