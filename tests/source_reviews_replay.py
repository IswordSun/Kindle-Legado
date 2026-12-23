#!/usr/bin/env python3
"""Read-only comment rules through the real importer, source picker and worker."""

import copy
import json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from threading import Thread

from source_replay import make_sources, request


def fixtures(base):
    html, data = make_sources(base)
    html["bookSourceName"] = "海岸连载"
    html["ruleReview"] = dict(
        reviewUrl="{{chapterUrl}}",
        reviewList="@css:article.comment",
        reviewLinkRule="@css:h1 a@href",
        authorRule="@css:.fn@text",
        contentRule="@css:.comment-content@text",
        replyListRule="@css:.children .response",
    )
    data["bookSourceName"] = "灯塔故事"
    data["ruleReview"] = dict(
        enabled=True,
        reviewSummaryUrl="/counts?c={{chapterId}}",
        summaryListRule="$.counts",
        summaryParagraphIndexRule="$.index",
        summaryCountRule="$.count",
        summaryParagraphDataRule="$.key",
        summaryParagraphsRule="$.paragraphs",
        reviewDetailUrl="/paragraph?id={{paraData}}",
        detailListRule="$.items",
        detailNameRule="$.author",
        detailContentRule="$.text",
        detailTimeRule="$.at",
        reviewUrl="/chapter/{{bookId}}/{{chapterId}}?page={{page}}",
        pageSize=3,
        reviewList="$.items",
        contentRule="$.text",
        authorRule="$.author",
        postTimeRule="$.at",
        replyListRule="$.replies",
        replyNameRule="$.nickname",
        replyContentRule="$.message",
        replyTimeRule="$.when",
    )
    para = copy.deepcopy(data)
    para.update(bookSourceName="阅海", bookSourceUrl=base + "/map")
    para["ruleReview"] = dict(
        reviewSummaryUrl="/map",
        summaryMap=True,
        indexBase=0,
        summaryListRule="$.counts",
        reviewDetailUrl="/map",
        detailMap=True,
        detailListRule="$.byParagraph",
        detailContentRule="$.text",
        replyListRule="$.replies",
    )
    empty = dict(
        data,
        bookSourceName="空规则",
        bookSourceGroup="段评",
        bookSourceUrl=base + "/empty",
        ruleReview={"enabled": True},
    )
    disabled = dict(
        data,
        bookSourceName="已关闭",
        bookSourceUrl=base + "/off",
        ruleReview=dict(data["ruleReview"], enabled=False),
    )
    script = dict(
        data,
        bookSourceName="网页",
        bookSourceUrl=base + "/js",
        ruleReview={"reviewUrl": "@js:{{chapterUrl}}", "contentRule": "$.body"},
    )
    return [html, data, para, empty, disabled, script]


def quoted_source(base):
    data = fixtures(base)[1]
    data.update(bookSourceName="灯塔回信", bookSourceUrl=base + "/quoted")
    data["ruleReview"].update(
        detailIdRule="$.key",
        reviewIdRule="$.chapterKey",
        replyCountRule="$.count",
        reviewQuoteUrl="/reply?id={{commentId}}&page={{page}}",
        replyPageSize=2,
    )
    return data


