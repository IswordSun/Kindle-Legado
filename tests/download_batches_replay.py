"""Recheck the full cache across restarts, batch boundaries and devices."""
from argparse import ArgumentParser
from hashlib import md5
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from catalog_updates_replay import run
from download_check_replay import build_queue
from link_resolution_replay import site
from source_replay import make_sources, request
from webdav_annotations_replay import server as webdav
from webdav_replay import Device


def verify(command, server, origin, drive, mutate):
    rule = make_sources(origin)[0]
    rule["ruleToc"] = dict(chapterList="@css:a", chapterName="@text", chapterUrl="@href")
    source, = run(command, "import", sources=rule)["files"]
    book = run(command, "add_book", book=dict(source=source, name="潮汐", author="青禾",
                                            bookUrl=origin+"/book", tocUrl=origin+"/list"))
    key = dict(source=source, book_url=book["bookUrl"], toc_url=book["tocUrl"])
    numbers = range(1, 242)
    paths = {n: f"/{n}" for n in numbers}
    gaps = (1, 99, 101, 200, 241)
    sampled = (*gaps, 100)

    def stem(n):
        return md5((origin+paths[n]).encode()).hexdigest()

    def catalog():
        server.routes["/list"] = "".join(f'<a href="{paths[n]}">第{n}章</a>' for n in numbers)
        rows = run(command, "toc", source=source, book_url=key["book_url"], url=key["toc_url"], refresh=True)
        assert len(rows) == len(numbers)
        server.calls.clear()

    def act(action, state, done, fetched=(), batches=0):
        result = drive([book["id"], source, key["book_url"], key["toc_url"], action, "0"])
        work, status = result.strip().splitlines()[-2:]
        assert status.split()[:6] == ["RESULT", state, "0", "0", str(done), str(len(numbers))], result
        assert server.calls == [paths[n] for n in fetched], (action, server.calls)
        server.calls.clear()
        assert work.split() == ["WORKERS", "1", str(batches), str(len(fetched))], work

    catalog()
    for n in sampled:
        server.routes[paths[n]] = f"<article>第{n}章正文</article>"
        assert run(command, "content", **key, url=origin+paths[n], cache_only=True)["cached"]
    # Keep real revision records for the chapters to be damaged. The other
    # files exercise the older, plain-text cache without 235 setup requests.
    mutate(stem(1), {stem(n): f"旧缓存正文 {n}" for n in numbers if n not in sampled})
    server.calls.clear()
    act("cancel-batch", "cancelled", 100, batches=1)
    mutate(stem(1), {stem(n): "截断" if n == 99 else None for n in gaps})
    urls = [origin+paths[n] for n in (99, 100, 101, 201)]
    assert run(command, "check_cached", **key, urls=urls)["ready"] == "0101"
    other = dict(key, book_url=origin+"/another")
    assert run(command, "check_cached", **other, urls=urls)["ready"] == "0000"
    first = server.routes.pop("/1")
    act("resume", "failed", 0, (1,))
    server.routes["/1"] = first
    act("resume", "complete", 241, gaps, 2)
    act("start", "complete", 241, batches=2)
    print("241 chapters verified, 5 repaired, warm pass used 1 catalog and 2 local batches")

    # The request byte budget must split a batch even before the count limit.
    short = paths.copy()
    for n in range(101, 242):
        paths[n] += "/" + "x"*3000
    catalog()
    mutate(stem(1), {stem(n): f"长链接正文 {n}" for n in range(101, 242)})
    act("start", "complete", 241, batches=4)
    paths.update(short)
    catalog()
    print("Long URLs split into 4 bounded batches without content requests")
    return book, key


def offline(command, origin, book, key):
    assert book["bookUrl"] == key["book_url"]
    for n in (1, 99, 100, 101, 200, 241):
        text = run(command, "content", **key, url=f"{origin}/{n}", cached_read=True)["body"]
        assert f"第{n}章正文" in text, text
    print("Repaired chapters opened without the source server")


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument("--queue", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as tmp, webdav() as dav:
        root = Path(tmp)
        queue = args.queue or root/"queue"
        if not args.queue:
            build_queue("download_window", queue)
        a, b = (Device(root/name, args.worker.resolve(), dav) for name in ("one", "two"))
        os.environ.update(KL_SOURCE_CACHE=tmp+"/cache", KL_SOURCE_SESSION=tmp+"/session")

        def drive(fields):
            book, = a.shelf()
            bookmark = a.bookmark(book)
            if not bookmark.exists():
                a.save_position(book, 3, "章正文")
                bookmark.write_text(json.dumps(dict(a.position(book), chapter=origin+"/1")))
            before = bookmark.read_bytes()
            result = subprocess.check_output([queue.resolve(), *a.worker, a.progress, *fields],
                                             text=True, timeout=70)
            assert bookmark.read_bytes() == before
            return result

        def mutate(stem, edits):
            sample, = a.state.rglob(stem+".txt")
            for digest, value in edits.items():
                file = sample.with_name(digest+".txt")
                if value is None:
                    file.unlink()
                else:
                    file.write_text(value)

        with site() as (http, origin):
            book, key = verify(a.worker, http, origin, drive, mutate)
        offline(a.worker, origin, book, key)
        for urls in ([], [origin+"/1"]*101, [""], ["x"*4096], ["nul\x00byte"]):
            assert not request(a.worker, "check_cached", **key, urls=urls)["ok"]
        details = dict(id=book["id"], binding=book["bindingId"], progress=str(a.progress))
        assert a.require("shelf_details", **details)["cached"] == 241
        a.sync()
        b.sync()
        synced, = b.shelf()
        assert synced["bookUrl"] == book["bookUrl"] and b.position(synced)["offset"] == 3
        assert b.position(synced)["chapter"] == origin+"/1"
        assert not list(b.progress.glob("*.download"))
        assert b.require("check_cached", **key, urls=[origin+"/1", origin+"/241"])["ready"] == "00"
        print("WebDAV synced the shelf and position without claiming a local download on device two")


if __name__ == "__main__":
    main()
