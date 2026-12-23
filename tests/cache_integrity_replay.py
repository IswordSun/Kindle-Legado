"""Damaged revision records must not make a partial chapter or catalog readable."""
from argparse import ArgumentParser
from hashlib import md5
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from catalog_updates_replay import run
from download_check_replay import build_queue
from link_resolution_replay import site
from source_replay import make_sources, request


def verify(command, http, origin, progress, edit, drive):
    rule = make_sources(origin)[0]
    rule["ruleToc"] = dict(chapterList="@css:a", chapterName="@text", chapterUrl="@href")
    source, = run(command, "import", sources=rule)["files"]
    book = run(command, "add_book", book=dict(source=source, name="潮汐", author="青禾",
                                            bookUrl=origin+"/book", tocUrl=origin+"/list"))
    key = dict(source=source, book_url=book["bookUrl"], toc_url=book["tocUrl"])
    toc = dict(source=source, book_url=book["bookUrl"], url=book["tocUrl"])
    urls = [origin+f"/{n}" for n in range(1, 5)]
    first = md5(urls[0].encode()).hexdigest()
    expected = "潮汐第一章，归航。"
    http.routes["/list"] = "".join(f'<a href="/{n}">第{n}章</a>' for n in range(1, 5))
    for n in range(2, 5):
        http.routes[f"/{n}"] = f"<article>第{n}章正文</article>"
    http.routes["/1"] = f"<article>{expected}</article>"
    catalog = run(command, "toc", **toc)
    assert len(catalog) == 4
    http.calls.clear()
    bookmark = json.dumps(dict(version=1, source=source, toc=key["toc_url"], chapter=urls[0],
                               document="sample", offset=3, px=42)).encode()

    def act(op, state, done, calls, limited=False):
        fields = [book["id"], source, key["book_url"], key["toc_url"], op, "0"]
        output = drive(fields, bookmark, limited)
        row = output.strip().splitlines()[-1].split()
        assert row[:6] == ["RESULT", state, "0", "0", str(done), "4"], output
        assert http.calls == calls, (http.calls, calls)
        http.calls.clear()
        return output

    def check(flags, state):
        assert run(command, "check_cached", **key, urls=urls)["ready"] == flags
        info = run(command, "shelf_details", id=book["id"], binding=book["bindingId"], progress=progress)
        assert info["cached"] == flags.count("1") and info["continuous"] == len(flags.split("0")[0]), info
        assert run(command, "cache_info", kind="content", **key, url=urls[0])["state"] == state
        body = run(command, "content", **key, url=urls[0], cached_read=True)
        assert body == ({"body": expected} if flags[0] == "1" else {"missing": True}), body
        assert not http.calls, http.calls

    act("cancel", "cancelled", 1, ["/1"])
    check("1000", "current")
    for bad in (b"", b"[]", b"[" + b" "*1024 + b"]", b"[{"):
        edit(first+".provenance", bad)
        check("0000", "damaged")
    edit(first+".txt", "残句".encode())
    check("0000", "damaged")
    # Publishing a new record succeeds but storing its much larger body fails.
    # The old partial text still cannot be accepted on the next launch.
    http.routes["/1"] = "<article>" + expected*10000 + "</article>"
    failed = act("resume", "failed", 0, ["/1"], limited=True)
    print("Write failure:", failed.splitlines()[-1])
    act("inspect", "failed", 0, [])
    check("0000", "damaged")
    http.routes["/1"] = f"<article>{expected}</article>"
    act("resume", "complete", 4, ["/1", "/2", "/3", "/4"])
    check("1111", "current")
    edit(first+".provenance", None)
    check("1111", "unknown")
    act("start", "complete", 4, [])
    print("Truncated body rejected after failed repair, fresh recovery and legacy reads passed")

    # A parseable first row alone must not replace the full table of contents.
    edit("catalog", None)
    assert run(command, "cache_info", kind="toc", **toc)["state"] == "damaged"
    original = http.routes.pop("/list")
    assert not request(command, "toc", **toc)["ok"]
    assert http.calls == ["/list"], http.calls
    http.routes["/list"] = original
    assert run(command, "toc", **toc) == catalog
    assert http.calls == ["/list", "/list"]
    http.calls.clear()
    assert run(command, "cache_info", kind="toc", **toc)["state"] == "current"
    check("1111", "unknown")
    print("Partial catalog rejected during outage and all four entries recovered")
    return key, toc, catalog, expected


def offline(command, origin, key, toc, catalog, expected):
    assert run(command, "toc", **toc) == catalog
    for n in range(1, 5):
        cached = run(command, "content", **key, url=origin+f"/{n}", cached_read=True)
        assert cached["body"] == (expected if n == 1 else f"第{n}章正文")
    print("Stopped source: full catalog and all four chapters readable")


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument("--queue", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        os.environ.update(KL_SOURCE_CACHE=tmp+"/cache", KL_SOURCE_SESSION=tmp+"/session")
        command = [args.worker.resolve(), root/"state"]
        queue = args.queue or root/"queue"
        if not args.queue:
            build_queue("download_window", queue)
        progress = root/"progress"
        progress.mkdir()

        def edit(name, data):
            if name == "catalog":
                file, = command[1].rglob("chapters/*.json")
                file.write_text(json.dumps(json.loads(file.read_text())[:1]))
                file.with_suffix(".provenance").write_bytes(b"[")
            else:
                file, = command[1].rglob(name)
                if data is None:
                    file.unlink()
                else:
                    file.write_bytes(data)

        def drive(fields, bookmark, limited):
            saved = progress/(fields[0]+".json")
            if not saved.exists():
                saved.write_bytes(bookmark)
            cmd = [queue.resolve(), *command, progress, *fields]
            if limited:
                cmd = [sys.executable, "-c", """
import os, resource, signal, sys
resource.setrlimit(resource.RLIMIT_FSIZE, (65536, 65536))
signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
os.execv(sys.argv[1], sys.argv[1:])
""", *cmd]
            output = subprocess.check_output(cmd, text=True, timeout=70)
            assert saved.read_bytes() == bookmark
            assert not list(command[1].rglob("*.tmp"))
            return output

        with site() as (http, origin):
            state = verify(command, http, origin, str(progress), edit, drive)
        offline(command, origin, *state)


if __name__ == "__main__":
    main()
