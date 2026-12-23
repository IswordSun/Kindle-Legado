"""Exercise source chapter artwork, including an offline reopen and a failed refresh."""

import argparse
from base64 import b64encode
from collections import Counter
from contextlib import contextmanager
from html import escape
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
from struct import pack
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import urlsplit
from zlib import compress, crc32

from source_replay import ReplayHandler, make_sources, request


BOOK = "图片章题回放"
CATALOG_TITLE = "目录中的章名"
TEXT_TITLE = "海港夜航"
BODY = "雨停了。\n海面亮起一盏灯。"


def make_art(border_shade=120, *, bmp=False):
    def chunk(tag, data):
        block = tag + data
        return pack(">I", len(data)) + block + pack(">I", crc32(block))

    width, height = 360, 96
    rows = bytearray()
    for y in range(height):
        rows.append(0)
        for x in range(width):
            # Four black diamonds inside a gray rectangular border.
            diamond = abs((x % 90) - 45) + abs(y - 48) < 29
            border = x < 4 or x >= width - 4 or y < 4 or y >= height - 4
            rows.append(0 if diamond else border_shade if border else 255)
    if bmp:
        # 24-bit, bottom-up rows. At this width every row is already DWORD aligned.
        pixels = bytearray()
        for y in reversed(range(height)):
            start = y * (width + 1) + 1
            for value in rows[start:start + width]:
                pixels.extend((value, value, value))
        return (pack("<2sIHHI", b"BM", 54 + len(pixels), 0, 0, 54)
                + pack("<IiiHHIIiiII", 40, width, height, 1, 24, 0, len(pixels), 0, 0, 0, 0)
                + pixels)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", pack(">IIBBBBB", width, height, 8, 0, 0, 0, 0))
            + chunk(b"IDAT", compress(rows)) + chunk(b"IEND", b""))


ART = make_art()
ART_B64 = b64encode(ART).decode("ascii")


def art_source(origin):
    source = make_sources(origin)[0]
    source.update(bookSourceName=BOOK, bookSourceUrl=origin + "/art",
                  searchUrl=origin + "/art/search?q={{key}}&page={{page}}",
                  header='{"X-Title-Fixture":"artwork"}')
    source["ruleContent"].update(content="@css:article@text", nextContentUrl="@css:.next@href",
                                 title="@css:h2@text")
    return source


class ArtHandler(ReplayHandler):
    def do_GET(self):
        path = urlsplit(self.path).path
        self.server.visits[path] += 1
        result = self.server.images.get(path)
        if result is not None:
            self.server.requests.append((path, self.headers.get("Referer"), self.headers.get("X-Title-Fixture")))
            self.send_response(200)
            self.send_header("Content-Type", "image/bmp" if result.startswith(b"BM") else "image/png")
            self.send_header("Content-Length", str(len(result)))
            self.end_headers()
            self.wfile.write(result)
            return
        self.routes = self.server.routes
        super().do_GET()


@contextmanager
def art_server():
    with ThreadingHTTPServer(("127.0.0.1", 0), ArtHandler) as server:
        origin = f"http://127.0.0.1:{server.server_port}"
        server.routes = {
            "/art/search": f'<div class="result"><a class="name" href="book">{BOOK}</a><span class="author">测试作者</span></div>',
            "/art/book": f'<h1>{BOOK}</h1><span class="author">测试作者</span><a class="toc" href="toc">目录</a>',
            "/art/toc": f'<div class="chapter"><a class="title" href="first">{CATALOG_TITLE}</a></div>'
                        '<div class="chapter"><a class="title" href="embedded">嵌入图题</a></div>',
            "/art/first": f'<h2>{TEXT_TITLE}{origin}/art/heading.png</h2><article>雨停了。</article>'
                          '<a class="next" href="tail">下一页</a>',
            "/art/tail": '<article>海面亮起一盏灯。</article>',
            "/art/embedded": f'<h2>data:image/png;base64,{ART_B64}</h2><article>灯火仍然明亮。</article>',
        }
        server.images = {"/art/heading.png": ART, "/art/broken.png": b"this does not contain a PNG"}
        server.visits = Counter()
        server.requests = []
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server, origin
        finally:
            server.shutdown()
            thread.join()


