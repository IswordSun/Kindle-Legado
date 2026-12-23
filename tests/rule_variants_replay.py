"""Check chapter rule variants and offline text against fixed HTTP responses."""

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import quote_from_bytes, urlsplit

from source_replay import AUTHOR, BOOK, CHAPTERS, KEYWORD, make_sources, request


BODY_CHAIN = "id.reader@tag.section@tag.p@text"
AFTERWORD_CHAIN = "id.afterword@tag.p@text"
CONTENT_RULES = {
    "html-content-chain": f"{BODY_CHAIN}&&{AFTERWORD_CHAIN}",
    "html-content-fallback": "@css:#missing p@text||#reader section p@text",
    "html-content-interleave": f"{BODY_CHAIN}%%{AFTERWORD_CHAIN}",
    "legacy-list-chain": BODY_CHAIN,
    "legacy-list-pages": BODY_CHAIN,
    "xpath-content-order": "@XPath://article[@id='reader']/section/p/text()",
    "xpath-html": "@XPath://article[@id='reader']/section/p/text()",
    "regex-inline-html": "@css:#reader p@text##页尾[0-9]+##",
    "regex-inline-json": "$.body##页尾[0-9]+##",
    "regex-inline-first": "@XPath://article/p/text()##标记：(.*?。)##$1###",
    "regex-chapter-pages": "@css:#chapter p@text",
    "css-standard-body": "@css:article section > p[data-mark='alpha@beta']@text",
    "css-standard-combine": "@css:article section p@text&&aside p@text",
    "css-standard-chain": "@css:main article > p@text",
    "css-attribute-fallback": "@css:#reader p@data-body||#reader p@text",
    "css-direct-text-nodes": "@css:#reader@textNodes",
    "css-text-data-nodes": "@css:#reader p@text&&#reader script@textNodes&&#reader style@ownText",
    "xpath-direct-text-nodes": "@XPath://article[@id='reader']/text()",
    "xpath-element-body": "@XPath://article[@id='reader']##<sup[^>]*>[^<]*</sup>##",
    "xpath-element-xhtml": "@XPath://article[@id='reader']##<sup[^>]*>[^<]*</sup>##",
    "xpath-combo-pages": ("@XPath://article[@id='reader' and @data-rule='a&&b']/p/text()"
                         "&&//aside[@id='absent']/p/text()||//aside[@id='appendix']/p/text()"),
    "xpath-interleaved-toc": "@XPath://article[@id='reader']/section/p/text()",
    "json-array-body": "$.body",
    "json-combined-body": "$.primary[*].text&&$.appendix[*]",
    "json-paged-branches": "@json:$.body||$.paragraphs[*].text",
    "html-markup-body": "@css:#reader@html",
    "json-markup-pages": "$.body",
    "js-markup-body": "@js:JSON.parse(result).body",
}
LAST_PARAGRAPH = "正文最后一段。"
ENTITY_LINE = "阿甲 & 阿乙，3 < 5。"
AFTERWORD = ("附录第一段。", "附录第二段。", "附录第三段。", "附录第四段。")


def compound_content(body):
    first, last = body.splitlines()
    afterword = "".join(f"<p>{line}</p>" for line in AFTERWORD)
    return (f'<article id="reader"><header>广告</header><section><p>{first}</p><p>{last}</p></section>'
            f'<section><p>{LAST_PARAGRAPH}</p></section></article><aside id="afterword">{afterword}</aside>')


