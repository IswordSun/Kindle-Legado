"""Verify search across enabled sources with both slow and failed responses."""

import argparse
import json
import select
import subprocess
import time
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager, suppress
from http.server import ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Condition, Event, Thread
from urllib.parse import urlsplit

from source_replay import BOOK, KEYWORD, ReplayHandler, make_sources, request


class SearchHandler(ReplayHandler):
    def do_GET(self):
        path = urlsplit(self.path).path
        with self.server.changed:
            self.server.visits[path] += 1
            self.server.changed.notify_all()
        if path == "/late/search":
            self.server.release_slow.wait(timeout=20)
            self.path = self.path.replace("/late/", "/html/")
            with suppress(BrokenPipeError, ConnectionResetError):
                super().do_GET()
        elif path.startswith("/slow/"):
            self.server.release_slow.wait(timeout=30)
            with suppress(BrokenPipeError, ConnectionResetError):
                self.send_error(503)
        elif path in ("/limited/search", "/login/search"):
            # The body looks like a valid search result, but its HTTP status still means failure.
            data = self.routes["/html/search"].encode()
            self.send_response(401 if path == "/login/search" else 429)
            if path == "/login/search":
                self.send_header("WWW-Authenticate", 'Basic realm="replay"')
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        elif path in ("/login/book", "/denied/book"):
            self.send_error(401 if path == "/login/book" else 403)
        else:
            super().do_GET()


@contextmanager
def search_server(host="127.0.0.1", handler=SearchHandler):
    with ThreadingHTTPServer((host, 0), handler) as server:
        server.visits = Counter()
        server.changed = Condition()
        server.release_slow = Event()
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server
        finally:
            server.release_slow.set()
            server.shutdown()
            thread.join()


def all_sources(origin):
    html, api = make_sources(origin)
    return [html, api] + [
        dict(html, bookSourceUrl=f"{origin}/{path}", bookSourceName=name,
             searchUrl=html["searchUrl"].replace("/html/search", f"/{path}/search"))
        for path, name in [("slow", "慢响应源"), ("limited", "限流源"), ("login", "需登录源"), ("disabled", "停用源")]
    ]


def preview_sources(origin):
    html, api, _, limited, login, _ = all_sources(origin)
    late = dict(html, bookSourceUrl=f"{origin}/late", bookSourceName="A 稍后返回",
                searchUrl=html["searchUrl"].replace("/html/search", "/late/search"))
    return [html, api, late, limited, login]


def verify_preview(command, origin, server):
    files = request(command, "import", sources=preview_sources(origin))["result"]["files"]
    query = dict(op="search_sources", key=KEYWORD, page=1, preview=True)
    start = time.monotonic()
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0) as job:
        try:
            job.stdin.write(json.dumps(query).encode())
            job.stdin.close()
            assert select.select([job.stdout], [], [], 5)[0], "fast results blocked by slow source"
            early = json.loads(job.stdout.readline())["result"]
            elapsed = time.monotonic() - start
            assert early.get("preview") and job.poll() is None, early
            assert [hit["source"] for hit in early["books"]] == files[:2], early
            server.release_slow.set()
            assert job.wait(timeout=10) == 0
            final = json.loads(job.stdout.read())["result"]
        finally:
            if job.poll() is None:
                job.kill()
    assert final["books"][1:] == early["books"] and final["books"][0]["source"] == files[2], final
    assert final["successful"] == 3 and final["loginRequired"] == final["rateLimited"] == 1
    assert server.visits == Counter(f"/{key}/search" for key in ("late", "html", "json", "login", "limited"))
    print(f"First results in {elapsed:.3f}s with a slow source still waiting, one request per source")
    # Single-source and empty searches always use a single final JSON reply.
    scoped = request(command, **query, source=files[0])["result"]
    assert scoped["books"] == early["books"][:1] and "preview" not in scoped
    empty = request(command, **dict(query, page=2))["result"]
    assert empty["books"] == [] and "preview" not in empty


