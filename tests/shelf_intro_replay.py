"""Replay original and alternate intros, then reopen with the source offline."""

import argparse
from http.server import ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread

from source_replay import AUTHOR, BOOK, ReplayHandler, make_sources, request


class IntroPages(ReplayHandler):
    primary = "<p>海风吹过<b>灯塔</b>。</p><p>一封来信。&amp; 回声</p><script>hidden</script>"
    routes = {
        **ReplayHandler.routes,
        "/json/primary": {"title": BOOK, "writer": AUTHOR, "toc": "toc", "intro": primary},
        "/json/no-intro": ReplayHandler.routes["/json/book"],
        "/json/other-author": {"title": BOOK, "writer": "另一位作者", "toc": "toc"},
        "/html/intro-search": f'<div class="result"><a class="name" href="wrong">{BOOK}</a></div>'
                              f'<div class="result"><a class="name" href="right">{BOOK}</a></div>',
        "/html/wrong": f'<h1>{BOOK}</h1><span class="author">同名书作者</span>'
                       '<div class="intro">另一部作品的简介</div>',
        "/html/right": f'<h1>{BOOK}</h1><span class="author">{AUTHOR}</span>'
                       '<div class="intro">备用书源的简介</div>',
    }


def verify(worker, state):
    command = [str(worker.resolve()), state]

    def call(op, **args):
        reply = request(command, op, **args)
        assert reply["ok"], (op, reply)
        return reply["result"]

    with ThreadingHTTPServer(("127.0.0.1", 0), IntroPages) as server:
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            origin = f"http://127.0.0.1:{server.server_port}"
            alternate, primary = make_sources(origin)
            alternate["searchUrl"] = f"{origin}/html/intro-search"
            alternate["ruleBookInfo"]["intro"] = "@css:.intro@text"
            primary["ruleBookInfo"]["intro"] = "$.intro"
            _, source = call("import", sources=[alternate, primary])["files"]

            def add(path, author=AUTHOR):
                book = call("add_book", book={"name": BOOK, "author": author, "source": source,
                                             "bookUrl": origin + path, "tocUrl": origin + "/json/toc"})
                return dict(id=book["id"], binding=book["bindingId"])

            direct = add("/json/primary")
            assert call("shelf_intro", **direct) == {}
            call("mark_book_opened", **direct)
            original = call("shelf_intro", **direct)
            assert original == {"intro": "海风吹过灯塔。 一封来信。& 回声"}, original
            matched = add("/json/no-intro")
            call("mark_book_opened", **matched)
            fallback = call("shelf_intro", **matched)
            assert fallback == {"intro": "备用书源的简介"}, fallback
            mismatch = add("/json/other-author", "另一位作者")
            call("mark_book_opened", **mismatch)
            assert call("shelf_intro", **mismatch) == {}
            obsolete = request(command, "shelf_intro", id=direct["id"], binding=matched["binding"])
            assert not obsolete["ok"], obsolete
        finally:
            server.shutdown()
            thread.join()

    assert call("shelf_intro", **direct) == original
    assert call("shelf_intro", **matched) == fallback


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-intro-") as state:
        verify(args.worker, state)
    print("Shelf intro original, alternate, author match, binding check and offline cache passed")