def routes():
    paragraphs = ["雾从海面升起，灯塔的灯依旧亮着。", "船只在黎明前靠岸。"]
    texts = [
        "我也想去看看那座灯塔。",
        "读到这里才明白，开头的那束光一直在等这艘船。\n再读一遍，连那封信的落款也有了新的意思。",
        "短短两句话，写出了整个清晨。",
        "你们注意到潮声了吗？",
        "".join(f"第{i}段，潮水退去，沙滩上留下一行脚印。\n" for i in range(1, 28))
        + "最后一行，灯塔熄了。",
        "结尾真好。",
    ]
    items = [
        dict(text=t, author=n, at="12 月 14 日")
        for n, t in zip(["阿青", "海盐", "小满", "暮色", "山海之间", "白帆"], texts)
    ]
    items[0]["replies"] = [
        dict(nickname="小满", message="一起去吧，听说退潮后能走到塔下。", when="今天"),
        dict(nickname="海盐", message="记得带上那封信。", when="昨天"),
        dict(message="  "),
    ]
    items[0].update(key="r/7&x", chapterKey=4500000001, count="3")
    items[1].update(replies=[], key="no", count=0)
    items[2].update(count=4)
    items[4]["replies"] = [dict(message=f"回复 {i}") for i in range(1, 24)]
    items[4].update(key="full", count=23)
    return {
        "/json/toc": {"items": [{"title": "第一章 海风", "url": "/json/1"}]},
        "/json/1": {"body": "\n\n".join(paragraphs)},
        "/counts?c=1": {
            "paragraphs": paragraphs,
            "counts": [{"index": 1, "key": "a/b", "count": 6}],
        },
        "/paragraph?id=a%2Fb": {"items": items},
        "/chapter/book/1?page=1": {"items": items[:3]},
        "/chapter/book/1?page=2": {"items": items[3:]},
        "/chapter/book/1?page=3": {"items": []},
        "/reply?id=r%2F7%26x&page=1": {"replies": items[0]["replies"][:2]},
        "/reply?id=r%2F7%26x&page=2": {
            "replies": [
                dict(nickname="船长", message="明早六点，码头见。", when="昨天")
            ]
        },
        "/reply?id=4500000001&page=1": {
            "replies": [dict(nickname="白帆", message="原来你们也看到了那束光。")]
        },
        "/map": {
            "counts": {"0": 2},
            "byParagraph": {
                "0": [
                    dict(text="甲", replies=[dict(text="回" * 6000 + "尾")]),
                    dict(text="长" * 6000 + "尾"),
                ]
            },
        },
        "/html/archive": '<h1><a href="/html/1">章节</a></h1>',
        "/html/bad": '<h1><a href="file:///wrong">章节</a></h1>',
        "/html/1": '<article class="comment"><b class="fn">林</b>'
        '<div class="comment-content"><p>甲</p><p>乙<br>丙</p></div></article>' * 21,
        "/html/thread": '<article class="comment"><b class="fn">林</b>'
        '<div class="comment-content">海风</div><ol class="children"><li class="response">'
        '<b class="fn">帆</b><div class="comment-content">甲<br>乙</div>'
        '<ol><li class="response"><div class="comment-content">丙</div></li></ol>'
        '</li></ol></article><article class="comment"><div class="comment-content">潮声</div></article>',
    }


