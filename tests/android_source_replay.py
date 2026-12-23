"""Compare the Kindle worker against an installed Android Legado test build."""

import argparse
import base64
from difflib import unified_diff
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import urlsplit

from rule_variants_replay import CONTENT_RULES, RuleHandler, spec_for
from source_replay import CHAPTERS, KEYWORD, ReplayHandler, make_routes, make_sources, request


HERE = Path(__file__).resolve().parent
ANDROID_TEST = "io.legado.app.model.webBook.KindleReplayComparisonTest"
ANDROID_RUNNER = "com.legado.app.debug.test/androidx.test.runner.AndroidJUnitRunner"
LEGACY_RULES = ("legacy", "xpath", "gbk")
PHASES = ("search", "detail", "toc", "chapters")
SCRIPT_CONTENT = {
    "js-after-css": (0, "@css:article@html@js:result.replace(/雾/g, '薄雾')"),
    "js-after-xpath": (0, "@XPath://article@js:result.replace(/雾/g, '薄雾')"),
    "js-after-jsonpath": (1, "@json:$.body@js:result.replace(/雾/g, '薄雾')"),
}
DETAIL_PATTERN_CASES = ("detail-pattern-redirect", "detail-pattern-list")


def explicit_xpath(origin):
    source = spec_for(origin, "xpath")
    source["bookSourceName"] = "xpath-explicit"
    source["bookSourceUrl"] += "-explicit"
    source["searchUrl"] = source["searchUrl"].replace("/xpath/search", "/xpath-explicit/search")
    for area, list_field in (("ruleSearch", "bookList"), ("ruleToc", "chapterList")):
        for field, rule in source[area].items():
            if field != list_field:
                source[area][field] = "@XPath:./" + rule
    return source


def alternate_sources(origin):
    html, json_source = make_sources(origin)
    html["ruleToc"]["nextTocUrl"] = "@css:.next@href"
    html["ruleContent"]["nextContentUrl"] = "@css:.next@href"
    json_source["ruleToc"]["nextTocUrl"] = "$.next"
    json_source["ruleContent"]["nextContentUrl"] = "$.next"
    script = make_sources(origin)[1]
    script["ruleSearch"]["name"] = "@json:$.title@js:result.trim()"
    script["ruleBookInfo"]["name"] = "@js:JSON.parse(result).title.trim()"
    script["ruleToc"]["chapterName"] = "@json:$.title@js:result.trim()"
    script["ruleContent"]["content"] = "@js:JSON.parse(result).body.trim()"
    for source, label, kind in ((html, "html-pages", "html"), (json_source, "json-pages", "json"), (script, "js", "json")):
        source["bookSourceName"] = label
        source["bookSourceUrl"] = f"{origin}/{label}"
        source["searchUrl"] = source["searchUrl"].replace(f"/{kind}/search", f"/{label}/search")
        yield source


def restricted_sources(origin):
    empty = make_sources(origin)[1]
    limited = make_sources(origin)[0]
    webview = make_sources(origin)[0]
    limited["ruleContent"]["nextContentUrl"] = "@css:.next@href"
    for source, label, kind in ((empty, "json-empty", "json"), (limited, "limited-pages", "html"), (webview, "webview", "html")):
        source["bookSourceName"] = label
        source["bookSourceUrl"] = f"{origin}/{label}"
        source["searchUrl"] = source["searchUrl"].replace(f"/{kind}/search", f"/{label}/search")
        if label == "webview":
            source["searchUrl"] += ',{"webView":true}'
        yield source


def detail_pattern_sources(origin):
    redirect, listing = DETAIL_PATTERN_CASES
    for label, target in ((redirect, "book"), (listing, "search")):
        source = make_sources(origin)[0]
        source.update(bookSourceName=label, bookSourceUrl=f"{origin}/{label}")
        source["searchUrl"] = source["searchUrl"].replace("/html/search", f"/{label}/search")
        prefix = re.escape(source["bookSourceUrl"])
        source["bookUrlPattern"] = f"{prefix}|{prefix}/{target}"
        yield source