def chapter_pages(variant, i, body):
    first, last = body.splitlines()
    chapter = f"chapter-{i}"
    if variant == "css-text-data-nodes":
        return {chapter: (f'<article id="reader"><p><style>.tip{{display:none}}</style>'
                          f'{first[0]}<em>{first[1:-1]}</em>{first[-1]}</p>'
                          f'<p>{last}<script>metadata()</script>继续<br>接下去&nbsp; <b>还有</b>'
                          '<link rel="stylesheet" href="style.css">正文。</p>'
                          f'<p>{LAST_PARAGRAPH}</p></article>')}
    if variant in ("css-direct-text-nodes", "xpath-direct-text-nodes"):
        return {chapter: (f'<article id="reader">  {first}\t\n續文。'
                          f'<sup>正文之外的注释</sup>&nbsp;{last}\u200b<br> \n  '
                          f'<span>正文之外的样式节点</span>{LAST_PARAGRAPH}</article>')}
    if variant in ("xpath-element-body", "xpath-element-xhtml"):
        br = "<br/>" if variant == "xpath-element-xhtml" else "<br>"
        return {chapter: (f'<article id="reader"><p><em>{first}</em>{br}{last}</p>'
                          '<p>阿甲&nbsp;&amp;&nbsp;阿乙<sup class="mark">编辑注释</sup>，3 &lt; 5。</p>'
                          '</article><aside>目录导航</aside>').replace('&nbsp;', '&#160;')}
    if variant == "xpath-combo-pages":
        return {chapter: (f'<article id="reader" data-rule="a&amp;&amp;b"><p>{first}</p><p>　　</p></article>'
                          f'<a class="backup" href="page-{i}">下一页</a>'),
                f"page-{i}": (f'<article id="reader" data-rule="a&amp;&amp;b"><p>{last}</p></article>'
                              f'<aside id="appendix"><p>{LAST_PARAGRAPH}</p></aside>')}
    if variant in ("xpath-html", "regex-chapter-pages"):
        follow = f'<a class=next href="page-{i}">下一页</a>'
        if variant == "regex-chapter-pages":
            return {chapter: f'<article id="chapter"><p>标记：{first}</p></article>{follow}',
                    f"page-{i}": f'<article id="chapter"><p>标记：{last}</p><p>{LAST_PARAGRAPH}</p></article>'}
        return {chapter: f'<article id=reader><section><p>{first}</p></section></article>{follow}',
                f"page-{i}": f'<article id=reader><section><p>{last}</p><p>{LAST_PARAGRAPH}</p></section></article>'}
    if variant == "regex-inline-html":
        return {chapter: compound_content(body).replace("</p>", "页尾99</p>")}
    if variant == "regex-inline-json":
        return {chapter: {"body": "\n".join(line + "页尾99" for line in (first, last, LAST_PARAGRAPH))}}
    if variant == "regex-inline-first":
        return {chapter: f'<article><p>开场提示。</p><p>标记：{first}</p><p>标记：{last}</p></article>'}
    if variant == "css-standard-body":
        return {chapter: compound_content(body).replace("<p>", '<p data-mark="alpha@beta">')}
    if variant == "css-standard-chain":
        follow = f'<nav><a class="next" href="page-{i}">下一页</a></nav>'
        return {chapter: f'<main><article><p>{first}</p></article></main>{follow}',
                f"page-{i}": f'<main><article><p>{last}</p><p>{LAST_PARAGRAPH}</p></article></main>'}
    if variant == "json-array-body":
        return {chapter: {"body": [first, last, LAST_PARAGRAPH]}}
    if variant == "json-combined-body":
        return {chapter: {"primary": [{"text": first}, {"text": last}], "appendix": [LAST_PARAGRAPH, *AFTERWORD]}}
    if variant == "json-paged-branches":
        return {chapter: {"paragraphs": [{"text": first}], "links": {"backup": f"page-{i}"}},
                f"page-{i}": {"paragraphs": [{"text": last}, {"text": LAST_PARAGRAPH}]}}
    if variant == "html-markup-body":
        return {chapter: (f'<article id="reader"><p><em>{first}</em><br>{last}</p>'
                          f'<script>广告脚本</script><style>样式规则</style><!-- 站点注释 -->'
                          '<p>阿甲&nbsp;&amp;&nbsp;<strong>阿乙</strong>，3 &lt; 5。</p></article>')}
    if variant == "json-markup-pages":
        return {chapter: {"body": f"<div><em>{first}</em></div>", "next": f"page-{i}"},
                f"page-{i}": {"body": f"<p>{last}<br>{LAST_PARAGRAPH}</p>"}}
    if variant == "js-markup-body":
        return {chapter: {"body": f"<article><p>{first}</p><div><strong>{last}</strong></div>"
                                  f"<p>{LAST_PARAGRAPH}</p></article>"}}
    return {chapter: compound_content(body)}


class RuleHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        url = urlsplit(self.path)
        _, variant, route = url.path.split("/", 2)
        charset = "gbk" if variant == "gbk" else "utf-8"
        chapters = "".join(
            f'<div class="chapter"><a class="title" href="chapter-{i}">{title}</a></div>'
            for i, (title, _) in enumerate(CHAPTERS, start=1)
        )
        bodies = {
            "search": f'<div class="result"><a class="name" href="book">{BOOK}</a>'
                      f'<span class="author">作者：{AUTHOR}</span></div>',
            "book": f'<h1>{BOOK}</h1><span class="author">{AUTHOR}</span>'
                    '<a class="toc" href="toc">目录</a>',
            "toc": chapters,
            **{f"chapter-{i}": '<article id="正文">' + "\n".join(body.splitlines()) + " 页尾99</article>"
               for i, (_, body) in enumerate(CHAPTERS, start=1)},
        }
        if variant in CONTENT_RULES:
            for i, (_, body) in enumerate(CHAPTERS, start=1):
                bodies.update(chapter_pages(variant, i, body))
        if variant == "css-attribute-fallback":
            bodies["search"] = (f'<div class="result"><a class="name" title=" " href="" data-url="book">{BOOK}</a>'
                                f'<span class="author">作者：{AUTHOR}</span></div>')
            bodies["book"] = (f'<h1 title="{BOOK}">站点品牌</h1><span class="author">{AUTHOR}</span>'
                              '<a class="toc" href=" " data-url="toc">目录</a>')
            first, second = (title for title, _ in CHAPTERS)
            bodies["toc"] = (f'<div class="chapter"><a class="title" title="{first}" href="chapter-1">展开正文</a></div>'
                             f'<div class="chapter"><a class="title" title="" data-url="chapter-2">{second}</a></div>')
            for i in range(1, len(CHAPTERS) + 1):
                chapter = f"chapter-{i}"
                bodies[chapter] = bodies[chapter].replace("<p>", '<p data-body="">')
        if variant in ("legacy-list-chain", "legacy-list-pages"):
            rows = [f'<p class="chapter"><a class="title" href="chapter-{i}">{title}</a></p>'
                    for i, (title, _) in enumerate(CHAPTERS, 1)]
            extra = '<p class="chapter"><a class="title" href="omit">目录广告</a></p>'
            bodies["search"] = ('<div id="empty"><p>未找到</p></div>'
                                f'<div id="search"><section>{bodies["search"]}</section></div>')
            if variant == "legacy-list-chain":
                bodies["toc"] = (f'<section id="secondary">{rows[1]}{extra}</section>'
                                 f'<section id="primary">{rows[0]}</section>')
            else:
                bodies["toc"] = (f'<section id="primary">{extra}{rows[0]}</section>'
                                 '<a class="next" href="toc-2">下一页</a>')
                bodies["toc-2"] = f'<section id="secondary">{rows[1]}{extra}</section>'
        if variant == "css-standard-chain":
            bodies["search"] = (f'<main><div class="result" data-source="catalog" data-author="{AUTHOR}"><div>'
                                f'<a class="name" href="book">{BOOK}</a></div>'
                                f'<span class="author">作者：{AUTHOR}</span></div></main>')
            bodies["book"] = f'<main>{bodies["book"]}</main>'
            for i, (title, _) in enumerate(CHAPTERS, start=1):
                fragment = (f'<main><div class="chapter"><span>'
                            f'<a class="title" href="chapter-{i}">{title}</a></span></div></main>')
                if i == 1:
                    bodies["toc"] = fragment + '<nav><a class="next" href="toc-2">下一页</a></nav>'
                else:
                    bodies["toc-2"] = fragment
        if variant == "xpath-combo-pages":
            for i, (title, _) in enumerate(CHAPTERS, 1):
                route_name = "toc" if i == 1 else "toc-2"
                next_page = '<a class="backup" href="toc-2">下一页</a>' if i == 1 else ""
                bodies[route_name] = (f'<div class="chapter"><a class="title" href="chapter-{i}">{title}</a></div>'
                                      + next_page)
        if variant == "xpath-interleaved-toc":
            first, second = (title for title, _ in CHAPTERS)
            bodies["toc"] = (f'<div class="secondary"><a href="chapter-2">{second}</a></div>'
                             f'<div class="primary"><a href="chapter-1">{first}</a></div>'
                             '<div class="secondary"><a href="omit">第 3 章</a></div>')
        if variant == "json-paged-branches":
            bodies["search"] = {"booksAlt": [{"title": BOOK, "writer": AUTHOR, "links": [
                {"active": False, "kind": "read", "href": "ignore"},
                {"active": True, "kind": "read", "href": "book"},
            ]}]}
            bodies["book"] = {"title": BOOK, "writer": AUTHOR, "nextToc": "toc"}
            for i, (title, _) in enumerate(CHAPTERS, start=1):
                fragment = {"chapters": [{"title": title, "url": f"chapter-{i}"}]}
                if i == 1:
                    fragment["links"] = {"backup": "toc-2"}
                    bodies["toc"] = fragment
                else:
                    bodies["toc-2"] = fragment
        if route == "search" and url.query != f"q={quote_from_bytes(KEYWORD.encode(charset))}&page=1":
            self.send_error(400)
            return
        if route not in bodies:
            self.send_error(404)
            return
        prefix = "<html><body>"
        if variant == "xpath-html":
            prefix = "<!doctype html><html><head><meta charset=utf-8></head><body>"
        elif variant == "xpath-element-xhtml":
            prefix = '<?xml version="1.0" encoding="UTF-8"?>' + prefix
        body = bodies[route]
        if isinstance(body, dict):
            data = json.dumps(body, ensure_ascii=False).encode(charset)
            content_type = "application/json"
        else:
            data = (prefix + body + "</body></html>").encode(charset)
            content_type = "text/html"
        self.send_response(200)
        self.send_header("Content-Type", f"{content_type}; charset={charset}")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *args):
        pass


