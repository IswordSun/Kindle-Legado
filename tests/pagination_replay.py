"""Replay linked chapter pages and interrupted downloads against the Kindle worker."""

import argparse
from collections import Counter
from contextlib import contextmanager
from hashlib import md5
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import socket
import sys
from tempfile import TemporaryDirectory
from threading import Thread

from source_replay import ReplayHandler, make_sources, request

LARGE_CHAPTER = "缓存写入回放。" * 12000
CHAPTER_LIMIT = 2 * 1024 * 1024


class PagedHandler(ReplayHandler):
    routes = {
        "/pages/toc": '<div class="chapter"><a class="title" href="chapter-a">海风</a></div>'
                      '<a class="next" href="toc#self">当前页</a>'
                      '<a class="next" href="toc?pg=2">下一页</a>',
        "/pages/chapter-a": '<article>第一段。</article>'
                            '<a class="next" href="sheet-two">第二页</a>'
                            '<a class="next" href="sheet-three">第三页</a>'
                            '<a class="next" href="chapter-b">下一章</a>',
        "/pages/sheet-two": '<article>第二段。</article><a class="next" href="chapter-a#top">返回</a>',
        "/pages/sheet-three": '<article>第三段。</article>',
        "/pages/chapter-b": '<article>另一章。</article><a class="next" href="chapter-b_2">下一页</a>',
        "/pages/chapter-b_2": '<article>下一段。</article><a class="next" href="chapter-b#top">返回</a>',
        "/pages/json-toc": {"items": [{"title": "上篇", "url": "json-a"}], "next": ["page:json-toc-2"]},
        "/pages/json-toc-2": {"items": [{"title": "下篇", "url": "json-b"}], "next": ["page:json-toc#again"]},
        "/pages/json-a": {"body": "上篇开头。", "next": ["page:json-sheet", "page:json-b"]},
        "/pages/json-sheet": {"body": "上篇结尾。", "next": ["page:json-a"]},
        "/mixed/toc": '<div class="chapter"><a class="title" href="first">第一章</a></div>'
                      '<a class="next" href="toc-2" data-page="page:toc-2">下一页</a>',
        "/mixed/toc-2": '<div class="chapter"><a class="title" href="second">第二章</a></div>',
        "/mixed/first": '<article>首页｜删掉｜第一页。重复重复。</article>'
                        '<a class="next" data-page="page:rawfirst-tail">下一页</a>',
        "/mixed/first-tail": '<article>第二页。</article>',
    }

    def do_GET(self):
        self.server.visits[self.path] += 1
        if self.path == "/pages/start":
            self.send_response(302)
            self.send_header("Location", "toc")
            self.end_headers()
        elif self.path == "/pages/toc?pg=2":
            status = self.server.toc_status
            self.html(status, '<div class="chapter"><a class="title" href="chapter-a">海风</a></div>'
                              + self.server.extra_chapters +
                              '<div class="chapter"><a class="title" href="chapter-b">来信</a></div>'
                              '<a class="next" href="toc#return">回到第一页</a>')
        elif self.path == "/pages/sheet-three" and self.server.chapter_failure:
            failure = self.server.chapter_failure
            if failure == "disconnect":
                self.connection.shutdown(socket.SHUT_RDWR)
                self.close_connection = True
            elif failure == "empty":
                self.html(200, "<main>维护页面</main>")
            elif failure == "login":
                self.html(401, "<article>请先登录。</article>")
            else:
                self.html(429, "<article>限流，请稍后访问。</article>", retry_after="0")
        elif self.path == "/pages/large-cache":
            self.html(200, f"<article>{self.server.large_body}</article>")
        elif self.path.startswith("/pages/long?part="):
            part = int(self.path.rsplit("=", 1)[1])
            self.html(200, f'<article>第 {part} 页。</article><a class="next" href="?part={part + 1}">下一页</a>')
        else:
            super().do_GET()

    def html(self, status, body, retry_after=None):
        payload = body.encode()
        self.send_response(status)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(payload)))
        if retry_after is not None:
            self.send_header("Retry-After", retry_after)
        self.end_headers()
        self.wfile.write(payload)


@contextmanager
def paged_server():
    with ThreadingHTTPServer(("127.0.0.1", 0), PagedHandler) as server:
        server.visits = Counter()
        server.toc_status = 200
        server.extra_chapters = ""
        server.chapter_failure = None
        server.large_body = LARGE_CHAPTER
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server
        finally:
            server.shutdown()
            thread.join()


