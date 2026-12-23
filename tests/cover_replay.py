"""Check cover priority, exact author matching, and replacement of a broken cache."""

import argparse
from collections import Counter
from hashlib import md5
from http.server import ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import urlsplit

from source_replay import AUTHOR, BOOK, ReplayHandler, make_sources, request


PNG = (Path(__file__).resolve().parents[1] / "device/assets/launch-icon.png").read_bytes()
BROKEN_JPEG = b"\xff\xd8\xff\xe0\x00\x10JFIF\x00"


class CoverPages(ReplayHandler):
    primary = ReplayHandler.routes["/html/book"]
    routes = {
        **ReplayHandler.routes,
        "/html/book": primary + '<img src="/broken.jpg">',
        "/html/preferred": primary + '<img src="/primary.png">',
        "/html/missing": primary,
        "/cover-search": {"items": [
            {"title": BOOK, "writer": "同名书的其他作者", "url": "/wrong", "cover": "/wrong.png"},
            {"title": BOOK, "writer": "", "url": "/json/book", "cover": "/correct.png"},
        ]},
    }

    def do_GET(self):
        path = urlsplit(self.path).path
        self.server.visits[path] += 1
        if path in ("/broken.jpg", "/primary.png", "/wrong.png", "/correct.png"):
            data = BROKEN_JPEG if path.endswith(".jpg") else PNG
            self.send_response(200)
            self.send_header("Content-Type", "image/jpeg" if path.endswith(".jpg") else "image/png")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        else:
            super().do_GET()


def verify(worker, state, server):
    origin = f"http://127.0.0.1:{server.server_port}"
    primary, alternate = make_sources(origin)
    primary["ruleBookInfo"]["coverUrl"] = "@css:img@src"
    alternate["searchUrl"] = origin + "/cover-search?q={{key}}&page={{page}}"
    alternate["ruleSearch"]["coverUrl"] = "$.cover"
    command = [str(worker.resolve()), state]

    def require(op, **args):
        result = request(command, op, **args)
        assert result["ok"], result
        return result["result"]

    source, _ = require("import", sources=[primary, alternate])["files"]
    cache = Path(state, "reader/cache/covers")

    def expected(path):
        return md5((origin + path).encode()).hexdigest() + ".png"

    preferred = require("detail", source=source, url=origin + "/html/preferred", fetch_cover=True)
    assert preferred["coverFile"] == expected("/primary.png")
    assert server.visits["/cover-search"] == 0

    old_cover = "0" * 32 + ".jpg"
    (cache / old_cover).write_bytes(BROKEN_JPEG)
    saved = require("add_book", book=dict(name=BOOK, author=AUTHOR, source=source,
                                         bookUrl=origin + "/html/book", tocUrl=origin + "/html/toc",
                                         coverFile=old_cover))
    args = dict(id=saved["id"], binding=saved["bindingId"])
    found = require("shelf_cover", **args)
    assert found == {"coverFile": expected("/correct.png")}
    assert (cache / found["coverFile"]).read_bytes() == PNG
    assert require("shelf") == [dict(saved, **found)]
    assert server.visits["/broken.jpg"] == server.visits["/json/book"] == 1
    assert not server.visits["/wrong.png"] and not server.visits["/wrong"]

    visits = server.visits.copy()
    assert require("shelf_cover", **args) == found
    assert server.visits == visits
    missing = require("detail", source=source, url=origin + "/html/missing", fetch_cover=True)
    assert missing["coverFile"] == found["coverFile"]
    assert missing["bookUrl"] == origin + "/html/missing"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-cover-replay-") as state:
        with ThreadingHTTPServer(("127.0.0.1", 0), CoverPages) as server:
            server.visits = Counter()
            thread = Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                verify(args.worker, state, server)
            finally:
                server.shutdown()
                thread.join()
    print("Cover priority, exact author matching, broken-cache replacement and offline reuse passed")


if __name__ == "__main__":
    main()