def spec_for(origin, variant):
    spec = make_sources(origin)[0]
    base = f"{origin}/{variant}"
    spec.update(bookSourceName=variant, bookSourceUrl=base, searchUrl=base + "/search?q={{key}}&page={{page}}")
    spec["ruleContent"]["replaceRegex"] = "##页尾[0-9]+##"
    if variant == "legacy":
        spec["ruleSearch"] = {
            "bookList": "class.result",
            "name": "class.absent@text||class.name@text",
            "author": "class.author@text##^作者：##",
            "bookUrl": "tag.a.0@href",
        }
        spec["ruleBookInfo"] = {"name": "tag.h1@text", "author": "class.author@text", "tocUrl": "class.toc@href"}
        spec["ruleToc"] = {
            "chapterList": "class.chapter", "chapterName": "class.title@text", "chapterUrl": "class.title@href",
        }
        spec["ruleContent"]["content"] = "id.正文@textNodes"
    elif variant in ("xpath", "xpath-html"):
        spec["ruleSearch"] = {
            "bookList": "@XPath://div[@class='result']",
            "name": "a/text()", "author": "span/text()##^作者：##", "bookUrl": "a/@href",
        }
        spec["ruleBookInfo"] = {
            "name": "@XPath://h1/text()", "author": "@XPath://span/text()", "tocUrl": "@XPath://a/@href",
        }
        spec["ruleToc"] = {
            "chapterList": "@XPath://div[@class='chapter']", "chapterName": "a/text()", "chapterUrl": "a/@href",
        }
        spec["ruleContent"]["content"] = CONTENT_RULES.get(variant, "@XPath://article/text()")
        if variant == "xpath-html":
            spec["ruleContent"]["nextContentUrl"] = "@XPath://a[@class='next']/@href"
            for section, fields in (("ruleSearch", ("name", "author", "bookUrl")),
                                    ("ruleToc", ("chapterName", "chapterUrl"))):
                for field in fields:
                    spec[section][field] = "@XPath:./" + spec[section][field]
    elif variant in CONTENT_RULES:
        spec["ruleContent"] = {"content": CONTENT_RULES[variant]}
        spec["ruleSearch"]["author"] += "##^作者：##"
        if variant in ("legacy-list-chain", "legacy-list-pages"):
            spec["ruleSearch"]["bookList"] = "id.empty@class.result||id.search@tag.section@class.result"
            if variant == "legacy-list-chain":
                spec["ruleToc"]["chapterList"] = "id.primary@class.chapter%%id.secondary@class.chapter"
            else:
                spec["ruleToc"].update(chapterList="id.primary@children[-1]&&id.secondary@children[0]",
                                       nextTocUrl="class.next@href")
        if variant == "xpath-combo-pages":
            spec["ruleSearch"] = {
                "bookList": "@XPath://div[@class='absent']||//div[@class='result']",
                "name": "@XPath:./span[@class='absent']/text()||./a/text()",
                "author": "@XPath:./span/text()##^作者：##",
                "bookUrl": "@XPath:./a[@class='absent']/@href||./a/@href",
            }
            spec["ruleBookInfo"] = {
                "name": "@XPath://h2/text()||//h1/text()",
                "author": "@XPath://span[@class='author']/text()",
                "tocUrl": "@XPath://nav/a/@href||//a[@class='toc']/@href",
                "intro": "@XPath://h1/text()&&//span[@class='author']/text()",
            }
            spec["ruleToc"] = {
                "chapterList": "@XPath://div[@class='absent']||//div[@class='chapter']",
                "chapterName": "@XPath:./a/text()",
                "chapterUrl": "@XPath:./a/@href",
                "nextTocUrl": "@XPath://a[@class='next']/@href||//a[@class='backup']/@href",
            }
            spec["ruleContent"]["nextContentUrl"] = "@XPath://a[@class='next']/@href||//a[@class='backup']/@href"
        if variant == "xpath-interleaved-toc":
            spec["ruleToc"] = {
                "chapterList": "@XPath://div[@class='primary']%%//div[@class='secondary']",
                "chapterName": "@XPath:./a/text()", "chapterUrl": "@XPath:./a/@href",
            }
        if variant == "regex-chapter-pages":
            spec["ruleContent"].update(nextContentUrl="@css:a.next@href", replaceRegex="##^标记：##")
        if variant == "css-standard-chain":
            spec["ruleSearch"].update(bookList="@CSS:main div.result[data-source]",
                                      name="@css:div > a.name@text", author="@css:div.result@data-author",
                                      bookUrl="@css:div > a.name@href")
            spec["ruleBookInfo"] = {"name": "@css:main h1@text", "author": "@css:main span.author@text",
                                    "tocUrl": "@css:main a.toc@href"}
            spec["ruleToc"] = {"chapterList": "@css:main div.chapter", "chapterName": "@css:span a.title@text",
                               "chapterUrl": "@css:span a.title@href", "nextTocUrl": "@css:nav a.next@href"}
            spec["ruleContent"]["nextContentUrl"] = "@css:nav a.next@href"
        if variant == "css-attribute-fallback":
            spec["ruleSearch"].update(name="@css:.name@title||.name@text",
                                      bookUrl="@css:.name@href||.name@data-url")
            spec["ruleBookInfo"].update(name="@css:h1@title||h1@text",
                                        tocUrl="@css:.toc@href||.toc@data-url")
            spec["ruleToc"].update(chapterName="@css:.title@title||.title@text",
                                   chapterUrl="@css:.title@href||.title@data-url")
        if variant == "json-paged-branches":
            spec["ruleSearch"] = {"bookList": "@json:$.books||$.booksAlt", "name": "$.name||$.title",
                                  "author": "$.writer", "bookUrl": "$.links[?(@.active == true && @.kind == 'read')].href"}
            spec["ruleBookInfo"] = {"name": "$.name||$.title", "author": "$.writer", "tocUrl": "@json:$.toc||$.nextToc"}
            spec["ruleToc"] = {"chapterList": "@json:$.items||$.chapters", "chapterName": "$.name||$.title",
                               "chapterUrl": "$.url", "nextTocUrl": "@json:$.links.primary||$.links.backup"}
            spec["ruleContent"]["nextContentUrl"] = "@json:$.links.primary||$.links.backup"
        if variant == "json-markup-pages":
            spec["ruleContent"]["nextContentUrl"] = "$.next"
    else:
        spec["searchUrl"] += ',{"charset":"gbk"}'
        spec["ruleSearch"]["author"] += "##^作者：##"
    return spec


