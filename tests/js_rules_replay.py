"""Replay bounded JavaScript rules, same-host source state, and WebView diagnostics."""

import argparse
from collections import Counter
from contextlib import suppress
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Event, Lock, Thread
from time import monotonic, sleep
from urllib.parse import parse_qs, urlsplit

from source_replay import AUTHOR, BOOK, CHAPTERS, KEYWORD, request


BRIDGE_DELAY = 12


class ScriptHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        url = urlsplit(self.path)
        _, label, *path = url.path.split("/")
        route = "/".join(path)
        with self.server.fixture_lock:
            self.server.visits[url.path] += 1
            position = self.server.visits["search-starts"]
            if route == "search" and label in ("alpha", "beta"):
                self.server.visits["search-starts"] += 1
        received = self.headers.get("Cookie", "")
        headers = {}
        status = 200
        if route == "search":
            if parse_qs(url.query) != {"q": [KEYWORD]}:
                self.send_error(400)
                return
            if self.server.check_isolation and label in ("alpha", "beta") and position > 0:
                assert self.server.first_result.wait(8), "first search did not reach its redirect target"
            self.send_response(302)
            self.send_header("Location", f"/{label}/results")
            self.send_header("Set-Cookie", f"primary_{label}={label}; Path=/")
            self.end_headers()
            return
        if route == "results":
            with self.server.fixture_lock:
                self.server.async_cookies[label] = received
            self.server.first_result.set()
            payload = {"items": [{"title": " " + BOOK + " ", "writer": AUTHOR, "url": "book"}]}
        elif route == "bridge/read":
            with self.server.fixture_lock:
                self.server.js_cookies[label] = received
            payload = {"other": received != f"owner={label}"}
        elif route == "bridge/seed":
            headers["Set-Cookie"] = f"bridge_{label}={label}; Path=/"
            payload = {"ok": True}
        elif route == "bridge/check":
            expected = [f"bridge_{label}={label}", f"owner={label}"]
            payload = {"ok": sorted(received.split("; ")) == expected}
        elif route in ("bridge/body", "ordinary-limit"):
            if route == "ordinary-limit" or label in self.server.limited_bridge_sources:
                status = 429
                headers["Retry-After"] = str(BRIDGE_DELAY)
                payload = {"body": "请求过多，这是一张错误页。"}
            else:
                payload = {"body": self.server.bridge_body}
        elif route == "bridge-chapter":
            payload = {"bridge": True}
        elif route == "book":
            payload = {"title": " " + BOOK + " ", "writer": AUTHOR, "toc": "toc"}
        elif route == "toc":
            payload = {"items": [{"title": " " + name + " ", "url": f"chapter-{i}"}
                                 for i, (name, _) in enumerate(CHAPTERS, 1)]}
        elif route.startswith("chapter-"):
            if route == "chapter-loop":
                payload = {"spin": self.server.spin, "lines": ["脚本结束后可以重试。"]}
            elif route == "chapter-memory":
                payload = {"allocate": True}
            else:
                payload = {"lines": CHAPTERS[int(route[-1]) - 1][1].splitlines()}
        else:
            self.send_error(404)
            return
        data = json.dumps(payload, ensure_ascii=False).encode()
        with suppress(BrokenPipeError, ConnectionResetError):
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            for key, value in headers.items():
                self.send_header(key, value)
            self.end_headers()
            self.wfile.write(data)

    def log_message(self, *args):
        pass


