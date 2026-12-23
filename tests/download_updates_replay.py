"""Exercise the native download queue with sparse updates, including a cold restart."""
from argparse import ArgumentParser
from hashlib import md5
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from catalog_updates_replay import run, updated
from download_check_replay import build_queue
from link_resolution_replay import site
from source_replay import make_sources, request


def verify(command, server, origin, drive, damage=None, extended=False):
    spec = make_sources(origin)[0]
    spec["ruleToc"] = dict(chapterList="@css:a", chapterName="@text", chapterUrl="@href")
    source, = run(command, "import", sources=spec)["files"]
    book = run(command, "add_book", book=dict(source=source, name="潮汐", author="青禾",
                                            bookUrl=origin + "/book", tocUrl=origin + "/list"))
    toc = dict(source=source, url=book["tocUrl"], book_url=book["bookUrl"])
    content = dict(source=source, toc_url=book["tocUrl"], book_url=book["bookUrl"])

    def catalog(numbers):
        server.routes["/list"] = "".join(f'<a href="/{i}">第{i}章</a>' for i in numbers)
        run(command, "toc", **toc, refresh=True)

    def check(numbers, ready):
        server.calls.clear()
        rows = run(command, "toc", **toc, offline_updates=True)
        assert updated(rows) == [str(n) for n in numbers]
        assert [r["url"] for r in rows if r.get("offlineReady")] == [f"{origin}/{n}" for n in ready]
        assert run(command, "shelf")[0].get("unreadChapters", 0) == len(numbers)
        assert not server.calls

    def act(action, state, done, total, fetched=(), scope="updates"):
        server.calls.clear()
        result = drive([book["id"], source, book["bookUrl"], book["tocUrl"], action, scope])
        assert server.calls == [f"/{n}" for n in fetched], (action, server.calls, result)
        assert result.strip().splitlines()[-1].split()[:6] == [
            "RESULT", state, "0", "0", str(done), str(total)], result

    for i in range(1, 14):
        server.routes[f"/{i}"] = f"<article>潮汐第{i}章正文</article>"
    catalog([1, 2, 4, 6, 8, 10])
    act("cancel", "cancelled", 1, 6, (1,), scope="0")
    catalog(range(1, 12))
    for i in (5, 9):
        run(command, "content", **content, url=f"{origin}/{i}", cache_only=True)
    check([3, 5, 7, 9, 11], [5, 9])
    assert not request(command, "toc", **dict(toc, book_url=origin + "/other"), offline_updates=True)["ok"]
    assert not request(command, "toc", **toc, offline_updates=True, refresh=True)["ok"]
    act("before-toc", "cancelled", 0, 0)
    act("inspect", "cancelled", 0, 0)
    act("cancel", "cancelled", 2, 5, (3,))
    act("inspect", "cancelled", 2, 5)
    missing = server.routes.pop("/7")
    act("resume", "failed", 2, 5, (7,))
    act("inspect", "failed", 2, 5)
    check([3, 5, 7, 9, 11], [3, 5, 9])
    print("Only new chapters requested, cached ones skipped, cancellation and failure persisted")

    # While paused, one new chapter was read, another disappeared and a new
    # one was inserted into a different volume. Do not resume by ordinal.
    server.routes["/7"] = missing
    run(command, "content", **content, url=origin + "/3", mark_read=True)
    reordered = [1, 2, 3, 4, 12, 7, 5, 6, 8, 9, 10]
    catalog(reordered)
    check([12, 7, 5, 9], [5, 9])
    act("resume", "complete", 4, 4, (12, 7))
    act("inspect", "complete", 4, 4)
    act("resume", "complete", 4, 4)
    if damage:
        damage(md5((origin + "/9").encode()).hexdigest())
        check([12, 7, 5, 9], [12, 7, 5])
        act("resume", "complete", 4, 4, (9,))
    check([12, 7, 5, 9], [12, 7, 5, 9])
    print("Restart after reorder, removal, reading and insertion preserved real chapter identities")
    if extended:
        extra = list(range(20, 120))
        for n in extra:
            server.routes[f"/{n}"] = f"<article>新章第{n}章正文</article>"
        catalog(reordered + extra)
        act("start", "complete", 104, 104, extra)
        # The remaining four use a second batch. Foreground priority must
        # still compare the real TOC index, not the number of updates done.
        act("yield", "complete", 104, 104)
        act("start", "complete", 111, 111, (2, 4, 6, 8, 10), scope="0")
        act("inspect", "complete", 111, 111, scope="0")
        catalog(reordered)
        act("start", "complete", 4, 4)
        print("104 updates, foreground priority, explicit whole-book download and return to updates passed")
    return toc, content, act


def offline(command, origin, toc, content, act):
    # Stop the origin before asking for real chapter bodies or checking again.
    act("resume", "complete", 4, 4)
    for n in (12, 7, 5, 9):
        url = f"{origin}/{n}"
        assert f"潮汐第{n}章" in run(command, "content", **content, url=url, cached_read=True)["body"]
    assert run(command, "shelf")[0]["unreadChapters"] == 4
    for n in (12, 7, 5, 9):
        run(command, "content", **content, url=f"{origin}/{n}", mark_read=True)
    act("resume", "complete", 0, 0)
    act("inspect", "complete", 0, 0)
    assert not updated(run(command, "toc", **toc, include_updates=True))
    print("Stopped origin: offline reopen, no implicit reads and empty update set passed")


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

        def drive(fields):
            id_, source, _, toc = fields[:4]
            bookmark = root / (id_ + ".json")
            if not bookmark.exists():
                bookmark.write_text(json.dumps(dict(version=1, source=source, toc=toc,
                    chapter=origin + "/4", document="sample", offset=10, px=42)))
            checkpoint = bookmark.with_suffix(".json.download")
            before = bookmark.read_bytes()
            full = checkpoint.read_bytes() if fields[-1] == "updates" else None
            result = subprocess.run([queue.resolve(), *command, root, *fields],
                                    capture_output=True, text=True, timeout=70)
            assert result.returncode == 0, (fields, result.stdout, result.stderr)
            assert bookmark.read_bytes() == before
            if full is not None:
                assert checkpoint.read_bytes() == full
            return result.stdout

        def damage(stem):
            path, = command[1].rglob(stem + ".txt")
            path.write_text("潮汐")

        with site() as (server, origin):
            result = verify(command, server, origin, drive, damage, extended=True)
        offline(command, origin, *result)
