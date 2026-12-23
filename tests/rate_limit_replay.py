"""Replay source-wide HTTP 429 backoff across separate Kindle worker processes."""

import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager, suppress
from email.utils import formatdate
from http.server import ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Event, Thread
from time import monotonic, sleep, time
from urllib.parse import urlsplit

from source_replay import KEYWORD, ReplayHandler, make_sources, request


DELAY = 15


class RateHandler(ReplayHandler):
    protocol_version = "HTTP/1.1"
    routes = {
        **ReplayHandler.routes,
        "/cooldown/toc": '<div class="chapter"><a class="title" href="chapter">回放</a></div>',
        "/cooldown/chapter": '<article>缓存首段。</article><a class="next" href="chapter_2">下一页</a>',
        "/cooldown/chapter_2": '<article>缓存末段。</article>',
    }

    def do_GET(self):
        path = urlsplit(self.path).path
        self.server.visits[path] += 1
        if path == "/cooldown/chapter_2" and self.server.limit_chapter:
            self.limit(str(DELAY))
        elif path == "/cooldown/date":
            self.limit(formatdate(time() + 90, usegmt=True))
        elif path == "/cooldown/skew":
            server_time = time() - 3600
            self.limit(formatdate(server_time + 42, usegmt=True), server_date=formatdate(server_time, usegmt=True))
        elif path == "/cooldown/missing":
            self.limit(None)
        elif path == "/cooldown/invalid":
            self.limit("invalid")
        elif path == "/cooldown/overflow":
            self.limit("9" * 30)
        elif path == "/cooldown/zero":
            self.limit("0")
        elif path == "/cooldown/stalled":
            self.limit(str(DELAY), hold_body=True)
        elif path == "/cooldown/race-long":
            self.limit("60")
        elif path == "/cooldown/race-short":
            self.server.short_started.set()
            self.server.release_short.wait(10)
            self.limit("5")
        else:
            super().do_GET()

    def limit(self, value, hold_body=False, server_date=None):
        if server_date is None:
            self.send_response(429)
        else:
            self.send_response_only(429)
            self.send_header("Date", server_date)
        if value is not None:
            self.send_header("Retry-After", value)
        self.send_header("Content-Length", "1" if hold_body else "0")
        self.send_header("Connection", "close")
        self.end_headers()
        if hold_body:
            if not self.server.release.wait(10):
                self.server.body_wait_expired.set()
            with suppress(BrokenPipeError, ConnectionResetError):
                self.wfile.write(b"x")


@contextmanager
def rate_server():
    with ThreadingHTTPServer(("127.0.0.1", 0), RateHandler) as server:
        server.visits = Counter()
        server.limit_chapter = False
        server.release = Event()
        server.body_wait_expired = Event()
        server.short_started = Event()
        server.release_short = Event()
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server
        finally:
            server.release.set()
            server.release_short.set()
            server.shutdown()
            thread.join()