def source_spec(origin, label):
    source = f"{origin}/{label}"
    # Both clients see the script's owner. Their own server cookies stay separate.
    search = ("@js:(function(){"
              f"const owner={json.dumps(label)}, host={json.dumps(origin)};"
              "if(cookie.getCookie(host, 'owner') || cache.get('shared-key')) throw Error('script state crossed sources');"
              "cookie.setCookie(host, 'owner', owner); cache.put('shared-key', owner);"
              "if(cookie.getCookie(host, 'owner') !== owner || cache.get('shared-key') !== owner) throw Error('state lost');"
              "if(JSON.parse(java.ajax(baseUrl + '/bridge/read')).other) throw Error('HTTP cookies crossed sources');"
              "java.ajax(baseUrl + '/bridge/seed');"
              "if(!JSON.parse(java.ajax(baseUrl + '/bridge/check')).ok) throw Error('HTTP cookies were lost');"
              "return baseUrl + '/search?q=' + encodeURIComponent(key);"
              "})()")
    if label not in ("alpha", "beta"):
        search = source + "/search?q={{key}}"
    name = "@json:$.title@js:result.trim()"
    if label in ("alpha", "beta"):
        name = ("@json:$.title@js:(function(){"
                f"if(cookie.getCookie({json.dumps(origin)}, 'owner') !== {json.dumps(label)} "
                f"|| cache.get('shared-key') !== {json.dumps(label)}) throw Error('state lost between stages');"
                "return result.trim();})()")
    spec = {
        "bookSourceName": label, "bookSourceUrl": source, "bookSourceType": 0, "searchUrl": search,
        "ruleSearch": {"bookList": "$.items[*]", "name": name,
                       "author": "$.writer", "bookUrl": "$.url"},
        "ruleBookInfo": {"name": "@js:JSON.parse(result).title.trim()", "author": "$.writer", "tocUrl": "$.toc"},
        "ruleToc": {"chapterList": "$.items[*]", "chapterName": "@json:$.title@js:result.trim()", "chapterUrl": "$.url"},
        "ruleContent": {"content": "@js:(function(){ const value=JSON.parse(result); if(value.spin){while(true){}}; "
                                   "if(value.allocate){try {return 'x'.repeat(20*1024*1024).length.toString();} "
                                   "catch(error){return '脚本堆分配受限。';}} "
                                   "return value.lines.map(line => line.trim()).join('\\n'); })()"},
    }
    if label == "loop-search":
        spec["searchUrl"] += ',{"webView":"false"}'
        spec["ruleSearch"]["name"] = "@js:while(true){}"
    if label == "webview":
        spec["searchUrl"] += ',{"webView":true}'
    return spec


def init_fixture(server):
    server.fixture_lock = Lock()
    server.visits = Counter()
    server.first_result = Event()
    server.async_cookies = {}
    server.js_cookies = {}
    server.check_isolation = False
    server.spin = True
    server.limited_bridge_sources = set()
    server.bridge_body = "原本已经缓存的正文。"


def verify(command, origin, server):
    def call(op, **fields):
        value = request(command, op, **fields)
        assert value["ok"], (op, value)
        return value["result"]

    labels = ("alpha", "beta", "webview", "loop-search")
    call("import", sources=[source_spec(origin, label) for label in labels])
    rows = {row["name"]: row for row in call("sources")}
    sources = {name: row["source"] for name, row in rows.items()}
    assert {"search", "bookInfo", "toc", "content", "searchWebView"} <= set(rows["webview"]["capabilities"])
    assert all("searchWebView" not in rows[label]["capabilities"] for label in ("alpha", "beta", "loop-search"))
    assert not server.visits
    alpha = sources["alpha"]
    query = {"key": KEYWORD, "page": 1}
    [row] = call("search", source=alpha, **query)
    assert (row["name"], row["author"], row["bookUrl"]) == (BOOK, AUTHOR, origin + "/alpha/book"), row
    detail = call("detail", source=alpha, url=row["bookUrl"])
    assert (detail["name"], detail["author"], detail["tocUrl"]) == (BOOK, AUTHOR, origin + "/alpha/toc"), detail
    toc = call("toc", source=alpha, url=detail["tocUrl"])
    assert [(child["name"], child["url"]) for child in toc] == [
        (name, origin + f"/alpha/chapter-{i}") for i, (name, _) in enumerate(CHAPTERS, 1)]
    for chapter, (_, body) in zip(toc, CHAPTERS, strict=True):
        assert call("content", source=alpha, url=chapter["url"]) == {"body": body}

    assert request(command, "search", source=sources["webview"], **query)["errorCode"] == "WEBVIEW_REQUIRED"
    assert not server.visits["/webview/search"]
    flagged = origin + '/alpha/web-only,{"webView":true}'
    assert request(command, "content", source=alpha, url=flagged)["errorCode"] == "WEBVIEW_REQUIRED"
    assert not server.visits["/alpha/web-only"]
    assert call("content", source=alpha, url=origin + "/alpha/chapter-memory") == {"body": "脚本堆分配受限。"}
    timeout = origin + "/alpha/chapter-loop"
    started = monotonic()
    slow = request(command, "content", source=alpha, url=timeout, cache_only=True)
    assert not slow["ok"] and slow["errorCode"] == "SCRIPT_TIMEOUT", slow
    assert monotonic() - started < 8, slow
    assert server.visits["/alpha/chapter-loop"] == 1
    server.spin = False
    assert call("content", source=alpha, url=timeout) == {"body": "脚本结束后可以重试。"}
    assert server.visits["/alpha/chapter-loop"] == 2, "a timed-out chapter was cached"

    server.first_result.clear()
    server.visits["search-starts"] = 0
    server.check_isolation = True
    summary = call("search_sources", **query)
    assert summary["successful"] == 2 and summary["jsTimedOut"] == 1 and summary["webViewRequired"] == 1, summary
    assert {book["source"] for book in summary["books"]} == {sources["alpha"], sources["beta"]}, summary
    for label in ("alpha", "beta"):
        assert server.js_cookies[label] == f"owner={label}", server.js_cookies
        expected = [f"owner={label}", f"primary_{label}={label}"]
        assert sorted(server.async_cookies[label].split("; ")) == expected, server.async_cookies
    return alpha, detail["tocUrl"], toc