def verify(command, origin, server):
    def require(op, **fields):
        reply = request(command, op, **fields)
        assert reply["ok"], (op, reply)
        return reply["result"]

    empty = require("search_sources", key=KEYWORD, page=1)
    assert empty == {"books": [], "total": 0, "successful": 0, "failed": 0, "unfinished": 0, "truncated": False}, empty
    imported = require("import", sources=all_sources(origin))
    html, api, _, limited, login, disabled = imported["files"]
    require("set_source", source=disabled, enabled=False)

    with ThreadPoolExecutor(max_workers=1) as pool:
        job = pool.submit(require, "search_sources", key=KEYWORD, page=1)
        with server.changed:
            assert server.changed.wait_for(lambda: all(server.visits[path] for path in
                                           ("/slow/search", "/html/search", "/json/search", "/limited/search")), timeout=5)
        assert not job.done(), "the slow request should still be pending while both healthy sources respond"
        reply = job.result(timeout=14)
    server.release_slow.set()
    assert (reply["total"], reply["successful"], reply["failed"], reply["unfinished"], reply["truncated"]) == (5, 2, 3, 0, False), reply
    assert reply.get("loginRequired") == 1 and server.visits["/login/search"] == 1, reply
    assert reply.get("rateLimited") == 1 and server.visits["/limited/search"] == 1, reply
    assert not server.visits["/disabled/search"]
    assert [(b["name"], b["source"], b["sourceName"], b["bookUrl"]) for b in reply["books"]] == [
        (BOOK, html, "HTML 回放", f"{origin}/html/book"),
        (BOOK, api, "JSON 回放", f"{origin}/json/book"),
    ], reply
    for row in reply["books"]:
        detail = require("detail", source=row["source"], url=row["bookUrl"])
        assert detail["tocUrl"] == row["bookUrl"].removesuffix("/book") + "/toc", detail
    scoped = require("search_sources", source=api, key=KEYWORD, page=1)
    assert scoped["total"] == 1 and scoped["books"] == [reply["books"][1]], scoped
    failure = request(command, "search", source=limited, key=KEYWORD, page=1)
    assert not failure["ok"] and failure["errorCode"] == "RATE_LIMITED", failure
    failure = request(command, "search", source=login, key=KEYWORD, page=1)
    assert not failure["ok"] and failure["errorCode"] == "SOURCE_LOGIN_REQUIRED", failure
    scoped = require("search_sources", source=login, key=KEYWORD, page=1)
    assert scoped["books"] == [] and scoped["loginRequired"] == scoped["failed"] == 1, scoped
    for route, code in [("login/book", "SOURCE_LOGIN_REQUIRED"), ("denied/book", "SOURCE_HTTP_FAILED")]:
        failure = request(command, "detail", source=login, url=f"{origin}/{route}")
        assert not failure["ok"] and failure["errorCode"] == code, failure
    assert not request(command, "search_sources", source=disabled, key=KEYWORD, page=1)["ok"]


def verify_resume(command, origin, server):
    html, _ = make_sources(origin)
    slow = [dict(html, bookSourceName=f"A{index:02}", bookSourceUrl=f"{origin}/slow/{index}",
                 searchUrl=html["searchUrl"].replace("/html/search", f"/slow/{index}/search"))
            for index in range(12)]
    sources = slow + [dict(html, bookSourceName="Z 正常书源")]
    assert request(command, "import", sources=sources)["ok"]
    first = request(command, "search_sources", key=KEYWORD, page=1)["result"]
    assert first["books"] == [] and first["unfinished"] > 0 and not server.visits["/html/search"], first
    offset = first.get("nextSourceOffset")
    assert offset is not None and 0 < offset <= len(slow), first
    earlier = tuple(server.visits[f"/slow/{index}/search"] for index in range(offset))
    next_batch = request(command, "search_sources", key=KEYWORD, page=1, sourceOffset=offset)["result"]
    assert next_batch["unfinished"] == 0 and "nextSourceOffset" not in next_batch, next_batch
    assert [book["name"] for book in next_batch["books"]] == [BOOK], next_batch
    assert tuple(server.visits[f"/slow/{index}/search"] for index in range(offset)) == earlier
    assert server.visits["/html/search"] == 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-preview-") as state, search_server() as server:
        verify_preview([str(args.worker.resolve()), state], f"http://127.0.0.1:{server.server_port}", server)
    with TemporaryDirectory(prefix="kindle-legado-search-") as state, search_server() as server:
        verify([str(args.worker.resolve()), state], f"http://127.0.0.1:{server.server_port}", server)
    with TemporaryDirectory(prefix="kindle-legado-search-resume-") as state, search_server() as server:
        verify_resume([str(args.worker.resolve()), state], f"http://127.0.0.1:{server.server_port}", server)
    print("Concurrent search, deadline continuation, disabled sources, timeout, authentication, and source routing passed")


if __name__ == "__main__":
    main()