def script_sources(origin):
    for label, (kind, rule) in SCRIPT_CONTENT.items():
        source = make_sources(origin)[kind]
        fixture = "html" if kind == 0 else "json"
        source.update(bookSourceName=label, bookSourceUrl=f"{origin}/{label}")
        source["searchUrl"] = source["searchUrl"].replace(f"/{fixture}/search", f"/{label}/search")
        source["ruleContent"]["content"] = rule
        yield source

    def stateful_source(label, intro, content, **toc):
        source = make_sources(origin)[1]
        source.update(bookSourceName=label, bookSourceUrl=f"{origin}/{label}")
        source["searchUrl"] = source["searchUrl"].replace("/json/search", f"/{label}/search")
        source["ruleBookInfo"]["intro"] = intro
        source["ruleToc"].update(toc)
        source["ruleContent"]["content"] = content
        return source

    yield stateful_source(
        "js-source-variables",
        "@js:source.put('test-title', JSON.parse(result).title); '简介'",
        "@js:source.get('test-title') + '：' + JSON.parse(result).body",
    )
    yield stateful_source(
        "js-book-chapter-variables",
        "@js:book.putVariable('test-writer', JSON.parse(result).writer); '简介'",
        "@js:book.getVariable('test-writer') + '·' + chapter.getVariable('test-title') + '：' + JSON.parse(result).body",
        formatJs="chapter.putVariable('test-title', title); title + '（试读）';",
    )


def routes():
    fixtures = make_routes()
    aliases = [("html", "html-pages"), ("json", "json-pages"), ("json", "js"),
               ("json", "json-empty"), ("html", "limited-pages"), ("html", "webview"),
               ("json", "js-source-variables"), ("json", "js-book-chapter-variables")]
    aliases.extend(("json" if kind else "html", label) for label, (kind, _) in SCRIPT_CONTENT.items())
    aliases.extend(("html", label) for label in DETAIL_PATTERN_CASES)
    for mode, label in aliases:
        for route in ("search", "book", "toc", "chapter-1", "chapter-2"):
            fixtures[f"/{label}/{route}"] = fixtures[f"/{mode}/{route}"]
    for i, (title, text) in enumerate(CHAPTERS, 1):
        first, last = text.splitlines()
        chapter_row = f'<div class="chapter"><a class="title" href="chapter-{i}">{title}</a></div>'
        next_toc = '<a class="next" href="toc-2">下一页</a>' if i == 1 else ""
        toc = "toc" if i == 1 else "toc-2"
        fixtures[f"/html-pages/{toc}"] = chapter_row + next_toc
        fixtures[f"/html-pages/chapter-{i}"] = f'<article>{first}</article><a class="next" href="page-{i}">下一页</a>'
        fixtures[f"/html-pages/page-{i}"] = f"<article>{last}</article>"
        fixtures[f"/json-pages/{toc}"] = {"items": [{"title": title, "url": f"chapter-{i}"}], "next": "toc-2" if i == 1 else ""}
        fixtures[f"/json-pages/chapter-{i}"] = {"body": first, "next": f"page-{i}"}
        fixtures[f"/json-pages/page-{i}"] = {"body": last}
    fixtures["/json-empty/chapter-2"] = {"body": ""}
    fixtures["/limited-pages/chapter-1"] = '<article>限流前的第一段。</article><a class="next" href="page-1">下一页</a>'
    fixtures["/detail-pattern-redirect/book"] += '<div class="result"><a class="name" href="related">相关书籍</a></div>'
    fixtures["/detail-pattern-list/search"] += '<h1>检索结果</h1>'
    return fixtures


class TraceReplay(ReplayHandler):
    routes = routes()

    def do_GET(self):
        self.server.requests.append(self.path)
        path = urlsplit(self.path).path
        if path == "/detail-pattern-redirect/search":
            self.send_response(302)
            self.send_header("Location", "book")
            self.end_headers()
        elif path == "/limited-pages/page-1":
            self.send_error(429, "fixture rate limit")
        elif path.split("/", 2)[1] in (*LEGACY_RULES, "xpath-explicit", *CONTENT_RULES):
            RuleHandler.do_GET(self)
        else:
            super().do_GET()


def kindle(worker, state, sources):
    def ask(op, **fields):
        response = request(["env", f"KL_SOURCE_CACHE={state / 'script-cache'}",
                            f"KL_SOURCE_SESSION={state / 'source-session'}",
                            str(worker), str(state)], op, **fields)
        if not response["ok"]:
            raise RuntimeError(f"{op}: {response}")
        return response["result"]

    for source in sources:
        row = {"source": source["bookSourceName"]}
        try:
            key, = ask("import", sources=source)["files"]
            hit, = ask("search", source=key, key=KEYWORD, page=1)
            row["search"] = dict(name=hit["name"], author=hit["author"], url=hit["bookUrl"])
            book = ask("detail", source=key, url=hit["bookUrl"], from_search=True)
            row["detail"] = dict(name=book["name"], author=book["author"], url=book["bookUrl"], toc=book["tocUrl"])
            toc = [
                {"title": item["name"], "url": item["url"]}
                for item in ask("toc", source=key, url=book["tocUrl"], book_url=book["bookUrl"])
            ]
            row["toc"] = toc
            chapters = []
            for index, chapter in enumerate(toc):
                following = toc[index + 1] if index + 1 < len(toc) else toc[0]
                body = ask("content", source=key, url=chapter["url"], next=following["url"],
                           book_url=book["bookUrl"], toc_url=book["tocUrl"])["body"]
                chapters.append({**chapter, "paragraphs": [line.strip() for line in body.splitlines() if line.strip()]})
            row["chapters"] = chapters
        except (RuntimeError, ValueError) as error:
            row["error"] = str(error)
        yield row