def verify_bridge_backoff(command, origin, server):
    server.check_isolation = False
    book, url, ordinary, peer = labels = ("bridge-book", "bridge-url", "bridge-ordinary", "bridge-peer")
    specs = [source_spec(origin, label) for label in labels]
    specs[0]["ruleContent"]["content"] = (
        "@js:(function(){"
        "try {return JSON.parse(java.ajax(baseUrl.slice(0,baseUrl.lastIndexOf('/')) + '/bridge/body')).body;}"
        "catch(error) {return '脚本的备用文本。';}})()"
    )
    for spec in specs[1:3]:
        spec["searchUrl"] = (
            "@js:(function(){java.ajax(baseUrl + '/bridge/body');"
            "return baseUrl + '/search?q=' + encodeURIComponent(key);})()"
        )
    imported = request(command, "import", sources=specs)
    sources = dict(zip(labels, imported["result"]["files"], strict=True))
    search = {"key": KEYWORD, "page": 1}
    chapter = {"source": sources[book], "url": f"{origin}/{book}/bridge-chapter"}
    toc = {"source": sources[book], "url": f"{origin}/{book}/toc"}
    catalog = request(command, "toc", **toc)
    original = request(command, "content", **chapter)
    assert catalog["ok"] and original == {"ok": True, "result": {"body": server.bridge_body}}, original

    def limited(operation, **fields):
        result = request(command, operation, **fields)
        assert result.get("errorCode") == "RATE_LIMITED" and not result["ok"], result
        assert 0 < result["retryAfterSeconds"] <= BRIDGE_DELAY, result

    server.limited_bridge_sources.update((book, url))
    limited("content", **chapter, refresh=True)
    deadline = monotonic() + BRIDGE_DELAY
    visits = server.visits.copy()
    assert request(command, "content", **chapter) == original
    assert request(command, "toc", **toc) == catalog
    limited("toc", **toc, refresh=True)
    limited("search", source=sources[book], **search)
    assert server.visits == visits, server.visits
    limited("search", source=sources[url], **search)
    assert server.visits[f"/{url}/bridge/body"] == 1 and not server.visits[f"/{url}/search"]
    limited("detail", source=sources[ordinary], url=f"{origin}/{ordinary}/ordinary-limit")
    limited("search", source=sources[ordinary], **search)
    assert not server.visits[f"/{ordinary}/bridge/body"] and not server.visits[f"/{ordinary}/search"]
    assert request(command, "search", source=sources[peer], **search)["ok"]

    server.limited_bridge_sources.clear()
    server.bridge_body = "退避期结束后读到的新版正文。"
    sleep(max(0, deadline - monotonic()))
    give_up = monotonic() + 12
    while True:
        visits = server.visits.copy()
        refreshed = request(command, "content", **chapter, refresh=True)
        if refreshed["ok"]:
            break
        assert refreshed["errorCode"] == "RATE_LIMITED" and server.visits == visits, refreshed
        assert monotonic() < give_up, refreshed
        sleep(.35)
    assert refreshed["result"]["body"] == server.bridge_body, refreshed
    assert server.visits[f"/{book}/bridge/body"] == 3, server.visits
    return chapter, refreshed


