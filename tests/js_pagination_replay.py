"""Verify JavaScript page links, chapter boundaries, and atomic offline caches."""

import argparse
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread

from source_replay import ReplayHandler, make_routes, make_sources, request


class JsPages(ReplayHandler):
    routes = {
        **make_routes(),
        "/js-pages/toc": {"items": [{"title": "第一章", "url": "one"}], "more": ["toc?cursor=2"]},
        "/js-pages/toc?cursor=2": {"items": [{"title": "第二章", "url": "two"}], "more": ["toc#return"]},
        "/js-pages/one": ('<article data-stage="value@js:literal">本章开头。</article>'
                          '<meta name="pages" content="one?part=2|two">'),
        "/js-pages/one?part=2": ('<article data-stage="value@js:literal">本章结尾。</article>'
                                 '<meta name="pages" content="one#return">'),
        "/js-pages/two": "<article>另一章的正文。</article>",
        "/js-pages/text": {"chapter": {"body": "接口提供的正文。"}},
    }

    def do_GET(self):
        self.server.calls.append(self.path)
        if "?" not in self.path or self.path not in self.routes:
            super().do_GET()
            return
        data = self.routes[self.path]
        content_type, text = ("text/html", data) if isinstance(data, str) else (
            "application/json", json.dumps(data, ensure_ascii=False)
        )
        payload = text.encode()
        self.send_response(200)
        self.send_header("Content-Type", f"{content_type}; charset=utf-8")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


def source_rule(origin, direct):
    config = make_sources(origin)[1]
    config.update(bookSourceName="脚本分页", bookSourceUrl=origin + "/js-pages",
                  jsLib='function pageLinks(text) { return JSON.parse(text).more || []; }')
    config["ruleToc"]["nextTocUrl"] = (
        "@js:pageLinks(result)" if direct else "$.more[*]@js:result.join('\\n')"
    )
    config["ruleContent"] = {
        "content": "@css:article@text",
        "nextContentUrl": '''<js>
            var links = /name="pages" content="([^"]+)"/.exec(result);
            links ? links[1].split("|") : null;
        </js>''',
    }
    return config


def verify_content_chain(command, origin, server, ask, fields, previous):
    config = source_rule(origin, direct=True)

    def update(rule):
        config["ruleContent"]["content"] = rule
        assert ask("import", sources=config)["files"] == [fields["source"]]
        server.calls.clear()

    for rule, expected in (
        ('@css:article[data-stage="value@js:literal"]@text##本章##当页@js:result.replace("当页", "处理后")',
         "处理后开头。\n处理后结尾。"),
        ('@xpath://article/text()<JS>\'<b class="segment">\' + result + \'</b>\'</JS>'
         '@css:b.segment@text<js>result.replace("。", "！")</js>', "本章开头！\n本章结尾！"),
        ('@css:article@text<js>result + "待删"</js>##待删', previous["body"]),
    ):
        update(rule)
        body = ask("content", refresh=True, **fields)["body"]
        assert body == expected, (rule, body, expected)
        assert server.calls == ["/js-pages/one", "/js-pages/one?part=2"], server.calls
    update('@json:$.chapter.body@JS:result.replace("接口", "数据接口")')
    assert ask("content", source=fields["source"], url=origin + "/js-pages/text")["body"] == "数据接口提供的正文。"

    update('@css:article@text@js:if (baseUrl.includes("part=2")) throw Error("parse failed"); result')
    failed = request(command, "content", refresh=True, **fields)
    assert failed.get("errorCode") == "SOURCE_SCRIPT_FAILED", failed
    assert server.calls == ["/js-pages/one", "/js-pages/one?part=2"], server.calls
    assert ask("content", **fields) == previous

    update('@css:article@text@js:if (baseUrl.includes("part=2")) while (true) {} result')
    timed_out = request(command, "content", refresh=True, **fields)
    assert timed_out.get("errorCode") == "SCRIPT_TIMEOUT", timed_out
    assert server.calls == ["/js-pages/one", "/js-pages/one?part=2"], server.calls
    assert ask("content", **fields) == previous


def verify(command, origin, server):
    def ask(op, **fields):
        reply = request(command, op, **fields)
        assert reply["ok"], (op, reply)
        return reply["result"]

    first, second = (origin + "/js-pages/" + slug for slug in ("one", "two"))
    toc_url = origin + "/js-pages/toc"
    source, = ask("import", sources=source_rule(origin, direct=True))["files"]
    toc_fields = dict(source=source, url=toc_url)
    content_fields = dict(source=source, url=first, next=second)

    toc = ask("toc", **toc_fields)
    assert [(row["name"], row["url"]) for row in toc] == [("第一章", first), ("第二章", second)], toc
    assert server.calls == ["/js-pages/toc", "/js-pages/toc?cursor=2"], server.calls
    server.calls.clear()
    first_chapter = ask("content", **content_fields)
    second_chapter = ask("content", source=source, url=second)
    assert first_chapter["body"] == "本章开头。\n本章结尾。", first_chapter
    assert second_chapter["body"] == "另一章的正文。", second_chapter
    assert server.calls == ["/js-pages/one", "/js-pages/one?part=2", "/js-pages/two"], server.calls

    verify_content_chain(command, origin, server, ask, content_fields, first_chapter)

    # Also pass the JSONPath-selected array to a script and return links as text.
    chained = source_rule(origin, direct=False)
    assert ask("import", sources=chained)["files"] == [source]
    assert ask("toc", **toc_fields, refresh=True) == toc

    for field in ("nextTocUrl", "nextContentUrl"):
        operation, rules, inputs, prior = (
            ("toc", "ruleToc", toc_fields, toc) if field == "nextTocUrl" else
            ("content", "ruleContent", content_fields, first_chapter)
        )
        late_failure = (
            "@js:if (baseUrl.includes('cursor=2')) throw new Error('invalid cursor'); pageLinks(result)"
            if field == "nextTocUrl" else
            "@js:if (baseUrl.includes('part=2')) throw new Error('invalid cursor'); ['one?part=2']"
        )
        for script, expected in [
            (late_failure, "SOURCE_PARSE_FAILED"),
            ("@js:['one?part=2', {url:'wrong return type'}]", "SOURCE_PARSE_FAILED"),
            ("@js:while (true) {}", "SCRIPT_TIMEOUT"),
        ]:
            invalid = source_rule(origin, direct=True)
            invalid[rules][field] = script
            assert ask("import", sources=invalid)["files"] == [source]
            server.calls.clear()
            failure = request(command, operation, **inputs, refresh=True)
            assert failure.get("errorCode") == expected, (field, failure)
            assert len(server.calls) == (2 if script == late_failure else 1), server.calls
            assert ask(operation, **inputs) == prior
    return toc_fields, toc, content_fields, first_chapter


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="legado-js-next-") as state:
        command = [str(args.worker.resolve()), state]
        with ThreadingHTTPServer(("127.0.0.1", 0), JsPages) as server:
            server.calls = []
            origin = f"http://127.0.0.1:{server.server_port}"
            thread = Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                toc_fields, toc, content_fields, chapter = verify(command, origin, server)
            finally:
                server.shutdown()
                thread.join()
        assert request(command, "toc", **toc_fields) == {"ok": True, "result": toc}
        assert request(command, "content", **content_fields) == {"ok": True, "result": chapter}
    print("JavaScript links, chapter rule chains, error and timeout rollback, and offline caching passed")


if __name__ == "__main__":
    main()