def verify(command, base, pages):
    def call(op, **kw):
        reply = request(command, op, **kw)
        assert reply["ok"], reply
        return reply["result"]

    imported = call("import", sources=fixtures(base))
    assert not imported["errors"], imported

    def view(tag=None):
        return {s["name"]: s["source"] for s in call("source_view", filter=tag)}

    names = view()
    assert set(view("段评")) == {"灯塔故事", "阅海"}, call("source_view")
    assert set(view("章评")) == {"灯塔故事", "海岸连载"}
    fields = dict(
        source=names["灯塔故事"], url=base + "/json/1", book_url=base + "/json/book"
    )
    content = call("content", **fields)
    assert content["reviewFlags"] == 3, content
    marks = call("review_marks", **fields)
    end = len(content["body"].splitlines()[0].encode())
    assert marks["marks"] == [{"id": 1, "end": end, "count": 6}], marks
    items = call("reviews", **fields, paragraph=1, page=1)["items"]
    assert len(items) == 6 and items[4]["body"].endswith("灯塔熄了。")
    assert items[0]["replies"] == 2 and items[4]["replies"] == 23
    assert items[0]["inlineReplies"][0]["author"] == "小满"
    assert items[0]["inlineReplies"][1]["time"] == "昨天"
    assert items[4]["inlineReplies"][-1]["body"] == "回复 23"
    assert all(x["replies"] == 0 and "inlineReplies" not in x for x in items[1:4])
    for page in [1, 2, 3]:
        response = call("reviews", **fields, paragraph=0, page=page)
        assert response["batchSize"] == 3 and response["more"] == (page < 3)
        assert response["items"] == items[(page - 1) * 3 : page * 3]
    pages["/counts?c=1"]["paragraphs"][0] = "段落顺序有误"
    assert not request(command, "review_marks", **fields)["ok"]
    fields["source"] = names["阅海"]
    assert call("review_marks", **fields)["marks"][0]["id"] == 1
    mapped = call("reviews", **fields, paragraph=1, page=1)["items"]
    assert mapped[1]["body"] == "长" * 6000 + "尾"
    assert mapped[0]["inlineReplies"][0]["body"] == "回" * 6000 + "尾"
    assert not request(command, "reviews", **fields, paragraph=0, page=1)["ok"]
    fields.update(source=names["海岸连载"], url=base + "/html/1")
    for page, n in [(1, 20), (2, 1)]:
        result = call("reviews", **fields, paragraph=0, page=page)
        assert (
            len(result["items"]) == n
            and result["total"] == 21
            and result["more"] == (page == 1)
        )
        assert result["items"][-1]["body"] == "甲\n乙\n丙"
    fields["url"] = base + "/html/thread"
    result = call("reviews", **fields, paragraph=0, page=1)
    assert result["total"] == 2 and not result["more"]
    first, second = result["items"]
    assert first["body"] == "海风" and first["replies"] == 2
    assert second["body"] == "潮声" and second["replies"] == 0
    assert [r["body"] for r in first["inlineReplies"]] == ["甲\n乙", "丙"]
    assert first["inlineReplies"][0]["author"] == "帆"
    fields["url"] = base + "/html/archive"
    assert call("reviews", **fields, paragraph=0, page=1)["total"] == 21
    fields["url"] = base + "/html/bad"
    assert not request(command, "reviews", **fields, paragraph=0, page=1)["ok"]
    broken = fixtures(base)[0]
    broken["ruleReview"]["replyListRule"] = "@css:["
    call("import", sources=broken)
    fields["url"] = base + "/html/thread"
    first = call("reviews", **fields, paragraph=0, page=1)["items"][0]
    assert first["body"] == "海风" and first["replies"] == 0
    root = Path(__file__).resolve().parents[1]
    sample = json.loads(
        (root / "samples/评论书源/sources.json").read_text(encoding="utf-8")
    )
    jj = json.loads(
        (root / "tests/fixtures/jjwxc-mobile.json").read_text(encoding="utf-8")
    )
    result = call("import", sources=[*sample, jj])
    assert not result["errors"] and len(result["files"]) == len(sample) + 1
    assert set(view("段评")) - set(names) == {"第十三区", jj["bookSourceName"]}
    assert set(view("章评")) - set(names) == {
        jj["bookSourceName"],
        *(s["bookSourceName"] for s in sample if "reviewUrl" in s["ruleReview"]),
    }
    verify_remote(command, call, base, pages)
    print(
        "review rules: capabilities, marks, alignment, JSON, CSS, inline and remote replies, pages and long comments passed"
    )


