"""Replay search and catalogue list pipelines through the Kindle worker."""
from argparse import ArgumentParser
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from link_resolution_replay import site
from source_replay import make_sources, request


def verify(command, server, origin):
    def run(op, **fields):
        reply = request(command, op, **fields)
        assert reply["ok"], (op, reply)
        return reply["result"]

    spec = make_sources(origin)[0]
    spec.update(bookSourceUrl=origin + "/chains", searchUrl=origin + "/find")
    spec["ruleSearch"] = dict(
        bookList='<js>result.replaceAll("work-card", "li")</js>.books li',
        name="@css:a@text", bookUrl="@css:a@href", author="@js:result.parent().attr('data-author')")
    spec["ruleToc"] = dict(
        chapterList='<js>result.replace("hidden-list", "list")</js>id.list@tag.a',
        chapterName="@text", chapterUrl="@href", nextTocUrl="@css:.next@href")
    server.routes.update({
        "/find": '<div><a href="/noise">推荐</a><ul data-author="青禾" class="books">'
                 '<work-card><a href="/book">夏至</a></work-card></ul></div>',
        "/book": '<h1>夏至</h1><a class="toc" href="/list">目录</a>',
        "/list": '<main id="hidden-list"><a href="/one">壹</a></main><a class="next" href="/more">下一页</a>',
        "/more": '<main id="hidden-list"><a href="/two">贰</a></main>',
        "/one": '<article>夏日。</article>', "/two": '<article>潮汐。</article>',
    })
    source, = run("import", sources=spec)["files"]

    def change():
        assert run("import", sources=spec)["files"] == [source]

    query = dict(source=source, key="夏至", page=1)
    test = dict(source=source, key="夏至")
    book = dict(source=source, book_url=origin + "/book")
    matches = run("search", **query)
    assert [(h["name"], h["bookUrl"], h["author"]) for h in matches] == [
        ("夏至", origin + "/book", "青禾")], matches
    print("HTML search selects transformed results and keeps their parent")
    diagnosis = run("test_source", **test)
    assert diagnosis["passed"] == 4 and diagnosis["chapters"] == 2, diagnosis
    assert server.calls[-5:] == ["/find", "/book", "/list", "/more", "/one"], server.calls
    toc = dict(**book, url=origin + "/list")
    chapters = run("toc", **toc)
    expected = [("壹", origin + "/one"), ("贰", origin + "/two")]

    def check(rows):
        assert [(c["name"], c["url"]) for c in rows] == expected, rows

    check(chapters)
    fields = dict(**book, url=chapters[1]["url"])
    body = run("content", **fields)
    assert body["body"] == "潮汐。", body
    print("Four-stage check, original pager and second chapter passed")

    spec["ruleToc"]["chapterList"] = '@js:if (baseUrl.endsWith("/more")) throw Error("invalid list"); src'
    change()
    failed = request(command, "toc", **toc, refresh=True)
    assert failed.get("errorCode") == "SOURCE_SCRIPT_FAILED", failed
    calls = server.calls.copy()
    check(run("toc", **toc))
    assert server.calls == calls
    print("Failed JS refresh preserves the previously cached catalogue")

    server.routes["/catalog"] = '<section><a href="/two">贰</a><a href="/one">壹</a></section>'
    spec["ruleToc"] = dict(
        chapterList="""<js>result.replace("section", 'section class="catalog"')</js>
            @css:.catalog a<js>
            if (!src.includes("<body><section>") || src.includes('class="catalog"')) throw Error("lost source");
            result.toArray().reverse().map(a => ({name:a.text(), url:a.attr("href")}))
            </js>$[*]""", chapterName="$.name", chapterUrl="$.url")
    change()
    check(run("toc", **book, url=origin + "/catalog"))
    print("JS, CSS, JS and JSONPath run in order")

    server.routes["/json"] = {"wrapper": [{"name": "贰", "url": "/two"}, {"name": "壹", "url": "/one"}]}
    spec["ruleToc"]["chapterList"] = """<js>({items: JSON.parse(result).wrapper})</js>$.items[*]
        @js:if (result.size() !== 2 || !src.includes("wrapper")) throw Error("wrong input");
        result.toArray().reverse()"""
    change()
    check(run("toc", **book, url=origin + "/json"))
    server.routes["/array"] = server.routes["/json"]
    spec["ruleToc"]["chapterList"] = '$.wrapper[*]@js:JSON.parse(result).reverse()'
    change()
    check(run("toc", **book, url=origin + "/array"))
    print("JSON list scripts support array operations and parsing serialized rows")

    server.routes["/scoped"] = {"items": [{"name": "推荐", "url": "/noise"}],
                                "data": {"items": [{"name": "壹", "url": "/one"}], "next": "/scoped2"}}
    server.routes["/scoped2"] = {"data": {"items": [{"name": "贰", "url": "/two"}]}}
    spec["ruleToc"].update(init="$.data", nextTocUrl="$.next",
                           chapterList='$.items[*]<js>result.toArray()</js>$[*]')
    change()
    check(run("toc", **book, url=origin + "/scoped"))
    assert server.calls[-2:] == ["/scoped", "/scoped2"]
    print("JSON initialization and pagination keep their original scope")

    spec["ruleSearch"].update(
        bookList='<js>java.put("writer","青禾"); ({items:[{name:"夏至",url:"/book"}]})</js>'
                 '$.items[*]@js:result.toArray()',
        name="$.name", author='@js:java.get("writer")', bookUrl="$.url")
    change()
    hit, = run("search", **query)
    assert (hit["name"], hit["author"], hit["bookUrl"]) == ("夏至", "青禾", origin + "/book"), hit
    print("Search fields inherit variables from the first script")

    spec["ruleSearch"].update(name="@css:a@text", bookUrl="@css:a@href",
                              author="@js:result.parent().attr('data-author')")
    spec["ruleSearch"]["bookList"] = '@js:org.jsoup.Jsoup.parse(result).select("work-card")'
    spec["ruleToc"] = dict(chapterList='@js:org.jsoup.Jsoup.parse(result).select("section a").toArray().reverse()',
                           chapterName="@text", chapterUrl="@js:result.parent().attr('prefix') + result.attr('href')")
    server.routes["/nodes"] = '<section prefix="/chapter"><a href="/two">贰</a><a href="/one">壹</a></section>'
    change()
    hit, = run("search", **query)
    assert hit["author"] == "青禾", hit
    rows = run("toc", **book, url=origin + "/nodes")
    assert [row["url"] for row in rows] == [origin + "/chapter/one", origin + "/chapter/two"], rows
    print("Single-document Jsoup results retain ancestors")

    spec["ruleSearch"]["bookList"] = '<js>result.replaceAll("work-card","li")</js>@xpath://ul/li'
    spec["ruleSearch"].update(name="@xpath:./a/text()", bookUrl="@xpath:./a/@href",
                              author="@xpath:../@data-author")
    change()
    hit, = run("search", **query)
    assert (hit["name"], hit["author"], hit["bookUrl"]) == ("夏至", "青禾", origin + "/book"), hit
    print("XPath can terminate a script chain")

    server.routes["/find"] = '<h1>热门推荐</h1><div class="books"></div>'
    for rule in ['@js:throw Error("bad list")', 'class.books@js:throw Error("bad list")']:
        spec["ruleSearch"]["bookList"] = rule
        change()
        failure = run("test_source", **test)
        assert failure["passed"] == 0 and failure["failure"] == "SOURCE_SCRIPT_FAILED", failure
    spec["ruleSearch"]["bookList"] = '<js>src</js>.absent'
    change()
    failure = run("test_source", **test)
    assert failure["failure"] == "SOURCE_TEST_NO_BOOK", failure
    print("Search failures are distinguished from valid empty results")
    return fields, body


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
