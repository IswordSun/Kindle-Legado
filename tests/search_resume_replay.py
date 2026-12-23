"""Verify same-page retries, previews, and search-source continuation by counting requests."""

import argparse
from collections import Counter
from contextlib import contextmanager
import json
from pathlib import Path
import select
import subprocess
from tempfile import TemporaryDirectory
from urllib.parse import quote, urlsplit

from search_replay import SearchHandler, search_server
from source_replay import AUTHOR, BOOK, KEYWORD, make_sources, request


class ResumeHandler(SearchHandler):
    def do_GET(self):
        path = urlsplit(self.path).path
        if path == "/retry/search" and not self.server.recovered:
            self.server.visits[path] += 1
            self.send_error(401)
            return
        count = {"/many/search": 40, "/left/search": 600, "/right/search": 600,
                 "/empty/search": 0, "/retry/search": 1}.get(path)
        if count is not None:
            self.routes = {path: "".join(
                f'<div class="result"><a class="name" href="book-{i}">{BOOK}</a>'
                f'<span class="author">{AUTHOR}</span></div>' for i in range(count))}
        super().do_GET()


def source(origin, path, title):
    html = make_sources(origin)[0]
    return dict(html, bookSourceUrl=origin + "/" + path, bookSourceName=title,
                searchUrl=html["searchUrl"].replace("/html/search", f"/{path}/search"))


@contextmanager
def fixture(worker, paths, *, switch=False):
    with TemporaryDirectory() as state, search_server(handler=ResumeHandler) as server:
        server.recovered = False
        origin = f"http://127.0.0.1:{server.server_port}"
        command = [str(worker.resolve()), state]
        specs = [source(origin, path, f"{i:02}-{path}") for i, path in enumerate(paths)]
        if switch:
            # ReplayHandler accepts a fixed keyword even when the device looks
            # up the full title. Keep the actual title for alternate matching.
            for spec in specs:
                spec["searchUrl"] = spec["searchUrl"].replace("{{key}}", quote(KEYWORD))
        files = request(command, "import", sources=specs)["result"]["files"]
        yield command, server, files, origin


def find(command, **fields):
    query = dict(op="search_sources", key=KEYWORD, page=1, preview=True)
    response = request(command, **{**query, **fields})
    assert response["ok"], response
    return response["result"]


def visits(server, **counts):
    expected = Counter({f"/{key}/search": n for key, n in counts.items()})
    assert server.visits == expected, (server.visits, expected)


def stop_at_preview(command):
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as job:
        try:
            job.stdin.write(json.dumps(dict(op="search_sources", key=KEYWORD, page=1, preview=True)).encode())
            job.stdin.close()
            assert select.select([job.stdout], [], [], 6)[0]
            frame = json.loads(job.stdout.readline())["result"]
            assert frame["preview"] and job.poll() is None, frame
            return frame
        finally:
            if job.poll() is None:
                job.kill()


def preview_resume(worker):
    with fixture(worker, ["late", "html", "empty", "many", "retry"]) as (command, server, files, _):
        early = stop_at_preview(command)
        assert len(early["books"]) == 32 and early["books"][0]["source"] == files[1]
        visits(server, late=1, html=1, empty=1, many=1, retry=1)
        server.release_slow.set()
        rest = find(command, sourceResume=early["sourceResume"])
        visits(server, late=2, html=1, empty=1, many=2, retry=1)
        assert rest["successful"] == 4 and rest["loginRequired"] == 1 and not rest["unfinished"]
        assert len(rest["books"]) == 41
        server.recovered = True
        recovered = find(command, sourceResume=rest["sourceResume"])
        visits(server, late=2, html=1, empty=1, many=2, retry=2)
        assert recovered["successful"] == 5 and recovered["failed"] == 0
        assert "sourceResume" not in recovered and "loginRequired" not in recovered
        assert [b["source"] for b in recovered["books"]] == [files[4]]
        books = early["books"] + rest["books"] + recovered["books"]
        assert len({(book["source"], book["bookUrl"]) for book in books}) == 43
        print("Interrupted preview: 43 distinct books, complete and empty sources queried once")