def field_results(kindle_rows, android_rows):
    android_by_source = {row["source"]: row for row in android_rows}
    fields = {}
    for kindle_row in kindle_rows:
        source = kindle_row["source"]
        android_row = android_by_source.get(source, {})
        fields[source] = statuses = {}
        for field in PHASES:
            if field in kindle_row and field in android_row:
                statuses[field] = "matched" if kindle_row[field] == android_row[field] else "differs"
            elif field in kindle_row:
                statuses[field] = "kindle_only"
            elif field in android_row:
                statuses[field] = "android_only"
            else:
                statuses[field] = "unavailable"
    return fields


def compatibility_matrix(report):
    kindle_rows, android_rows = report["kindle"], report["android"]
    prefixes = report["requestPrefixes"]
    names = list(prefixes)
    if not report["instrumentation"] or any([row["source"] for row in rows] != names
                                            for rows in (kindle_rows, android_rows)):
        raise ValueError("Android instrumentation failed or omitted cases")
    names_by_path = {prefix: name for name, prefix in prefixes.items()}
    if len(names_by_path) != len(names):
        raise ValueError("replay case URLs must have unique prefixes")

    def requests_by_source(requests):
        grouped = {name: [] for name in names}
        for request_path in requests:
            path = urlsplit(request_path).path
            if path == "/favicon.ico":  # Android WebView can request its own icon.
                continue
            prefix = "/" + path.split("/", 2)[1]
            if prefix not in names_by_path:
                raise ValueError(f"unknown replay path {request_path}")
            grouped[names_by_path[prefix]].append(request_path)
        return grouped

    kindle_requests = requests_by_source(report["kindleRequests"])
    android_requests = requests_by_source(report["androidRequests"])
    fields = field_results(kindle_rows, android_rows)
    labels = {"matched": "一致", "differs": "有差异", "kindle_only": "仅 Kindle",
              "android_only": "仅 Android", "unavailable": "均无结果"}
    full_matches = sum(set(row.values()) == {"matched"} for row in fields.values())
    matching_requests = sum(kindle_requests[name] == android_requests[name] for name in names)
    lines = ["# 书源兼容性", "",
             "此表使用 Android Legado 和 Kindle 开发工作进程对同一组固定 HTTP 样本的回放结果。"
             "Android 参考提交为 `330e606c4d57e08adc056ff8ab7a4132c784da9a`。"
             "搜索比较书名、作者与作品网址。详情额外比较目录网址。目录比较章节标题、网址和顺序。"
             "正文比较各章段落，忽略每段首尾空白。请求按路径、查询串和顺序比较，忽略浏览器自动请求的站点图标。", "",
             f"共 **{len(names)}** 个样本，**{full_matches}** 项四个阶段均一致，"
             f"**{matching_requests}** 项请求序列一致。请求数按 Kindle / Android 排列。", "",
             "| 样本 | 搜索 | 详情 | 目录 | 正文 | HTTP 请求 |",
             "| --- | --- | --- | --- | --- | --- |"]
    for name in names:
        kindle_paths, android_paths = kindle_requests[name], android_requests[name]
        counts = f"{len(kindle_paths)} / {len(android_paths)}"
        requests = f"{'一致' if kindle_paths == android_paths else '有差异'}（{counts}）"
        values = " | ".join(labels[fields[name][phase]] for phase in PHASES)
        lines.append(f"| `{name}` | {values} | {requests} |")
    failures = [row for row in android_rows if "chapters" not in row]
    if failures:
        lines += ["", "## Android 未完成的样本", ""]
        for row in failures:
            error_type = row.get("error", "").partition(":")[0]
            error = f"（`{error_type}`）" if error_type else ""
            lines.append(f"- `{row['source']}`{error}")
    return "\n".join(lines) + "\n"


