"""Keep Legado volume headings with their chapters without opening them as text."""

import argparse
from hashlib import md5
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import urlsplit

from source_replay import CHAPTERS, KEYWORD, ReplayHandler, make_sources, request


class VolumeReplay(ReplayHandler):
    routes = {
        **ReplayHandler.routes,
        "/html/toc": (
            '<div class="entry"><a class="title" href="volume-1">第一卷</a><i class="volume">true</i></div>'
            f'<div class="entry"><a class="title" href="chapter-1">{CHAPTERS[0][0]}</a></div>'
            '<a class="next" href="toc-2">下一页</a>'
        ),
        "/html/toc-2": (
            '<div class="entry"><span class="title">第二卷</span><i class="volume">true</i></div>'
            f'<div class="entry"><a class="title" href="chapter-2">{CHAPTERS[1][0]}</a></div>'
        ),
        "/reverse/search": ReplayHandler.routes["/html/search"],
        "/reverse/book": ReplayHandler.routes["/html/book"],
        "/reverse/toc": (
            '<div class="entry"><a class="title" href="/html/chapter-1">第二卷</a><i class="volume">true</i></div>'
            f'<div class="entry"><a class="title" href="/html/chapter-2">{CHAPTERS[1][0]}</a></div>'
            '<div class="entry"><span class="title">第一卷</span><i class="volume">true</i></div>'
            f'<div class="entry"><a class="title" href="/html/chapter-1">{CHAPTERS[0][0]}</a></div>'
        ),
        "/html/volume-1": "<aside>卷说明</aside>",
    }

    def do_GET(self):
        self.server.visits.append(urlsplit(self.path).path)
        super().do_GET()


def source_rule(origin, reverse=False):
    rule = make_sources(origin)[0]
    if reverse:
        rule.update(bookSourceName="倒序分卷", bookSourceUrl=origin + "/reverse")
        rule["searchUrl"] = rule["searchUrl"].replace("/html/search", "/reverse/search")
    rule["ruleToc"] = {
        "chapterList": "-@css:.entry" if reverse else "@css:.entry",
        "chapterName": "@css:.title@text",
        "chapterUrl": "@css:a.title@href",
        "isVolume": "@css:.volume@text",
        "nextTocUrl": "@css:.next@href",
    }
    return rule


def verify(worker, directory, server):
    origin = f"http://127.0.0.1:{server.server_port}"
    command = [str(worker.resolve()), directory]

    def ask(op, **fields):
        result = request(command, op, **fields)
        assert result["ok"], (op, result)
        return result["result"]

    for reverse in (False, True):
        source, = ask("import", sources=source_rule(origin, reverse))["files"]
        [hit] = ask("search", source=source, key=KEYWORD, page=1)
        detail = ask("detail", source=source, url=hit["bookUrl"])
        toc = detail["tocUrl"]
        chapters = ask("toc", source=source, url=toc)
        expected = [(title, origin + f"/html/chapter-{i}", ("第一卷", "第二卷")[i - 1])
                    for i, (title, _) in enumerate(CHAPTERS, 1)]
        assert [(row["name"], row["url"], row.get("volumeTitle")) for row in chapters] == expected, chapters
        fetched = server.visits[:]
        assert ask("toc", source=source, url=toc) == chapters
        assert server.visits == fetched
        for i, row in enumerate(chapters):
            next_url = chapters[(i + 1) % len(chapters)]["url"]
            body = ask("content", source=source, url=row["url"], next=next_url)["body"]
            assert body == CHAPTERS[i][1]
        if not reverse:
            fetched = server.visits[:]
            key = f"kindle:{len(source)}:{source}{toc}"
            [catalog] = Path(directory).rglob(md5(key.encode()).hexdigest() + ".json")
            previous = [{"title": row["name"], "url": row["url"]} for row in chapters]
            previous.insert(0, {"title": "第一卷", "url": origin + "/html/volume-1", "isVolume": True})
            catalog.write_text(json.dumps(previous, ensure_ascii=False))
            catalog.with_suffix(".provenance").unlink()
            reopened = ask("toc", source=source, url=toc)
            assert [(row["name"], row["url"]) for row in reopened] == [item[:2] for item in expected]
            assert server.visits == fetched
    assert "/html/volume-1" not in server.visits


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-volume-toc-") as state, \
            ThreadingHTTPServer(("127.0.0.1", 0), VolumeReplay) as server:
        server.visits = []
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            verify(args.worker, state, server)
        finally:
            server.shutdown()
            thread.join()
    print("Volume headings, reverse catalogs, cached catalogs, and chapter bodies passed")


if __name__ == "__main__":
    main()