def isolation(worker):
    with fixture(worker, ["html", "retry", "empty"]) as (cmd, server, files, origin):
        token = find(cmd)["sourceResume"]
        server.recovered = True
        for changes in [dict(page=2), dict(key="另一本"), dict(sourceResume="0" * len(token)),
                        dict(sourceResume=token[:-1] + "x"), dict(sourceResume="错误")]:
            server.visits.clear()
            find(cmd, **{"sourceResume": token, **changes})
            visits(server, html=1, empty=1, retry=1)
        assert request(cmd, "set_source", source=files[0], enabled=False)["ok"]
        assert request(cmd, "import", sources=[source(origin, "json", "00-json")])["ok"]
        server.visits.clear()
        result = find(cmd, sourceResume=token, sourceOffset=2)
        visits(server, json=1, empty=1, retry=1)
        assert result["successful"] == 3 and result["total"] == 3
        print("Page, keyword, malformed state and reordered enabled sources reset the cursor")


def large_page(worker):
    with fixture(worker, ["left", "right"]) as (command, server, files, _):
        first = find(command)
        assert first["unfinished"] == 1 and len(first["books"]) == 600
        assert not first["truncated"]
        last = find(command, sourceResume=first["sourceResume"])
        assert last["successful"] == 2 and "sourceResume" not in last
        assert not last["truncated"] and not last["unfinished"]
        combined = first["books"] + last["books"]
        assert Counter(b["source"] for b in combined) == Counter({s: 600 for s in files})
        assert len({b["bookUrl"] for b in combined}) == 1200
        print("1,200 results across two sources delivered without truncation")


def switch_resume(worker):
    with fixture(worker, ["json", "html", "retry"], switch=True) as (command, server, files, origin):
        book = dict(name=BOOK, author=AUTHOR, source=files[0], bookUrl=origin + "/json/book",
                    tocUrl=origin + "/json/toc")
        saved = request(command, "add_book", book=book)["result"]
        args = dict(op="switch_sources", id=saved["id"])
        first = request(command, **args)["result"]
        assert first["loginRequired"] == 1
        assert [b["source"] for b in first["books"]] == [files[1]]
        server.recovered = True
        last = request(command, **args, sourceResume=first["sourceResume"])["result"]
        visits(server, html=1, retry=2)
        assert last["successful"] == 2 and last["failed"] == 0 and "sourceResume" not in last
        assert [b["source"] for b in last["books"]] == [files[2]]
        assert request(command, "shelf")["result"] == [saved]
        print("Alternate source lookup retried only the failed source and left the shelf unchanged")


def deadline(worker):
    # Two waves of four timeouts put /late/search just beyond the whole-search
    # deadline. Later sources finish out of order while that request is pending.
    paths = [f"slow/{n}" for n in range(8)] + ["late", "html", "empty", "retry"]
    with fixture(worker, paths) as (cmd, server, files, _):
        query = dict(op="search_sources", key=KEYWORD, page=1, preview=True)
        output = subprocess.run(cmd, input=json.dumps(query).encode(), stdout=subprocess.PIPE,
                                timeout=34, check=True).stdout
        first = json.loads(output.splitlines()[-1])["result"]
        assert first["successful"] == 2 and first["unfinished"] == 1, first
        assert first["failed"] == 9 and first["loginRequired"] == 1
        assert [b["source"] for b in first["books"]] == [files[9]]
        prior = server.visits.copy()
        server.release_slow.set()
        last = find(cmd, sourceResume=first["sourceResume"])
        assert server.visits == prior + Counter({"/late/search": 1}), server.visits
        assert last["unfinished"] == 0 and last["successful"] == 3
        assert last["failed"] == 9 and last["loginRequired"] == 1
        assert [b["source"] for b in last["books"]] == [files[8]]
        print("After the 24s deadline only the pending source was requested again")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    for test in [preview_resume, isolation, large_page, switch_resume, deadline]:
        test(args.worker)