def verify_remote(command, call, base, pages):
    def install(source):
        result = call("import", sources=source)
        assert not result["errors"], result
        return result["files"][0]

    pages["/counts?c=1"] = routes()["/counts?c=1"]
    source = quoted_source(base)
    fields = dict(
        source=install(source), url=base + "/json/1", book_url=base + "/json/book"
    )
    rows = call("reviews", **fields, paragraph=1, page=1)["items"]
    target = rows[0]["replyTo"]
    assert target == {"id": "r/7&x", "paragraphData": "a/b"}
    assert rows[0]["replies"] == 3 and "inlineReplies" not in rows[0]
    assert rows[1]["replies"] == rows[2]["replies"] == 0
    assert "replyTo" not in rows[4] and len(rows[4]["inlineReplies"]) == 23
    # No refetch of either the paragraph key or the parent list on a reply tap.
    del pages["/counts?c=1"], pages["/paragraph?id=a%2Fb"]
    thread = dict(fields, paragraph=1, reply_to=target)
    first = call("reviews", **thread, page=1)
    assert first["more"] and first["batchSize"] == 2
    assert [r["author"] for r in first["items"]] == ["小满", "海盐"]
    path = "/reply?id=r%2F7%26x&page=2"
    second = pages.pop(path)
    assert not request(command, "reviews", **thread, page=2)["ok"]
    pages[path] = second
    last = call("reviews", **thread, page=2)
    assert not last["more"] and last["items"][0]["body"] == "明早六点，码头见。"
    chapter = call("reviews", **fields, paragraph=0, page=1)["items"][0]
    assert chapter["replyTo"] == {"id": "4500000001", "paragraphData": "0"}
    reply = call("reviews", **fields, paragraph=0, page=1, reply_to=chapter["replyTo"])
    assert [r["author"] for r in reply["items"]] == ["白帆"]
    # Paragraph keys and comment ids are independent. A top-level JSON array
    # is a valid reply result, but "$" must not echo the parent as a reply.
    source["ruleReview"].update(
        reviewQuoteUrl="/thread/{{paraData}}?id={{commentId}}",
        replyListRule="$",
        replyContentRule="$.text",
    )
    fields["source"] = install(source)
    pages["/thread/a%2Fb?id=r%2F7%26x"] = [{"text": "回信"}]
    response = call("reviews", **fields, paragraph=1, page=1, reply_to=target)
    assert response["snapshot"] and response["items"][0]["body"] == "回信"
    assert call("reviews", **fields, paragraph=0, page=1)["items"][0]["replies"] == 0
    for bad in ("", "..", "a\nb", "x" * 513):
        assert not request(
            command,
            "reviews",
            **fields,
            paragraph=1,
            page=1,
            reply_to=dict(target, id=bad),
        )["ok"]

    # HTML metadata on the row itself. An unpaged thread may exceed the
    # native 100-comment array; only the visible batch is decoded there.
    html = fixtures(base)[0]
    html["ruleReview"].update(
        reviewIdRule="@css::scope@data-id",
        replyCountRule="@css::scope@data-count",
        reviewQuoteUrl="/responses/{{reviewId}}",
        replyListRule="@css:.response",
    )
    pages["/discussion"] = (
        '<article class="comment" data-id="8" data-count="123">'
        '<div class="comment-content">来信</div></article>'
    )
    pages["/responses/8"] = "".join(
        f'<div class="response"><b class="fn">帆</b><p class="comment-content">第{i}条</p></div>'
        for i in range(1, 124)
    )
    fields = dict(source=install(html), url=base + "/discussion", paragraph=0)
    parent = call("reviews", **fields, page=1)["items"][0]
    assert parent["replies"] == 123
    response = call("reviews", **fields, page=1, reply_to=parent["replyTo"])
    assert response["snapshot"] and not response["more"] and response["total"] == 123
    assert response["items"][-1]["body"] == "第123条"
    assert not request(
        command, "reviews", **fields, page=2, reply_to=parent["replyTo"]
    )["ok"]

    # Some sites use HTML parents but return JSON when opening a thread.
    html["ruleReview"].update(replyListRule="$.rows", replyContentRule="$.text")
    fields["source"] = install(html)
    pages["/responses/8"] = {"rows": [{"text": "回信来自另一种格式"}]}
    parent = call("reviews", **fields, page=1)["items"][0]
    mixed = call("reviews", **fields, page=1, reply_to=parent["replyTo"])
    assert mixed["items"][0]["body"] == "回信来自另一种格式"
    pages["/responses/8"] = {"rows": []}
    empty = call("reviews", **fields, page=1, reply_to=parent["replyTo"])
    assert empty["total"] == 0 and empty["items"] == [] and not empty["more"]

    # An invalid reply template must leave the parent readable.
    for template in (
        "/static",
        "https://{{commentId}}.example.org/",
        "@js:{{reviewId}}",
    ):
        html["ruleReview"]["reviewQuoteUrl"] = template
        fields["source"] = install(html)
        row = call("reviews", **fields, page=1)["items"][0]
        assert row["body"] == "来信" and "replyTo" not in row
        assert not request(
            command, "reviews", **fields, page=1, reply_to=parent["replyTo"]
        )["ok"]


if __name__ == "__main__":
    pages = routes()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            body = pages.get(self.path)
            if body is None:
                self.send_error(404)
                return
            html = isinstance(body, str)
            self.send_response(200)
            self.send_header(
                "Content-Type",
                ("text/html" if html else "application/json") + "; charset=utf-8",
            )
            self.end_headers()
            self.wfile.write(
                (body if html else json.dumps(body, ensure_ascii=False)).encode()
            )

    with (
        TemporaryDirectory() as state,
        ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server,
    ):
        Thread(target=server.serve_forever, daemon=True).start()
        try:
            verify(
                [sys.argv[1], state], "http://127.0.0.1:%s" % server.server_port, pages
            )
        finally:
            server.shutdown()