def verify(worker, origin):
    def call(op, **fields):
        reply = request(worker, op, **fields)
        assert reply["ok"], (op, fields, reply)
        return reply["result"]

    downloaded = []
    for variant in ("legacy", "xpath", "gbk", *CONTENT_RULES):
        [source] = call("import", sources=spec_for(origin, variant))["files"]
        [book] = call("search", source=source, key=KEYWORD, page=1)
        assert (book["name"], book["author"], book["bookUrl"]) == (BOOK, AUTHOR, f"{origin}/{variant}/book"), book
        detail = call("detail", source=source, url=book["bookUrl"])
        assert (detail["name"], detail["author"], detail["tocUrl"]) == (BOOK, AUTHOR, f"{origin}/{variant}/toc"), detail
        if variant == "xpath-combo-pages":
            assert detail["intro"] == f"{BOOK}\n{AUTHOR}", detail
        toc = call("toc", source=source, url=detail["tocUrl"])
        assert [ch["name"] for ch in toc] == [name for name, _ in CHAPTERS], toc
        for index, (chapter, (_, expected)) in enumerate(zip(toc, CHAPTERS, strict=True)):
            following = toc[(index + 1) % len(toc)]
            body = call("content", source=source, url=chapter["url"], next=following["url"])["body"]
            if variant in CONTENT_RULES:
                paragraphs = [*expected.splitlines(), LAST_PARAGRAPH]
                if variant in ("html-content-chain", "css-standard-combine", "json-combined-body"):
                    paragraphs.extend(AFTERWORD)
                elif variant == "html-content-interleave":
                    paragraphs = [line for pair in zip(paragraphs, AFTERWORD) for line in pair]
                elif variant == "regex-inline-first":
                    paragraphs = paragraphs[:1]
                elif variant == "regex-chapter-pages":
                    paragraphs[1] = "标记：" + paragraphs[1]
                elif variant in ("css-direct-text-nodes", "xpath-direct-text-nodes"):
                    paragraphs[0] += " 續文。"
                elif variant == "css-text-data-nodes":
                    paragraphs[1] += " 继续 接下去 还有 正文。"
                elif variant == "xpath-combo-pages":
                    paragraphs.insert(1, "　　")
                elif variant == "xpath-element-xhtml":
                    paragraphs[-1] = "阿甲\u00a0&\u00a0阿乙，3 < 5。"
                elif variant in ("html-markup-body", "xpath-element-body"):
                    paragraphs[-1] = ENTITY_LINE
                assert body.splitlines() == paragraphs, (variant, body, paragraphs)
                downloaded.append((source, chapter["url"], body))
            else:
                assert body.split() == expected.split(), (variant, body)
        if variant == "legacy-list-chain":
            changed = spec_for(origin, variant)
            changed["ruleToc"]["chapterList"] = "id.absent@class.chapter%%id.secondary@class.chapter"
            assert call("import", sources=changed)["files"] == [source]
            refreshed = request(worker, "toc", source=source, url=detail["tocUrl"], refresh=True)
            assert refreshed.get("errorCode") == "SOURCE_PARSE_FAILED", refreshed
            assert call("toc", source=source, url=detail["tocUrl"]) == toc
        if variant == "xpath-combo-pages":
            changed = spec_for(origin, variant)
            changed["ruleToc"].update(chapterList="@css:div.chapter", chapterName="@css:a@text",
                                      chapterUrl="@css:a@href")
            assert call("import", sources=changed)["files"] == [source]
            assert call("toc", source=source, url=detail["tocUrl"], refresh=True) == toc
        if variant == "css-attribute-fallback":
            changed = spec_for(origin, variant)
            changed["ruleToc"].update(chapterList="@css:a.title",
                                      chapterName="@css:@title||@CSS:@text",
                                      chapterUrl="@css:@attr[href]||@css:@attr[data-url]")
            assert call("import", sources=changed)["files"] == [source]
            assert call("toc", source=source, url=detail["tocUrl"], refresh=True) == toc
        if variant == "regex-chapter-pages":
            changed = spec_for(origin, variant)
            changed["ruleContent"]["replaceRegex"] = "##(?s).+##"
            assert call("import", sources=changed)["files"] == [source]
            failed = request(worker, "content", source=source, url=toc[0]["url"],
                             next=toc[1]["url"], refresh=True)
            assert not failed["ok"], failed
        print(f"{variant}: search, detail, TOC, and two chapters passed")
    return downloaded


def verify_cached(worker, downloaded):
    for source, url, body in downloaded:
        cached = request(worker, "content", source=source, url=url)
        assert cached["ok"] and cached["result"]["body"] == body, (url, cached)
    print(f"{len(downloaded)} chapters preserved after shutdown")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-rule-variants-") as state:
        worker = [str(args.worker.resolve()), state]
        with ThreadingHTTPServer(("127.0.0.1", 0), RuleHandler) as server:
            thread = Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                downloaded = verify(worker, f"http://127.0.0.1:{server.server_port}")
            finally:
                server.shutdown()
                thread.join()
        verify_cached(worker, downloaded)


if __name__ == "__main__":
    main()