def verify(command, origin, server):
    def get(op, **fields):
        reply = request(command, op, **fields)
        assert reply["ok"], (op, reply)
        return reply["result"]

    source, = get("import", sources=art_source(origin))["files"]
    toc = dict(source=source, url=origin + "/art/toc", book_url=origin + "/art/book")
    chapters = get("toc", **toc)
    assert [chapter["name"] for chapter in chapters] == [CATALOG_TITLE, "嵌入图题"]
    first = dict(toc, url=chapters[0]["url"], toc_url=toc["url"], next=chapters[1]["url"])
    initial = {"body": BODY, "chapterPageTitle": TEXT_TITLE, "chapterTitleImageBase64": ART_B64}
    assert get("content", cache_only=True, **first) == {"cached": True}
    assert get("content", cached_read=True, **first) == initial
    assert server.requests == [("/art/heading.png", first["url"], "artwork")], server.requests
    assert server.visits["/art/tail"] == 1

    first_page = server.routes["/art/first"]
    options = ',{"style":"TEXT","width":"64"}'
    with_options = first_page.replace("heading.png", "heading.png" + options)
    server.routes["/art/first"] = with_options
    inline = dict(initial, chapterTitleImageOptions={"inline": True, "width": 64})
    assert get("content", refresh=True, **first) == inline
    assert get("content", cached_read=True, **first) == inline
    assert server.requests[-1] == ("/art/heading.png", first["url"], "artwork")

    server.images.pop("/art/heading.png")
    server.routes["/art/first"] = with_options.replace("雨停了", "雨又停了").replace(
        '"style":"TEXT","width":"64"', '"style":"center","width":"60%"')
    refreshed = dict(initial, body=BODY.replace("雨停了", "雨又停了"),
                     chapterTitleImageOptions={"inline": False, "width": -60})
    assert get("content", refresh=True, **first) == refreshed
    assert get("content", cached_read=True, **first) == refreshed

    server.routes["/art/first"] = first_page.replace("heading.png", "broken.png")
    assert get("content", refresh=True, **first) == {"body": BODY, "chapterPageTitle": TEXT_TITLE}
    assert get("toc", **toc) == chapters

    embedded = dict(first, url=chapters[1]["url"], next=chapters[1]["url"])
    server.routes["/art/embedded"] = server.routes["/art/embedded"].replace(
        "</h2>", ',{"width":48}</h2>')
    expected = {"body": "灯火仍然明亮。", "chapterTitleImageBase64": ART_B64,
                "chapterTitleImageOptions": {"width": 48}}
    assert get("content", **embedded) == expected
    return embedded, expected


def verify_actions(command, origin, server):
    source = art_source(origin)
    source["jsLib"] = "function previewCover(path) { java.showPhoto(path); }"
    source_id, = request(command, "import", sources=source)["result"]["files"]
    preview = make_art(92)
    server.images.update({"/art/detail.png": preview, "/art/heading.png": ART})
    book = origin + "/art/book"
    first = origin + "/art/first"
    content = dict(source=source_id, url=first, book_url=book, toc_url=origin + "/art/toc",
                   next=origin + "/art/embedded")
    action = dict(content, chapter_name=CATALOG_TITLE, chapter_index=0,
                  book_name="海岸", book_author="林", chapter_vip=True)

    def set_script(path, script, artwork_url=None):
        image = (artwork_url or origin + "/art/heading.png") + "," + json.dumps({
            "style": "text", "click": script,
        }, ensure_ascii=False)
        server.routes[path] = f"<h2>{TEXT_TITLE}{escape(image)}</h2><article>雨停了。</article>"
        reply = request(command, "content", refresh=True, **dict(content, url=origin + path))
        assert reply["ok"], reply
        token = reply["result"]["chapterTitleImageAction"]
        assert len(token) == 32 and script not in json.dumps(reply)
        return token

    token = set_script("/art/first", f"""
        if (book.bookUrl !== '{book}' || chapter.url !== '{first}' ||
            book.name !== '海岸' || book.author !== '林' || !chapter.isVip ||
            nextChapterUrl !== '{origin}/art/embedded' ||
            chapter.title !== '{CATALOG_TITLE}' || chapter.index !== 0 ||
            !result.startsWith('{origin}/art/heading.png,')) throw new Error('wrong reading context');
        previewCover('detail.png');
    """)
    assert server.visits["/art/detail.png"] == 0
    assert request(command, "chapter_title_photo", **action, action="0" * 32)["result"] == {}
    assert server.visits["/art/detail.png"] == 0
    result = request(command, "chapter_title_photo", **action, action=token)
    assert result == {"ok": True, "result": {"chapterTitleImageBase64": b64encode(preview).decode()}}, result
    assert server.requests[-1] == ("/art/detail.png", first, "artwork"), server.requests

    failure = set_script("/art/first", "java.showBrowser(baseUrl, '<p>photo</p>')")
    reply = request(command, "chapter_title_photo", **action, action=failure)
    assert not reply["ok"] and reply["errorCode"] == "WEBVIEW_REQUIRED", reply
    assert request(command, "chapter_title_photo", **action, action=token)["result"] == {}
    original = set_script("/art/first", "java.showPhoto(result)")
    embedded = set_script("/art/embedded", "java.showPhoto(result)", f"data:image/png;base64,{ART_B64}")
    return [(action, original), (dict(action, url=origin + "/art/embedded"), embedded)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-title-art-") as state:
        command = [str(args.worker.resolve()), state]
        with art_server() as (server, origin):
            embedded, expected = verify(command, origin, server)
            first = dict(embedded, url=origin + "/art/first", next=embedded["url"])
            with art_server() as (assets, asset_origin):
                server.routes["/art/first"] = server.routes["/art/first"].replace(
                    origin + "/art/broken.png", asset_origin + "/art/heading.png")
                cross_origin = request(command, "content", refresh=True, **first)
                assert cross_origin["ok"] and cross_origin["result"]["chapterTitleImageBase64"] == ART_B64
                assert assets.requests == [("/art/heading.png", origin, None)], assets.requests
        offline = request(command, "content", cached_read=True, **embedded)
        assert offline["ok"] and offline["result"] == expected, offline
        with art_server() as (server, origin):
            actions = verify_actions(command, origin, server)
        for action, token in actions:
            visits = server.visits.copy()
            assert request(command, "chapter_title_photo", **action, action=token) == {"ok": True, "result": {}}
            assert server.visits == visits
    print("Remote and embedded chapter artwork, layout options, offline cache, refresh, and text fallback passed")
    print("Click scripts, cached identity, JS context, alternate photos, and offline reuse passed")


if __name__ == "__main__":
    main()
