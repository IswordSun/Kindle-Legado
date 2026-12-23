"""Verify whole-catalog order and title formatting across overlapping pages."""

import argparse
from http.server import ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread

from source_replay import ReplayHandler, make_routes, make_sources, request


def catalog_page(entries, next_page=None):
    rows = "".join(f'<div class="chapter"><a class="title" href="/ordered/chapter-{n}">{title}</a></div>'
                   for n, title in entries)
    if next_page:
        rows += f'<a class="next" href="{next_page}">下一页</a>'
    return rows


class OrderedToc(ReplayHandler):
    routes = {
        **make_routes(),
        "/ordered/reverse": catalog_page([(4, "末章"), (3, "第三章")], "reverse-2"),
        "/ordered/reverse-2": catalog_page([(3, "重复第三章"), (2, "第二章")], "reverse-3"),
        "/ordered/reverse-3": catalog_page([(1, "第一章")], "reverse#loop"),
        "/ordered/forward": catalog_page([(1, "第一章"), (2, "旧章名")], "forward-2"),
        "/ordered/forward-2": catalog_page([(2, "第二章"), (3, "第三章")], "forward-3"),
        "/ordered/forward-3": catalog_page([(4, "末章")], "forward#loop"),
    }

    def do_GET(self):
        self.server.calls.append(self.path)
        if self.server.failure and self.path == "/ordered/reverse-3":
            self.send_error(503)
        else:
            super().do_GET()


class ConditionalToc(ReplayHandler):
    def do_GET(self):
        body, name, validator = self.server.pages[self.path]
        requested = self.headers.get({"ETag": "If-None-Match", "Last-Modified": "If-Modified-Since"}[name])
        policy = self.server.policies.get(self.path)
        if self.path == self.server.failure:
            self.server.calls.append((self.path, requested, 503, 0))
            self.send_error(503)
            return
        unchanged = requested == validator
        payload = b"" if unchanged else body.encode()
        status = 304 if unchanged else 200
        self.server.calls.append((self.path, requested, status, len(payload)))
        self.send_response(status)
        self.send_header(name, validator)
        if policy:
            self.send_header("Cache-Control", policy)
        if status == 200:
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        if payload:
            self.wfile.write(payload)


def source_for(origin, reverse):
    spec = make_sources(origin)[0]
    variant = "reverse" if reverse else "forward"
    catalog = f"/ordered/{variant}"
    spec.update(bookSourceName=f"分页目录 {variant}", bookSourceUrl=origin + catalog)
    spec["ruleToc"] = {
        "chapterList": ("-" if reverse else "+") + "@css:div.chapter",
        "chapterName": "@css:a.title@text",
        "chapterUrl": "@css:a.title@href",
        "nextTocUrl": "@css:a.next@href",
        "formatJs": 'index + "/" + chapter.index + " " + title',
    }
    return spec, catalog


def verify(worker):
    with TemporaryDirectory(prefix="kindle-legado-toc-order-") as state, \
            ThreadingHTTPServer(("127.0.0.1", 0), OrderedToc) as server:
        server.calls = []
        server.failure = False
        origin = f"http://127.0.0.1:{server.server_port}"
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        command = [str(worker), state]
        expected = [
            ("1/0 第一章", f"{origin}/ordered/chapter-1"),
            ("2/1 第二章", f"{origin}/ordered/chapter-2"),
            ("3/2 第三章", f"{origin}/ordered/chapter-3"),
            ("4/3 末章", f"{origin}/ordered/chapter-4"),
        ]
        checked = []
        try:
            for reverse in (True, False):
                spec, path = source_for(origin, reverse)
                imported = request(command, "import", sources=spec)
                assert imported["ok"], imported
                [source] = imported["result"]["files"]
                fields = dict(source=source, url=origin + path)
                server.calls.clear()
                got = request(command, "toc", **fields)
                assert got["ok"], got
                assert [(chapter["name"], chapter["url"]) for chapter in got["result"]] == expected, (path, got)
                assert server.calls == [path, path + "-2", path + "-3"], server.calls
                checked.append((fields, got))
                if reverse:
                    server.failure = True
                    bad = request(command, "toc", **fields, refresh=True)
                    assert bad.get("errorCode") == "SOURCE_HTTP_FAILED", bad
                    assert request(command, "toc", **fields) == got
                    server.failure = False
                    spec["ruleToc"]["formatJs"] = "if (index === 1) { while (true) {} } title"
                    updated = request(command, "import", sources=spec)
                    assert updated["ok"] and updated["result"]["files"] == [source], updated
                    slow = request(command, "toc", **fields, refresh=True)
                    assert slow.get("errorCode") == "SCRIPT_TIMEOUT", slow
                    assert request(command, "toc", **fields) == got
        finally:
            server.shutdown()
            thread.join()
        for fields, reply in checked:
            assert request(command, "toc", **fields) == reply