def verify(command, origin, server):
    state = Path(command[-1])
    spec = make_sources(origin)[0]
    spec["lastUpdateTime"] = 101
    spec["ruleToc"]["nextTocUrl"] = "@css:a.next@href"
    spec["ruleContent"]["nextContentUrl"] = "@css:a.next@href"
    imported = request(command, "import", sources=spec)
    assert imported["ok"], imported
    source = imported["result"]["files"][0]
    toc = origin + "/pages/start"
    first = origin + "/pages/chapter-a"
    last = origin + "/pages/chapter-b"

    server.toc_status = 503
    failed = request(command, "toc", source=source, url=toc)
    assert not failed["ok"] and failed["errorCode"] == "SOURCE_HTTP_FAILED", failed
    server.toc_status = 200
    server.visits.clear()
    toc_reply = request(command, "toc", source=source, url=toc)
    assert toc_reply["ok"], toc_reply
    chapters = toc_reply["result"]
    assert [(row["name"], row["url"]) for row in chapters] == [("海风", first), ("来信", last)], chapters
    assert server.visits == {"/pages/start": 1, "/pages/toc": 1, "/pages/toc?pg=2": 1}, server.visits

    for failure, expected in [("limit", "RATE_LIMITED"), ("disconnect", "NETWORK_FAILED"),
                              ("empty", "SOURCE_PARSE_FAILED"), ("login", "SOURCE_LOGIN_REQUIRED")]:
        server.chapter_failure = failure
        reply = request(command, "content", source=source, url=first, next=last, cache_only=True)
        assert not reply["ok"] and reply["errorCode"] == expected, reply
        assert not list(state.rglob("*.txt")), "a failed chapter was cached"
    server.chapter_failure = None
    endless = request(command, "content", source=source, url=origin + "/pages/long?part=1")
    assert not endless["ok"] and endless["errorCode"] == "SOURCE_PARSE_FAILED", endless
    assert sum(n for path, n in server.visits.items() if path.startswith("/pages/long?")) == 64
    assert not list(state.rglob("*.txt")), "the page limit published a partial chapter"
    server.visits.clear()
    full = request(command, "content", source=source, url=first, next=last)
    assert full["ok"] and full["result"]["body"].split() == ["第一段。", "第二段。", "第三段。"], full
    assert server.visits == {"/pages/chapter-a": 1, "/pages/sheet-two": 1, "/pages/sheet-three": 1}, server.visits

    # A failed repair leaves the previous fingerprint record and no staging file.
    [cached] = state.rglob("*.txt")
    original = cached.read_bytes()
    server.chapter_failure = "login"
    failed = request(command, "content", source=source, url=first, next=last, refresh=True)
    assert not failed["ok"] and failed["errorCode"] == "SOURCE_LOGIN_REQUIRED", failed
    assert request(command, "content", source=source, url=first, next=last) == full
    assert cached.read_bytes() == original
    server.chapter_failure = None
    cached.unlink()
    cached.mkdir()
    failed = request(command, "content", source=source, url=first, next=last)
    assert not failed["ok"], failed
    assert set(cached.parent.iterdir()) == {cached, cached.with_suffix(".provenance")}
    cached.rmdir()
    assert request(command, "content", source=source, url=first, next=last) == full
    assert cached.read_bytes() == original

    truncated = original.split(b"\n", 1)[0]
    assert truncated and truncated != original
    for invalid in (b"", b" \n\t", b"incomplete\x00chapter", b"\xff", b"x" * (CHAPTER_LIMIT + 1), truncated):
        cached.write_bytes(invalid)
        server.chapter_failure = "login"
        failed = request(command, "content", source=source, url=first, next=last, cache_only=True)
        assert not failed["ok"] and failed.get("errorCode") == "SOURCE_LOGIN_REQUIRED", failed
        assert cached.read_bytes() == invalid
        server.chapter_failure = None
        assert request(command, "content", source=source, url=first, next=last, cache_only=True) == {
            "ok": True, "result": {"cached": True}
        }
        assert cached.read_bytes() == original

    first_sidecar = cached.with_suffix(".provenance")
    metadata = first_sidecar.read_bytes()
    first_sidecar.unlink()
    cached.write_bytes(b"x" * CHAPTER_LIMIT)
    visits = server.visits.copy()
    at_limit = request(command, "content", source=source, url=first, next=last)
    assert at_limit["ok"] and len(at_limit["result"]["body"]) == CHAPTER_LIMIT
    assert server.visits == visits
    cached.write_bytes(original)
    first_sidecar.write_bytes(metadata)

    # The worker must collect write errors even when a buffered write is its last operation.
    limit_file_size = """
import os, resource, signal, sys
limit = int(sys.argv[1])
resource.setrlimit(resource.RLIMIT_FSIZE, (limit, limit))
signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
os.execv(sys.argv[2], sys.argv[2:])
"""
    large_url = origin + "/pages/large-cache"
    limited = [sys.executable, "-c", limit_file_size, "131072", *command]
    failed = request(limited, "content", source=source, url=large_url, cache_only=True)
    assert not failed["ok"], failed
    assert server.visits["/pages/large-cache"] == 1, server.visits
    assert list(state.rglob("*.txt")) == [cached] and cached.read_bytes() == original
    assert not list(state.rglob("*.tmp")), "an unpublished cache file was left after a write failure"

    ready = request(command, "content", source=source, url=last, cache_only=True)
    assert ready == {"ok": True, "result": {"cached": True}}, ready
    tail = {"ok": True, "result": {"body": "另一章。\n下一段。"}}
    assert request(command, "content", source=source, url=large_url, cache_only=True) == ready
    large = {"ok": True, "result": {"body": LARGE_CHAPTER}}

    server.extra_chapters = '<div class="chapter"><a class="title" href="inserted">雨夜</a></div>'
    assert request(command, "toc", source=source, url=toc) == toc_reply
    refreshed = request(command, "toc", source=source, url=toc, refresh=True)
    assert refreshed["ok"], refreshed
    assert [row["url"] for row in refreshed["result"]] == [first, origin + "/pages/inserted", last], refreshed
    for status, code in [(503, "SOURCE_HTTP_FAILED"), (401, "SOURCE_LOGIN_REQUIRED")]:
        server.toc_status = status
        failed = request(command, "toc", source=source, url=toc, refresh=True)
        assert not failed["ok"] and failed["errorCode"] == code, failed
        assert request(command, "toc", source=source, url=toc) == refreshed
    server.toc_status = 200
    oversized = "x" * 4200
    server.extra_chapters = f'<div class="chapter"><a class="title" href="{oversized}">雨夜</a></div>'
    failed = request(command, "toc", source=source, url=toc, refresh=True)
    assert not failed["ok"], "an oversized chapter URL supplanted the previous catalog"
    assert request(command, "toc", source=source, url=toc) == refreshed
    assert cached.read_bytes() == original

    [catalog_file] = state.rglob("chapters/*.json")
    complete_catalog = catalog_file.read_bytes()
    rows = json.loads(complete_catalog)
    older_catalog = catalog_file.with_name(md5(toc.encode()).hexdigest() + ".json")
    older_catalog.write_text(json.dumps([rows[0], rows[-1]]))
    legacy_rows = older_catalog.read_bytes()
    catalog_sidecar = catalog_file.with_suffix(".provenance")
    metadata = catalog_sidecar.read_bytes()
    partial_catalog = json.dumps(rows[:1]).encode()
    catalog_file.write_bytes(partial_catalog)
    server.toc_status = 503
    refused = request(command, "toc", source=source, url=toc)
    assert not refused["ok"] and refused.get("errorCode") == "SOURCE_HTTP_FAILED", refused
    assert catalog_file.read_bytes() == partial_catalog and catalog_sidecar.read_bytes() == metadata
    assert older_catalog.read_bytes() == legacy_rows
    catalog_file.unlink()
    absent = request(command, "toc", source=source, url=toc)
    assert not absent["ok"] and absent.get("errorCode") == "SOURCE_HTTP_FAILED", absent
    assert not catalog_file.exists() and catalog_sidecar.read_bytes() == metadata
    large_catalog = "".join(
        f'<div class="chapter"><a class="title" href="new-{n}">新增第 {n} 章</a></div>'
        for n in range(1, 24)
    )
    limited_catalog = [sys.executable, "-c", limit_file_size, "512", *command]
    server.toc_status = 200
    server.extra_chapters = large_catalog
    failed = request(limited_catalog, "toc", source=source, url=toc, refresh=True)
    assert not failed["ok"] and not catalog_file.exists() and catalog_sidecar.is_file(), failed
    server.toc_status = 503
    absent = request(command, "toc", source=source, url=toc)
    assert not absent["ok"] and absent.get("errorCode") == "SOURCE_HTTP_FAILED", absent
    server.toc_status = 200
    valid_insert = '<div class="chapter"><a class="title" href="inserted">雨夜</a></div>'
    server.extra_chapters = valid_insert
    assert request(command, "toc", source=source, url=toc) == refreshed
    assert catalog_file.read_bytes() == complete_catalog

    # An installation with only a valid legacy catalog can still migrate offline.
    catalog_file.unlink()
    catalog_sidecar.unlink()
    server.toc_status = 503
    assert request(command, "toc", source=source, url=toc) == toc_reply
    migrated = catalog_file.read_bytes()
    assert not catalog_sidecar.exists()

    # Interrupted promotion of a legacy catalog must leave the old list readable.
    server.toc_status = 200
    server.extra_chapters = large_catalog
    failed = request(limited_catalog, "toc", source=source, url=toc, refresh=True)
    assert not failed["ok"], failed
    assert catalog_file.read_bytes() == migrated
    revisions = json.loads(catalog_sidecar.read_bytes())
    assert any(row["contentFingerprint"] == md5(migrated).hexdigest() for row in revisions)
    server.toc_status = 503
    assert request(command, "toc", source=source, url=toc) == toc_reply
    server.toc_status = 200
    server.extra_chapters = valid_insert
    assert request(command, "toc", source=source, url=toc, refresh=True) == refreshed

    def info(kind, url):
        response = request(command, "cache_info", kind=kind, source=source, url=url)
        assert response["ok"], response
        return response["result"]

    catalog = info("toc", toc)
    prior = info("content", large_url)
    assert catalog["state"] == prior["state"] == "current"
    assert catalog["ruleFingerprint"] == prior["ruleFingerprint"]
    assert prior["ruleVersion"] == 101 and prior["contentFingerprint"] == md5(LARGE_CHAPTER.encode()).hexdigest()
    spec["lastUpdateTime"] = 102
    changed = request(command, "import", sources=spec)
    assert changed["ok"] and changed["result"]["files"] == [source], changed
    assert info("toc", toc)["state"] == "previous"
    previous = info("content", large_url)
    assert previous["state"] == "previous" and previous["ruleVersion"] == 101 and previous["currentRuleVersion"] == 102
    assert previous["ruleFingerprint"] != previous["currentRuleFingerprint"]
    server.visits.clear()
    assert request(command, "content", source=source, url=large_url) == large
    assert request(command, "toc", source=source, url=toc) == refreshed
    assert not server.visits, server.visits

    server.large_body = LARGE_CHAPTER + "更新。"
    for _ in range(2):
        failed = request(limited, "content", source=source, url=large_url, refresh=True)
        assert not failed["ok"], failed
        assert info("content", large_url) == previous
        assert request(command, "content", source=source, url=large_url) == large
    new_body = request(command, "content", source=source, url=large_url, refresh=True)
    assert new_body["ok"] and new_body["result"]["body"] == server.large_body, new_body
    latest = info("content", large_url)
    assert latest["state"] == "current" and latest["ruleVersion"] == 102
    assert latest["contentFingerprint"] == md5(server.large_body.encode()).hexdigest()
    assert info("toc", toc)["state"] == "previous"

    # Refreshing identical bytes updates the producing rules without rewriting the payload.
    large_file = next(p for p in state.rglob("*.txt") if p.stat().st_size == len(server.large_body.encode()))
    saved_mtime = large_file.stat().st_mtime_ns
    spec["lastUpdateTime"] = 103
    assert request(command, "import", sources=spec)["ok"]
    assert request(command, "content", source=source, url=large_url, refresh=True) == new_body
    assert large_file.stat().st_mtime_ns == saved_mtime
    identical = info("content", large_url)
    assert identical["state"] == "current" and identical["ruleVersion"] == 103
    assert identical["contentFingerprint"] == latest["contentFingerprint"]

    # A failed repair must not remove the evidence that the stored body is truncated.
    partial = server.large_body[:100].encode()
    large_file.write_bytes(partial)
    server.visits.clear()
    failed = request(limited, "content", source=source, url=large_url, refresh=True)
    assert not failed["ok"], failed
    assert large_file.read_bytes() == partial
    assert large_file.with_suffix(".provenance").is_file()
    assert request(command, "content", source=source, url=large_url) == new_body
    assert server.visits["/pages/large-cache"] == 2, server.visits

    # A failed upgrade must retain a usable record for the previous legacy body.
    legacy_sidecar = large_file.with_suffix(".provenance")
    legacy_sidecar.unlink()
    server.large_body += "又一次更新。"
    failed = request(limited, "content", source=source, url=large_url, refresh=True)
    assert not failed["ok"], failed
    revised = json.loads(legacy_sidecar.read_text())
    assert any(row["contentFingerprint"] == identical["contentFingerprint"] for row in revised), revised
    assert info("content", large_url)["state"] == "unknown"
    assert request(command, "content", source=source, url=large_url) == new_body

    # A cache created before revision records can still repair legacy mojibake offline.
    legacy_sidecar.unlink()
    clean = new_body["result"]["body"].encode()
    large_file.write_bytes(clean.decode("latin-1").encode())
    visits = server.visits.copy()
    assert request(command, "content", source=source, url=large_url) == new_body
    assert large_file.read_bytes() == clean and server.visits == visits

    cached.with_suffix(".provenance").unlink()
    assert info("content", first)["state"] == "unknown"
    assert request(command, "content", source=source, url=first) == full
    assert info("content", origin + "/pages/missing")["state"] == "missing"
    return [("toc", toc, refreshed), ("content", first, full), ("content", last, tail),
            ("content", large_url, new_body)], source


