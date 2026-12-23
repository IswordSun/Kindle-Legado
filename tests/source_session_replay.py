"""Replay a source's HTTP session across fresh worker processes."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from http.cookies import SimpleCookie
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import re
from tempfile import TemporaryDirectory
from threading import Barrier, Thread
from urllib.parse import urlsplit

from source_replay import request


class Pages(BaseHTTPRequestHandler):
    def do_GET(self):
        path = urlsplit(self.path).path
        _, source, *parts = path.split("/")
        action = "/".join(parts)
        headers = []
        status = 200
        cookies = SimpleCookie()
        cookies.load(self.headers.get("Cookie", ""))
        payload = {"title": "会话书源", "cookies": {key: item.value for key, item in cookies.items()}}
        if action == "search":
            status = 302
            headers.append(("Location", f"/{source}/results"))
            headers += [
                ("Set-Cookie", f"session={source}; Path=/; HttpOnly"),
                ("Set-Cookie", f"only_books={source}; Path=/{source}/book"),
                ("Set-Cookie", "foreign=discard; Domain=example.org; Path=/"),
            ]
        elif action == "results":
            assert cookies["session"].value == source
            payload = {"items": [{"title": "会话书源", "url": f"/{source}/book"}]}
        elif action == "direct-search":
            status = 302
            headers.append(("Location", "book"))
        elif source == "direct" and action == "book":
            self.server.direct_visits += 1
            payload["edition"] = f"详情 {self.server.direct_visits}"
            payload["toc"] = "catalog"
        elif action == "bridge/seed":
            headers.append(("Set-Cookie", f"bridge={source}; Path=/; Max-Age=120"))
        elif action in ("parallel/first", "parallel/second"):
            self.server.parallel.wait(timeout=8)
            headers.append(("Set-Cookie", f"{parts[-1]}=saved; Path=/"))
        elif action == "expire":
            headers.append(("Set-Cookie", "session=; Path=/; Max-Age=0"))
        data = json.dumps(payload, ensure_ascii=False).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        for name, value in headers:
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *_):
        pass


@contextmanager
def replay(handler=Pages):
    with ThreadingHTTPServer(("127.0.0.1", 0), handler) as http:
        http.parallel = Barrier(2)
        http.direct_visits = 0
        thread = Thread(target=http.serve_forever, daemon=True)
        thread.start()
        try:
            yield http.server_port
        finally:
            http.shutdown()
            thread.join()


def sources(origin):
    def spec(label):
        base = f"{origin}/{label}"
        source = {
            "bookSourceName": label,
            "bookSourceUrl": base,
            "bookSourceType": 0,
            "searchUrl": f"@js:(java.ajax({json.dumps(base + '/bridge/seed')}), {json.dumps(base + '/search')})",
            "ruleSearch": {"bookList": "$.items", "name": "$.title", "bookUrl": "$.url"},
            "ruleBookInfo": {
                "name": "$.title",
                "intro": "@js:JSON.stringify({page: JSON.parse(result).cookies, bridge: "
                         f"JSON.parse(java.ajax({json.dumps(base + '/bridge/read')})).cookies}})",
            },
        }
        if label == "beta":
            source["enabledCookieJar"] = False
        return source
    return [spec("alpha"), spec("beta")]


def check(call, origin):
    alpha, beta = call("import", sources=sources(origin))["files"]

    def detail(source, route, host=origin):
        result = call("detail", source=source, url=f"{host}/{route}")
        return json.loads(result["intro"])

    assert call("search", source=alpha, key="会话", page=1)
    saved = detail(alpha, "alpha/book")
    assert saved == {"page": {"session": "alpha", "only_books": "alpha"}, "bridge": {"bridge": "alpha"}}, saved
    assert detail(alpha, "alpha/sibling") == {"page": {"session": "alpha"}, "bridge": {"bridge": "alpha"}}
    assert detail(beta, "beta/book") == {"page": {}, "bridge": {}}
    assert call("search", source=beta, key="会话", page=1)
    assert detail(beta, "beta/book") == {"page": {}, "bridge": {}}
    assert detail(alpha, "alpha/book", origin.replace("127.0.0.1", "localhost"))["page"] == {}

    with ThreadPoolExecutor(max_workers=2) as pool:
        results = [pool.submit(detail, alpha, f"alpha/parallel/{name}") for name in ("first", "second")]
        for result in results:
            result.result()
    merged = detail(alpha, "alpha/book")["page"]
    assert merged == {"session": "alpha", "only_books": "alpha", "first": "saved", "second": "saved"}, merged
    detail(alpha, "alpha/expire")
    expired = detail(alpha, "alpha/book")["page"]
    assert expired == {"only_books": "alpha", "first": "saved", "second": "saved"}, expired
    return alpha


def check_search_detail(call, origin, directory):
    url = f"{origin}/direct/book"
    spec = {
        "bookSourceName": "直达详情",
        "bookSourceUrl": f"{origin}/direct",
        "bookUrlPattern": re.escape(url),
        "searchUrl": f"{origin}/direct/direct-search",
        "ruleBookInfo": {"name": "$.title", "intro": "$.edition", "tocUrl": "$.toc"},
    }
    source, = call("import", sources=spec)["files"]

    def search(op, **fields):
        result = call(op, source=source, key="会话", page=1, **fields)
        [hit] = result["books"] if op == "search_sources" else result
        assert hit["bookUrl"] == url

    def detail(**fields):
        result = call("detail", source=source, url=url, **fields)
        assert result["tocUrl"] == f"{origin}/direct/catalog"
        return result["intro"]

    search("search_sources")
    assert detail(from_search=True) == "详情 1"
    assert detail(from_search=True) == "详情 1"
    assert detail() == "详情 2"
    assert detail(from_search=True, session=directory / "new-session") == "详情 3"
    search("search")
    assert detail(from_search=True) == "详情 4"

    spec["bookSourceName"] += "（新版）"
    assert call("import", sources=spec)["files"] == [source]
    assert detail(from_search=True) == "详情 5"
    search("search")
    [snapshot] = (directory / "session").glob("search-detail-*.json")
    assert snapshot.stat().st_mode & 0o777 == 0o600
    data = json.loads(snapshot.read_text())
    data["saved"] -= 301
    snapshot.write_text(json.dumps(data))
    assert detail(from_search=True) == "详情 7"
    assert not list((directory / "library").rglob("search-detail-*.json"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-source-session-") as tmp, replay() as port:
        root = Path(tmp)
        origin = f"http://127.0.0.1:{port}"

        def call(op, *, session=root / "session", **fields):
            command = ["env", f"KL_SOURCE_SESSION={session}", str(args.worker.resolve()), str(root / "library")]
            result = request(command, op, **fields)
            assert result["ok"], (op, result)
            return result["result"]

        source = check(call, origin)
        assert not list((root / "library").rglob("page-*.json"))
        assert not list((root / "library").rglob("javascript-*.json"))
        jars = list((root / "session").glob("*.json"))
        assert len(jars) == 2 and all(path.stat().st_mode & 0o777 == 0o600 for path in jars), jars
        restarted = call("detail", source=source, url=f"{origin}/alpha/book", session=root / "new-session")
        assert json.loads(restarted["intro"]) == {"page": {}, "bridge": {}}, restarted
        check_search_detail(call, origin, root)
        print("HTTP sessions, JS isolation, host/path matching, concurrent updates, expiry and restart passed")
        print("Redirected search detail reused, explicit refresh, source update, expiry and restart checked")


if __name__ == "__main__":
    main()
