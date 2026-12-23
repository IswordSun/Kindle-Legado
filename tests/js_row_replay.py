"""Exercise scripts on individual HTML rows, including preceding covers and TOC groups."""
from argparse import ArgumentParser
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from link_resolution_replay import site
from source_replay import make_sources, request


def verify(command, server, origin):
    def run(op, **kwargs):
        reply = request(command, op, **kwargs)
        assert reply["ok"], (op, reply, server.calls)
        return reply["result"]

    spec = make_sources(origin)[0]
    spec.update(bookSourceUrl=origin + "/rows", searchUrl=origin + "/row-search")
    # Duplicate markup cannot identify a result. Both links are on ancestors.
    spec["ruleSearch"] = dict(
        bookList="class.entry",
        name="@js:result.select('h4 a').first().text()",
        author="@js:result.parent().attr('data-author')",
        bookUrl="@js:result.parentNode().attr('data-href')",
        coverUrl="""@js:
            var siblings = result.parent().children(), i = result.elementSiblingIndex();
            var art = siblings.get(i - 1).select('img').first();
            art.attr('data-src')
        """,
        intro="@js:result.nextElementSibling().text()",
    )
    server.routes["/row-search"] = "".join(
        f'<section data-author="{author}" data-href="/{key}"><aside><img data-src="/{key}.jpg"></aside>'
        '<!--间隔-->\n<div class="entry"><h4><a>潮汐</a></h4></div>'
        f'<p>第{n}卷</p></section>' for n, key, author in [(1, "a", "甲"), (2, "b", "乙")])
    source, = run("import", sources=spec)["files"]
    matches = run("search", source=source, key="潮汐", page=1)
    assert [(v["name"], v["author"], v["bookUrl"], v["coverUrl"], v["intro"]) for v in matches] == [
        ("潮汐", "甲", origin + "/a", origin + "/a.jpg", "第1卷"),
        ("潮汐", "乙", origin + "/b", origin + "/b.jpg", "第2卷"),
    ], matches
    print("Parent metadata, sibling covers and duplicate titles passed")

    def change():
        assert run("import", sources=spec)["files"] == [source]

    spec["ruleSearch"].update(
        bookList="class.entry\n@js:result.toArray().reverse()",
        name="""@js:
            if (!result.hasClass("entry") || result.className() !== "entry" ||
                result.hasClass("") || result.parent().child(1) !== result ||
                !result.match(/<h4>/) || !result.includes("潮汐") || result[0] !== "<")
                throw Error("row identity");
            result.parent().attr("data-author", "错误");
            java.setContent('<p>临时</p>');
            result.selectFirst("a").text() + java.getString("p@text")
        """,
        intro="@css:a@text@js:typeof result + '-' + result",
    )
    change()
    reversed_hits = run("search", source=source, key="潮汐", page=1)
    assert [v["bookUrl"] for v in reversed_hits] == [origin + "/b", origin + "/a"], reversed_hits
    assert [v["author"] for v in reversed_hits] == ["乙", "甲"], reversed_hits
    assert all(v["name"] == "潮汐临时" and v["intro"] == "string-潮汐" for v in reversed_hits), reversed_hits
    print("Reordered search rows, isolated edits, string operations and selector results passed")

    server.routes["/row-search"] = (
        '<ul class="hits"><li>推荐</li><li id="item"><a href="/a">潮汐</a><a href="/b">详情</a></li></ul>')
    spec["ruleSearch"] = dict(
        bookList="""class.hits@li!0
            <js>result.toArray().map(el => ({
                name: el.select("a:eq(0)").text(), path: el.select("a:eq(0)").attr("href"), id: el.id()
            }))</js>""",
        name="$.name", bookUrl="$.path", intro="$.id")
    change()
    hit, = run("search", source=source, key="潮汐", page=1)
    assert (hit["name"], hit["bookUrl"], hit["intro"]) == ("潮汐", origin + "/a", "item"), hit
    print("Search row index, CSS sibling selection and mapping to JSON passed")

    spec["ruleToc"] = dict(
        chapterList="""@css:section > a
            <js>
            if (result.isEmpty()) throw Error('missing links');
            var rows = result.toArray().filter(row => !row.hasClass('ad'));
            rows.sort((a,b) => a.parent().attr('rank') - b.parent().attr('rank'));
            for (var row of rows) row.attr('href', '../read/' + row.parent().attr('rank'));
            rows
            </js>""",
        chapterName="@js:result.parent().attr('title') + ' ' + result.text()",
        chapterUrl="@js:result.attr('href')",
        nextTocUrl="@css:a.next@href",
    )
    server.routes["/toc/list"] = (
        '<section title="下卷" rank="2"><a>第一章</a><a class="ad">提示</a></section>'
        '<section title="上卷" rank="1"><a>第一章</a></section><a class="next" href="more">翻页</a>')
    server.routes["/toc/more"] = '<section title="番外" rank="3"><a>第一章</a></section>'
    server.routes["/read/2"] = '<article>潮起潮落。</article>'
    change()
    book = dict(source=source, book_url=origin + "/a")
    chapters = run("toc", **book, url=origin + "/toc/list")
    assert [(v["name"], v["url"]) for v in chapters] == [
        (volume + " 第一章", origin + f"/read/{n}") for n, volume in enumerate(["上卷", "下卷", "番外"], 1)
    ], chapters
    assert server.calls[-2:] == ["/toc/list", "/toc/more"], server.calls
    chapter = dict(**book, url=chapters[1]["url"])
    expected = run("content", **chapter)
    assert expected["body"] == "潮起潮落。"
    print("Page-local sorting, link edits, identical titles in multiple volumes and next page passed")

    # A failed second page must not replace the complete cached catalogue.
    server.routes["/toc/more"] = "<section>暂不可用</section>"
    failed = request(command, "toc", **book, url=origin + "/toc/list", refresh=True)
    assert failed.get("errorCode") == "SOURCE_SCRIPT_FAILED", failed
    assert server.calls[-2:] == ["/toc/list", "/toc/more"], server.calls
    calls = server.calls.copy()
    assert run("toc", **book, url=origin + "/toc/list") == chapters
    assert server.calls == calls, server.calls
    print("Second page script failure preserved the complete cached catalogue")

    server.routes["/joined"] = (
        '<p>按编号排序</p><ul class="catalog"><li data-n="2"><a href="/two">乙</a></li>'
        '<li data-n="1"><a href="/one">甲</a></li></ul>')
    spec["ruleToc"] = dict(
        chapterList="""class.catalog@li
            <js>
            if (!src.includes("按编号排序") || String(result).includes("按编号排序"))
                throw Error("page and selected elements are different scopes");
            result.toArray().sort((a,b) => a.attr('data-n') - b.attr('data-n')).join("")
            </js>
            tag.a""",
        chapterName='@text', chapterUrl='@href')
    change()
    joined = run("toc", **book, url=origin + "/joined")
    assert [(v["name"], v["url"]) for v in joined] == [("甲", origin + "/one"), ("乙", origin + "/two")], joined
    server.routes["/data"] = server.routes["/joined"]
    spec["ruleToc"] = dict(
        chapterList='@css:li a@js:result.map(n => ({title:n.text(), url:n.attr("href")}))',
        chapterName='$.title', chapterUrl='$.url')
    change()
    mapped = run("toc", **book, url=origin + "/data")
    assert [(v["name"], v["url"]) for v in mapped] == [("乙", origin + "/two"), ("甲", origin + "/one")], mapped
    print("HTML fragment with a trailing selector and JSON mapping passed")

    server.routes["/empty"] = "<section>暂无内容</section>"
    spec["ruleToc"] = dict(
        init="@css:.missing",
        chapterList='tag.li@js:result.isEmpty() ? [{title:"空目录",url:"/notice"}] : []',
        chapterName="$.title", chapterUrl="$.url")
    change()
    notice, = run("toc", **book, url=origin + "/empty")
    assert (notice["name"], notice["url"]) == ("空目录", origin + "/notice"), notice

    server.routes["/large"] = '<a href="/large-1" data-pad="' + "x" * 65536 + '">第一章</a>'
    spec["ruleToc"] = dict(
        chapterList="@css:a@js:Array(66).fill(result.first())",
        chapterName="@text", chapterUrl="@href")
    change()
    failed = request(command, "toc", **book, url=origin + "/large")
    assert failed.get("errorCode") == "SOURCE_SCRIPT_FAILED", failed
    print("Empty init and repeated nodes exceeding the output limit passed")
    return chapter, expected


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    with TemporaryDirectory() as tmp:
        os.environ["KL_SOURCE_CACHE"] = tmp + "/private"
        os.environ["KL_SOURCE_SESSION"] = tmp + "/session"
        command = [str(parser.parse_args().worker.resolve()), tmp + "/state"]
        with site() as (server, origin):
            fields, expected = verify(command, server, origin)
        assert request(command, "content", cached_read=True, **fields)["result"] == expected
        print("Offline reopen passed")