def compare(args):
    adb = [args.adb]
    if args.adb_port:
        adb += ["-P", str(args.adb_port)]
    adb += ["-s", args.serial]

    def run(*argv, timeout=60):
        return subprocess.check_output([*adb, *argv], encoding="utf-8", timeout=timeout)

    for apk in (args.app, args.instrumentation):
        if "Success" not in run("install", "-r", str(apk)):
            raise RuntimeError(f"Could not install {apk}")

    with TemporaryDirectory() as state, ThreadingHTTPServer(("127.0.0.1", 0), TraceReplay) as server:
        server.requests = []
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        port = f"tcp:{server.server_port}"
        origin = f"http://127.0.0.1:{server.server_port}"
        bound = False
        try:
            sources = make_sources(origin)
            if not args.baseline:
                sources.extend(spec_for(origin, variant) for variant in LEGACY_RULES)
                sources.append(explicit_xpath(origin))
                sources.extend(alternate_sources(origin))
                sources.extend(restricted_sources(origin))
                sources.extend(spec_for(origin, variant) for variant in CONTENT_RULES)
                sources.extend(script_sources(origin))
                sources.extend(detail_pattern_sources(origin))
            wanted = list(kindle(args.worker.resolve(), Path(state), sources))
            kindle_requests = server.requests[:]
            server.requests.clear()
            run("reverse", "--no-rebind", port, port)
            bound = True
            payload = base64.b64encode(json.dumps(sources, ensure_ascii=False).encode()).decode()
            output = run("shell", "am", "instrument", "-w", "-r", "-e", "sources", payload,
                         "-e", "class", ANDROID_TEST, ANDROID_RUNNER, timeout=120)
            marker = "INSTRUMENTATION_STATUS: kindleReplay="
            android = [json.loads(base64.b64decode(line[len(marker):]))
                       for line in output.splitlines() if line.startswith(marker)]
            report = {"instrumentation": "OK (1 test)" in output, "kindle": wanted, "android": android,
                      "kindleRequests": kindle_requests, "androidRequests": server.requests[:],
                      "requestPrefixes": {source["bookSourceName"]: urlsplit(source["bookSourceUrl"]).path
                                          for source in sources},
                      "fields": field_results(wanted, android)}
            args.report.parent.mkdir(parents=True, exist_ok=True)
            args.report.write_text(json.dumps(report, ensure_ascii=False, indent=2)+"\n")
            print(f"{len(android)} Android results, {len(wanted)} Kindle results. Report: {args.report}")
            for kindle_result, android_result in zip(wanted, android):
                print(f"{kindle_result['source']}: {'matched' if kindle_result == android_result else 'differs'}")
            if not report["instrumentation"]:
                print(output)
            if args.expect_matrix:
                actual = compatibility_matrix(report)
                expected = args.expect_matrix.read_text(encoding="utf-8")
                if actual == expected:
                    return 0
                sys.stderr.writelines(unified_diff(expected.splitlines(keepends=True),
                                                   actual.splitlines(keepends=True),
                                                   str(args.expect_matrix), "observed"))
                return 1
            return not (report["instrumentation"] and android == wanted and
                        kindle_requests == server.requests and all("error" not in row for row in wanted))
        finally:
            server.shutdown()
            thread.join()
            if bound:
                run("reverse", "--remove", port)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="mode", required=True)
    prepare = modes.add_parser("prepare", help="copy the instrumentation test to the reference checkout")
    prepare.add_argument("checkout", type=Path)
    replay = modes.add_parser("compare", help="run both engines against the same HTTP fixtures")
    replay.add_argument("worker", type=Path)
    replay.add_argument("app", type=Path)
    replay.add_argument("instrumentation", type=Path)
    replay.add_argument("--adb", default="adb")
    replay.add_argument("--adb-port", type=int)
    replay.add_argument("--serial", required=True)
    replay.add_argument("--baseline", action="store_true")
    replay.add_argument("--report", type=Path, default=HERE.parent/".build/android-source-comparison.json")
    replay.add_argument("--expect-matrix", type=Path, help="check against a recorded compatibility matrix")
    matrix = modes.add_parser("matrix", help="render a complete comparison report as Markdown")
    matrix.add_argument("report", type=Path)
    args = parser.parse_args()
    try:
        if args.mode == "compare":
            return compare(args)
        if args.mode == "matrix":
            print(compatibility_matrix(json.loads(args.report.read_text(encoding="utf-8"))), end="")
            return 0
    except ValueError as error:
        parser.exit(1, f"{error}\n")
    target = args.checkout/"app/src/androidTest/java/io/legado/app/model/webBook"/"KindleReplayComparisonTest.kt"
    shutil.copyfile(HERE/target.name, target)
    print(target)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
