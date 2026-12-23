"""Fill a bounded chapter window using the actual native queue and a controllable source."""
from argparse import ArgumentParser
from hashlib import md5
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from download_check_replay import build_queue
from link_resolution_replay import site
from source_replay import make_sources, request


def verify(command, server, origin, progress, position, drive, long_serial=False, damage=None):
    spec = make_sources(origin)[0]
    spec["ruleToc"] = dict(chapterList="@css:a", chapterName="@text", chapterUrl="@href")

    def run(op, **fields):
        reply = request(command, op, **fields)
        assert reply["ok"], (op, reply)
        return reply["result"]

    source, = run("import", sources=spec)["files"]
    book = run("add_book", book=dict(source=source, name="潮汐", author="青禾",
                                     bookUrl=origin + "/book", tocUrl=origin + "/list"))
    ref = dict(id=book["id"], binding=book["bindingId"])
    assert ref["id"] == ref["binding"]
    key = dict(source=source, book_url=book["bookUrl"], toc_url=book["tocUrl"])
    saved = ref["id"] + ".json"

    def mark(n):
        data = dict(version=1, source=source, toc=key["toc_url"], chapter=origin + f"/{n}",
                    document="sample", offset=0, px=42)
        position(saved, json.dumps(data).encode())

    def catalog(numbers):
        server.routes["/list"] = "".join(f'<a href="/{i}">第{i}章</a>' for i in numbers)
        toc = run("toc", source=source, book_url=key["book_url"], url=key["toc_url"], refresh=True)
        assert len(toc) == len(numbers)

    def details(cached, start, continuous):
        info = run("shelf_details", **ref, progress=progress)
        assert (info["cached"], info["startChapter"], info["continuous"]) == (cached, start, continuous), info

    def act(op, count, state, first=0, done=0, total=0, fetched=(), code=None):
        server.calls.clear()
        output = drive([book["id"], source, key["book_url"], key["toc_url"], op, str(count)], saved)
        assert server.calls == [f"/{i}" for i in fetched], (op, server.calls, output)
        if op == "reject":
            return
        status = output.strip().splitlines()[-1].split()
        assert status[:6] == ["RESULT", state, str(count), str(first), str(done), str(total)], (op, output)
        if code:
            assert status[6] == code, status

    numbers = range(1, 17)
    catalog(numbers)
    for n in numbers:
        server.routes[f"/{n}"] = f"<article>潮汐第{n}章</article>"
    for n in (1, 3, 4, 6, 10, 15):
        run("content", **key, url=origin + f"/{n}", cache_only=True)
    mark(3)
    details(6, 3, 2)
    act("reject", 101, None)
    act("before-toc", 10, "cancelled")
    act("inspect", 10, "cancelled")
    act("cancel", 10, "cancelled", 2, 2, 10)
    act("inspect", 10, "cancelled", 2, 2, 10)
    mark(14)
    del server.routes["/7"]
    act("resume", 10, "failed", 2, 4, 10, (5, 7))
    act("inspect", 10, "failed", 2, 4, 10)
    server.routes["/7"] = "<article>潮汐第7章</article>"
    catalog([99, *numbers])
    act("resume", 10, "complete", 3, 10, 10, (7, 8, 9, 11, 12))
    act("inspect", 10, "complete", 3, 10, 10)
    details(12, 15, 0)
    mark(3)
    details(12, 4, 10)
    act("resume", 10, "complete", 3, 10, 10)
    print("Bounded fill, cancel, restart, HTTP failure, moved bookmark, insertion and cached retry passed")

    catalog([i for i in numbers if i != 3])
    act("resume", 10, "failed", code="ANCHOR_MISSING")
    catalog(numbers)
    position(saved, b"invalid")
    act("reject", 10, None)
    mark(14)
    act("yield", 100, "complete", 13, 3, 3, (14, 16))
    details(14, 14, 3)
    act("start", 0, "complete", 0, 16, 16, (2, 13))
    act("inspect", 0, "complete", 0, 16, 16)
    details(16, 14, 3)
    if damage:
        # The checksum must catch a truncated but still valid UTF-8 chapter.
        for n, body in ((1, b""), (4, b" \n"), (6, b"ab\0cd"), (9, b"\xff"),
                        (12, b"x" * (2 * 1024 * 1024 + 1)), (15, "潮汐第15".encode())):
            damage(md5(f"{origin}/{n}".encode()).hexdigest(), body)
        damage(md5(f"{origin}/16".encode()).hexdigest(), None)  # pre-versioning cache
        server.calls.clear()
        info = run("shelf_details", **ref, progress=progress)
        assert info["download"] == "partial" and info["cached"] == 10, info
        assert (info["continuous"], info["unreadable"]) == (1, 6), info
        for n in range(1, 17):
            chapter = run("content", **key, url=origin + f"/{n}", cached_read=True)
            assert bool(chapter.get("missing")) == (n in (1, 4, 6, 9, 12, 15)), (n, chapter)
        assert not server.calls, server.calls
        act("invalidate", 0, "paused", 0, 0, 16)
        act("inspect", 0, "paused", 0, 0, 16)
        act("start", 10, "complete", 13, 3, 3, (15,))
        details(11, 14, 3)
        act("start", 0, "complete", 0, 16, 16, (1, 4, 6, 9, 12))
        details(16, 14, 3)
        print("Damaged files excluded, legacy body kept and only unreadable chapters fetched")
    act("start", 10, "complete", 13, 3, 3)
    act("confirm", 10, "complete", 13, 3, 3)
    act("saved", 10, "complete", 13, 3, 3)
    act("start", 100, "complete", 13, 3, 3)
    act("inspect", 100, "complete", 13, 3, 3)
    print("Missing anchor, invalid position, foreground yield, end clamp and full-book handoff passed")

    if long_serial:
        catalog(range(1, 116))
        for n in range(17, 116):
            server.routes[f"/{n}"] = f"<article>潮汐第{n}章</article>"
        mark(3)
        act("start", 30, "complete", 2, 30, 30, range(17, 33))
        details(32, 3, 30)
        act("start", 100, "complete", 2, 100, 100, range(33, 103))
        details(102, 3, 100)
        act("resume", 100, "complete", 2, 100, 100)
        print("Increasing the target from 30 to 100 fetched only chapters 33–102")
        run("clear_book_cache", **ref, progress=progress)
        catalog(numbers)

    run("clear_book_cache", **ref, progress=progress)
    position(saved, None)
    act("pause", 10, "active", 0, 1, 10, (1,))
    act("inspect", 10, "paused", 0, 1, 10)
    act("resume", 10, "complete", 0, 10, 10, range(2, 11))
    details(10, 1, 10)
    mark(3)
    print("First opening and interrupted download verified")
    return key, ref


