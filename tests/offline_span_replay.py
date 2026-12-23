"""Check shelf details against the actual gaps in a serial's local cache."""
from argparse import ArgumentParser
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from link_resolution_replay import site
from source_replay import make_sources, request


def verify(command, server, origin, progress, write_position):
    def run(op, **fields):
        reply = request(command, op, **fields)
        assert reply["ok"], (op, reply)
        return reply["result"]

    spec = make_sources(origin)[0]
    spec["ruleToc"] = dict(chapterList="@css:a", chapterName="@text", chapterUrl="@href")
    source, = run("import", sources=spec)["files"]
    book = run("add_book", book=dict(source=source, name="潮汐", author="青禾",
                                     bookUrl=origin + "/book", tocUrl=origin + "/list"))
    ref = dict(id=book["id"], binding=book["bindingId"])
    key = dict(source=source, book_url=book["bookUrl"])
    server.routes["/list"] = "".join(f'<a href="/{i}">第{i}章</a>' for i in range(1, 7))
    chapters = run("toc", **key, url=book["tocUrl"])
    assert len(chapters) == 6

    def details(cached, start, count):
        before = server.calls.copy()
        info = run("shelf_details", **ref, progress=progress)
        assert server.calls == before, "checking offline coverage must not access the source"
        assert (info["cached"], info["total"]) == (cached, 6), info
        assert (info.get("startChapter"), info.get("continuous")) == (start, count), info
        assert info["download"] == ("complete" if cached == 6 else "partial" if cached else "none")

    def save(n):
        server.routes[f"/{n}"] = f"<article>潮汐第{n}章</article>"
        run("content", **key, url=origin + f"/{n}", toc_url=book["tocUrl"], cache_only=True)

    def bookmark(n):
        data = dict(version=1, source=source, toc=book["tocUrl"], chapter=origin + f"/{n}",
                    document="sample", offset=0, px=42)
        write_position(book["id"] + ".json", json.dumps(data).encode())

    details(0, 1, 0)
    for number in (1, 3, 4, 6):
        save(number)
    details(4, 1, 1)
    bookmark(3)
    details(4, 3, 2)
    bookmark(2)
    details(4, 2, 0)
    bookmark(99)
    details(4, None, None)
    write_position(book["id"] + ".json", b"invalid")
    details(4, None, None)
    assert "continuous" not in run("shelf_details", **ref)
    print("Gaps before, at and after the bookmark, stale position and older clients passed")

    bookmark(3)
    save(5)
    details(5, 3, 4)
    save(2)
    details(6, 3, 4)
    run("clear_book_cache", **ref, progress=progress)
    details(0, 3, 0)
    for number in (1, 3, 4, 6):
        save(number)
    details(4, 3, 2)
    print("Filling gaps and clearing the cache preserve the current chapter")
    return dict(**key, toc_url=book["tocUrl"]), ref


def offline(command, origin, key, ref, progress):
    result = request(command, "shelf_details", **ref, progress=progress)["result"]
    assert result["cached"] == 4 and result["continuous"] == 2, result
    for number in (3, 4, 5, 6):
        reply = request(command, "content", **key, url=origin + f"/{number}", cached_read=True)
        if number == 5:
            assert reply == {"ok": True, "result": {"missing": True}}, reply
        else:
            assert reply["result"]["body"] == f"潮汐第{number}章", reply
    print("Offline reader confirmed chapters 3 and 4, gap at 5, separate cached chapter 6")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    with TemporaryDirectory() as tmp:
        os.environ["KL_SOURCE_CACHE"] = tmp + "/private"
        os.environ["KL_SOURCE_SESSION"] = tmp + "/session"
        command = [str(parser.parse_args().worker.resolve()), tmp + "/state"]
        progress = Path(tmp) / "progress"
        progress.mkdir()
        with site() as (server, origin):
            key, ref = verify(command, server, origin, str(progress),
                              lambda name, data: (progress / name).write_bytes(data))
        offline(command, origin, key, ref, str(progress))