def verify_browser_rules(command, origin, server):
    def import_source(spec):
        reply = request(command, "import", sources=spec)
        assert reply["ok"], reply
        [source] = reply["result"]["files"]
        return source

    def expect_webview(reply):
        assert not reply["ok"] and reply["errorCode"] == "WEBVIEW_REQUIRED", reply

    for passed, (section, field) in enumerate((
        ("ruleSearch", "name"), ("ruleBookInfo", "name"),
        ("ruleToc", "nextTocUrl"), ("ruleContent", "nextContentUrl"),
    )):
        spec = source_spec(origin, f"browser-rule-{passed}")
        spec[section][field] = "$.title@WeBjS:document.title"
        source = import_source(spec)
        result = request(command, "test_source", source=source, key=KEYWORD)
        assert result["ok"] and result["result"]["passed"] == passed, result
        assert result["result"]["failure"] == "WEBVIEW_REQUIRED", result

    label = "browser-refresh"
    spec = source_spec(origin, label)
    spec["ruleContent"]["content"] = (
        '@js:(function(){const text = "@webjs:literal only";'
        r"return JSON.parse(result).lines.join('\n');})()"
    )
    source = import_source(spec)
    chapter = {"source": source, "url": f"{origin}/{label}/chapter-1"}
    toc = {"source": source, "url": f"{origin}/{label}/toc"}
    original = request(command, "content", **chapter)
    catalog = request(command, "toc", **toc)
    assert original == {"ok": True, "result": {"body": CHAPTERS[0][1]}}, original
    assert catalog["ok"], catalog

    browser = json.dumps(f"{origin}/{label}/browser-only")
    for scripted_call in (
        "java.webView(null, " + browser + ", 'document.title')",
        "java.startBrowserAwait(" + browser + ", '网页')",
        "java.ajax(" + browser + " + ',{\"webView\":true}')",
    ):
        spec["ruleContent"]["content"] = (
            "@js:(function(){try {" + scripted_call + ";} catch(error){}"
            "return '网页没有完成时的占位正文。';})()"
        )
        assert import_source(spec) == source
        expect_webview(request(command, "content", **chapter, refresh=True))
        missing = dict(chapter, url=f"{origin}/{label}/chapter-2")
        expect_webview(request(command, "content", **missing, cache_only=True))
        assert request(command, "content", **chapter) == original
        assert request(command, "toc", **toc) == catalog
        assert not server.visits[f"/{label}/browser-only"], server.visits

    spec["ruleToc"]["nextTocUrl"] = "@webjs:document.title"
    assert import_source(spec) == source
    expect_webview(request(command, "toc", **toc, refresh=True))
    assert request(command, "toc", **toc) == catalog
    return chapter, original, toc, catalog


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-js-rules-") as state:
        command = [str(args.worker.resolve()), state]
        with ThreadingHTTPServer(("127.0.0.1", 0), ScriptHandler) as server:
            init_fixture(server)
            thread = Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                origin = f"http://127.0.0.1:{server.server_port}"
                source, toc_url, toc = verify(command, origin, server)
                bridge_chapter, bridge_body = verify_bridge_backoff(command, origin, server)
                browser_chapter, browser_body, browser_toc, browser_catalog = verify_browser_rules(command, origin, server)
            finally:
                server.shutdown()
                thread.join()
        assert request(command, "toc", source=source, url=toc_url)["result"] == toc
        for chapter, (_, body) in zip(toc, CHAPTERS, strict=True):
            assert request(command, "content", source=source, url=chapter["url"])["result"] == {"body": body}
        assert request(command, "content", **bridge_chapter) == bridge_body
        assert request(command, "content", **browser_chapter) == browser_body
        assert request(command, "toc", **browser_toc) == browser_catalog
    print("JavaScript rules, WebView stage diagnostics, cookie isolation, timeout, HTTP 429 backoff and offline cache passed")


if __name__ == "__main__":
    main()