def offline(command, origin, key, ref, progress):
    info = request(command, "shelf_details", **ref, progress=progress)["result"]
    assert info["continuous"] == 8 and info["cached"] == 10, info
    for n in range(3, 12):
        reply = request(command, "content", **key, url=origin + f"/{n}", cached_read=True)
        assert reply["ok"] and (reply["result"] == {"missing": True} if n == 11 else
                                reply["result"]["body"] == f"潮汐第{n}章"), reply
    print("With the server stopped, chapters 3–10 readable and 11 absent")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument("--queue", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        os.environ["KL_SOURCE_CACHE"] = tmp + "/private"
        os.environ["KL_SOURCE_SESSION"] = tmp + "/session"
        command = [args.worker.resolve(), root / "state"]
        queue = args.queue or root / "queue"
        if not args.queue:
            build_queue("download_window", queue)

        def position(name, data):
            if data is None:
                (root / name).unlink()
            else:
                (root / name).write_bytes(data)

        def drive(fields, name):
            bookmark = root / name
            before = bookmark.read_bytes() if bookmark.exists() else None
            checkpoint = root / (name + ".download")
            previous = checkpoint.read_bytes() if checkpoint.exists() else None
            result = subprocess.run([queue.resolve(), *command, root, *fields],
                                    text=True, capture_output=True, timeout=70)
            assert result.returncode == 0, (fields, result.stdout, result.stderr)
            assert (bookmark.read_bytes() if bookmark.exists() else None) == before
            if fields[-1] != "0":
                assert (checkpoint.read_bytes() if checkpoint.exists() else None) == previous
            return result.stdout

        def damage(stem, data):
            file, = command[1].rglob(stem + ".txt")
            if data is None:
                file.with_suffix(".provenance").unlink()
            else:
                file.write_bytes(data)

        with site() as (server, origin):
            key, ref = verify(command, server, origin, tmp, position, drive, long_serial=True, damage=damage)
        offline(command, origin, key, ref, tmp)