def verify(command, origin, server):
    def call(op, **fields):
        return request(command, op, **fields)

    def require_limit(op, seconds, **fields):
        result = call(op, **fields)
        assert not result["ok"] and result["errorCode"] == "RATE_LIMITED", result
        assert result["retryAfterSeconds"] in seconds, result

    modes = ("book", "healthy", "date", "skew", "missing", "invalid", "overflow", "zero", "stalled", "race")
    template = make_sources(origin)[0]
    template["ruleContent"]["nextContentUrl"] = "@css:a.next@href"
    imported = call("import", sources=[
        dict(template, bookSourceUrl=f"{origin}/source-{mode}", bookSourceName=mode) for mode in modes
    ])
    sources = dict(zip(modes, imported["result"]["files"], strict=True))
    source = sources["book"]
    toc = {"source": source, "url": origin + "/cooldown/toc"}
    chapter = {"source": source, "url": origin + "/cooldown/chapter"}
    catalog = call("toc", **toc)
    content = call("content", **chapter)
    assert catalog["ok"] and content["result"]["body"] == "缓存首段。\n缓存末段。", content

    server.limit_chapter = True
    require_limit("content", range(DELAY - 1, DELAY + 1), **chapter, refresh=True)
    expires = monotonic() + DELAY + .1
    expected_visits = server.visits.copy()
    assert call("toc", **toc) == catalog
    assert call("content", **chapter) == content
    remaining = range(1, DELAY + 1)
    require_limit("toc", remaining, **toc, refresh=True)
    require_limit("detail", remaining, source=source, url=origin + "/html/book")
    require_limit("content", remaining, **chapter, refresh=True)
    require_limit("content", remaining, source=source, url=origin + "/html/chapter-2", cache_only=True)
    limited_search = call("search_sources", source=source, key=KEYWORD, page=1)["result"]
    assert limited_search["rateLimited"] == limited_search["failed"] == 1, limited_search
    assert not limited_search["books"] and server.visits == expected_visits, server.visits
    assert call("search", source=sources["healthy"], key=KEYWORD, page=1)["ok"]
    assert server.visits["/html/search"] == 1, server.visits

    for mode, accepted in (
        ("date", range(88, 91)), ("skew", range(41, 43)), ("missing", range(4, 6)), ("invalid", range(4, 6)),
        ("overflow", range(86_399, 86_401)), ("zero", (0,)), ("stalled", range(DELAY - 1, DELAY + 1)),
    ):
        path = "/cooldown/" + mode
        require_limit("detail", accepted, source=sources[mode], url=origin + path)
        assert server.visits[path] == 1, server.visits
    assert not server.body_wait_expired.is_set(), "worker waited for the 429 response body"
    server.release.set()
    for mode in ("date", "skew", "overflow", "stalled"):
        path = "/cooldown/" + mode
        failed = call("detail", source=sources[mode], url=origin + path)
        assert failed["errorCode"] == "RATE_LIMITED" and failed["retryAfterSeconds"] > 0, failed
        assert server.visits[path] == 1, server.visits
    require_limit("detail", (0,), source=sources["zero"], url=origin + "/cooldown/zero")
    assert server.visits["/cooldown/zero"] == 2, server.visits

    race = sources["race"]
    with ThreadPoolExecutor(max_workers=1) as pool:
        # This request enters the server first, but delivers its shorter deadline last.
        short = pool.submit(require_limit, "detail", range(4, 6), source=race, url=origin + "/cooldown/race-short")
        try:
            assert server.short_started.wait(6)
            require_limit("detail", range(59, 61), source=race, url=origin + "/cooldown/race-long")
        finally:
            server.release_short.set()
        short.result()
    require_limit("detail", range(50, 61), source=race, url=origin + "/cooldown/race-short")
    assert server.visits["/cooldown/race-short"] == 1, server.visits

    sleep(max(0, expires - monotonic()))
    server.limit_chapter = False
    # On a busy emulator the guest clock may advance more slowly than the fixture clock.
    wait_until = monotonic() + 12
    while True:
        visits_before_retry = server.visits.copy()
        reply = call("content", **chapter, refresh=True)
        if reply == content:
            break
        assert reply["errorCode"] == "RATE_LIMITED" and server.visits == visits_before_retry, reply
        assert monotonic() < wait_until, reply
        sleep(.35)
    assert server.visits["/cooldown/chapter_2"] == 3, server.visits
    return toc, chapter, catalog, content


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-backoff-") as state:
        command = [str(args.worker.resolve()), state]
        with rate_server() as server:
            toc, chapter, catalog, content = verify(command, f"http://127.0.0.1:{server.server_port}", server)
        assert request(command, "toc", **toc) == catalog
        assert request(command, "content", **chapter) == content
    print("HTTP 429 headers, backoff expiry, source isolation and offline caches verified")


if __name__ == "__main__":
    main()