def verify_json(command, origin):
    spec = make_sources(origin)[1]
    spec["ruleToc"]["nextTocUrl"] = "$.next[*]##^page:##"
    spec["ruleContent"]["nextContentUrl"] = "$.next[*]##^page:##"
    imported = request(command, "import", sources=spec)
    assert imported["ok"], imported
    source = imported["result"]["files"][0]
    toc = origin + "/pages/json-toc"
    first = origin + "/pages/json-a"
    last = origin + "/pages/json-b"
    listed = request(command, "toc", source=source, url=toc)
    assert listed["ok"], listed
    assert [(ch["name"], ch["url"]) for ch in listed["result"]] == [("上篇", first), ("下篇", last)], listed
    full = request(command, "content", source=source, url=first, next=last)
    assert full["ok"] and full["result"]["body"].split() == ["上篇开头。", "上篇结尾。"], full
    return [("toc", toc, listed), ("content", first, full)], source


def verify_mixed_rules(command, origin, server):
    spec = make_sources(origin)[0]
    spec.update(bookSourceName="XPath 目录与独立翻页规则", bookSourceUrl=origin + "/mixed")
    spec["ruleToc"].update(
        chapterList="@XPath://div[@class='chapter']",
        chapterName="@XPath:./a/text()",
        chapterUrl="@XPath:./a/@href",
        nextTocUrl="@css:a.next@href",
    )
    spec["ruleContent"].update(
        nextContentUrl=r"@XPath://a[@class='next']/@data-page##^page:raw(?=first)##",
        replaceRegex=r"##(?<=首页｜)删掉｜##（略）##(重复)\1##$1",
    )
    imported = request(command, "import", sources=spec)
    assert imported["ok"], imported
    [source] = imported["result"]["files"]
    toc, first, following = (origin + "/mixed/" + path for path in ("toc", "first", "second"))
    server.visits.clear()
    expected = None
    for version, rule in enumerate(("@css:a.next@href", "@css:a.next@data-page##^page:##"), 1):
        spec["lastUpdateTime"] = version
        spec["ruleToc"]["nextTocUrl"] = rule
        assert request(command, "import", sources=spec)["ok"]
        listed = request(command, "toc", source=source, url=toc, refresh=True)
        assert listed["ok"], listed
        assert [(ch["name"], ch["url"]) for ch in listed["result"]] == [
            ("第一章", first), ("第二章", following),
        ], (rule, listed)
        if expected is not None:
            assert listed == expected
        expected = listed
    full = request(command, "content", source=source, url=first, next=following)
    assert full["ok"] and full["result"]["body"].splitlines() == [
        "首页｜（略）第一页。重复。", "第二页。",
    ], full
    assert server.visits == {
        "/mixed/toc": 2, "/mixed/toc-2": 2, "/mixed/first": 1, "/mixed/first-tail": 1,
    }, server.visits
    return [("toc", toc, expected), ("content", first, full)], source


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-pagination-") as state:
        command = [str(args.worker.resolve()), state]
        with paged_server() as server:
            origin = f"http://127.0.0.1:{server.server_port}"
            suites = (verify(command, origin, server), verify_json(command, origin),
                      verify_mixed_rules(command, origin, server))
        for checks, source in suites:
            for op, url, expected in checks:
                assert request(command, op, source=source, url=url) == expected
    print("HTML and JSON pagination, directory refresh, interrupted prefetch, failed cache publication, rule versions, and offline reopening passed")


if __name__ == "__main__":
    main()