def verify_conditional_refresh(worker):
    with TemporaryDirectory(prefix="kindle-legado-toc-refresh-") as state, \
            ThreadingHTTPServer(("127.0.0.1", 0), ConditionalToc) as server:
        origin = f"http://127.0.0.1:{server.server_port}"
        spec, first = source_for(origin, False)
        second = first + "-2"
        old_date = "Wed, 21 Oct 2015 07:28:00 GMT"
        new_date = "Thu, 22 Oct 2015 07:28:00 GMT"
        server.pages = {
            first: (catalog_page([(1, "第一章"), (2, "第二章"), (5, "第五章")], second), "ETag", '"first-v1"'),
            second: (catalog_page([(3, "第三章")]), "Last-Modified", old_date),
        }
        server.calls = []
        server.policies = {}
        server.failure = None
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        command = [str(worker), state]

        def verify_catalog(reply, expected):
            assert reply["ok"], reply
            got = [int(chapter["url"].rsplit("-", 1)[1]) for chapter in reply["result"]]
            assert got == expected, reply

        def refresh(expected_calls):
            server.calls.clear()
            reply = request(command, "toc", **fields, refresh=True)
            assert [(path, validator, status) for path, validator, status, _ in server.calls] == expected_calls, (
                server.calls, reply)
            assert all(size > 0 if status == 200 else size == 0 for _, _, status, size in server.calls), server.calls
            return reply

        try:
            imported = request(command, "import", sources=spec)
            assert imported["ok"], imported
            fields = dict(source=imported["result"]["files"][0], url=origin + first)
            full = [(first, None, 200), (second, None, 200)]
            verify_catalog(refresh(full), [1, 2, 5, 3])
            [page_cache] = list(Path(state).rglob("*.toc-pages-v1"))
            before = page_cache.read_bytes()
            verify_catalog(refresh([(first, '"first-v1"', 304), (second, old_date, 304)]), [1, 2, 5, 3])
            assert page_cache.read_bytes() == before

            server.pages[second] = (catalog_page([(3, "第三章"), (4, "第四章")]), "Last-Modified", new_date)
            append = refresh([(first, '"first-v1"', 304), (second, old_date, 200)])
            verify_catalog(append, [1, 2, 5, 3, 4])
            before = page_cache.read_bytes()
            server.pages[first] = (catalog_page([(5, "第五章"), (1, "第一章")], second), "ETag", '"first-v2"')
            server.failure = second
            failed = refresh([(first, '"first-v1"', 200)] + [(second, new_date, 503)] * 3)
            assert failed.get("errorCode") == "SOURCE_HTTP_FAILED", failed
            assert page_cache.read_bytes() == before
            assert request(command, "toc", **fields) == append

            server.failure = None
            updated = refresh([(first, '"first-v1"', 200), (second, new_date, 304)])
            verify_catalog(updated, [5, 1, 3, 4])
            assert updated["result"][0]["name"] == "1/0 第五章", updated

            server.policies[first] = "no-store"
            changed_policy = refresh([(first, '"first-v2"', 304), (first, None, 200), (second, new_date, 304)])
            assert changed_policy == updated
            assert refresh([(first, None, 200), (second, new_date, 304)]) == updated

            page_cache.write_bytes(b'{"truncated":')
            assert refresh(full) == updated
        finally:
            server.shutdown()
            thread.join()
        assert request(command, "toc", **fields) == updated


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    verify(args.worker.resolve())
    verify_conditional_refresh(args.worker.resolve())
    print("Catalog order, conditional refresh, failed refresh, and offline reuse passed")


if __name__ == "__main__":
    main()
