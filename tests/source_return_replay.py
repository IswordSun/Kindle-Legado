"""Round trips through alternate sources should continue at the passage just read."""

import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from threading import Event, Thread

from source_switch_replay import AUTHOR, BOOK, CHAPTER_BODY, PASSAGE, SwitchHandler, request, source_spec


@contextmanager
def site():
    class Handler(SwitchHandler):
        routes = dict(SwitchHandler.routes)

        def do_GET(self):
            if self.path == self.server.delayed:
                self.server.waiting.set()
                self.server.release.wait(10)
            super().do_GET()

    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        server.visits, server.blocked, server.delayed = Counter(), None, None
        server.waiting, server.release = Event(), Event()
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server, f"http://127.0.0.1:{server.server_port}"
        finally:
            server.release.set()
            server.shutdown()
            thread.join()


def run(command, op, **fields):
    reply = request(command, op, **fields)
    assert reply["ok"], reply
    return reply["result"]


def verify(command, server, origin, progress, read, write, race=False, preview=None):
    def call(op, **fields):
        return run(command, op, **fields)

    call("import", sources=[source_spec(origin, key) for key in ("first", "second")])
    sources = {item["name"]: item["source"] for item in call("sources")}
    toc = origin + "/shared/toc"
    start = call("add_book", book=dict(source=sources["first"], bookUrl=origin + "/first/book",
                                       tocUrl=toc, name=BOOK, author=AUTHOR))
    book_id = start["id"]
    shared = dict(id=book_id, progress=str(progress))

    def prepare(label):
        return call("prepare_switch", source=sources[label], url=f"{origin}/{label}/book", **shared)

    def select(plan, index, manual=False):
        return dict(**shared, target=plan["target"], binding=plan["binding"],
                    chapter=plan["chapters"][index]["url"], manual=manual)

    def batch(current, label):
        return call("batch_switch_book", binding=current["bindingId"], source=sources[label], **shared)["status"]

    def chapter(label, n):
        return f"{origin}/{label}/chapter-{n}"

    first = progress / f"{book_id}.json"
    initial = dict(version=1, source=sources["first"], toc=toc, chapter=chapter("first", 2),
                   document="1" * 16, offset=len("一封未署名的信。".encode()), px=48, context=PASSAGE)
    call("toc", source=sources["first"], url=toc, book_url=start["bookUrl"])
    call("content", source=sources["first"], url=initial["chapter"], book_url=start["bookUrl"], toc_url=toc)
    write(first, initial)
    plan = prepare("second")
    assert plan["suggested"] == 4
    other = call("read_switch", **select(plan, 4))
    second = progress / f'{book_id}.{other["bindingId"]}.json'
    copied = read(second)
    assert copied == dict(initial, source=sources["second"], chapter=chapter("second", 5))
    # B has additional text at the beginning of the chapter. The reader
    # relocated the anchor but the user did not turn a page.
    shift = initial["offset"] + len("备用源补录了章首。".encode())
    if preview:
        preview(other, second, 5, shift)
        adjusted = read(second)
        assert adjusted["relocated"]["offset"] == initial["offset"]
    else:
        adjusted = dict(copied, document="2" * 16, offset=shift, relocated=dict(
            document=initial["document"], offset=initial["offset"], atDocument="2" * 16, atOffset=shift))
        write(second, adjusted)
    assert batch(other, "first") == "switched" and read(first) == initial
    assert batch(start, "second") == "switched" and read(second) == adjusted
    print("No page turn after reflow preserved both original anchors")

    # Now the active source is a chapter ahead, with an inserted preface
    # and two chapters of the same name. A's bookmark is no longer current.
    advanced = dict(copied, chapter=chapter("second", 6), document="3" * 16)
    write(second, advanced)
    back = prepare("first")
    assert back["suggested"] == 2, ("stale target chosen instead of 海风", back["suggested"])
    action = select(back, 2)
    server.blocked = "/first/chapter-3"
    assert not request(command, "read_switch", **action)["ok"]
    assert call("shelf") == [other] and read(first) == initial and read(second) == advanced
    server.blocked = None
    write(second, copied)
    visits = server.visits.copy()
    assert not request(command, "read_switch", **action)["ok"]
    assert visits == server.visits and call("shelf") == [other] and read(first) == initial
    write(second, advanced)
    if race:
        server.delayed = "/first/chapter-3"
        with ThreadPoolExecutor(max_workers=1) as pool:
            task = pool.submit(request, command, "read_switch", **action)
            try:
                assert server.waiting.wait(5)
                changed = dict(advanced, offset=0, context=CHAPTER_BODY)
                write(second, changed)
            finally:
                server.release.set()
            assert not task.result()["ok"]
        assert call("shelf") == [other] and read(first) == initial and read(second) == changed
        write(second, advanced)
        server.delayed = None
        print("An in-flight switch did not overwrite a newer reading position")
    restored = call("read_switch", **action)
    expected = dict(advanced, source=sources["first"], chapter=chapter("first", 3))
    assert read(first) == expected and read(second) == advanced
    assert call("shelf_details", **shared, binding=restored["bindingId"])["startChapter"] == 3
    print("Single switch followed the active chapter through insertions; failed fetch kept both bookmarks")

    moved = dict(expected, offset=len("一封未署名的信。灯塔的灯依旧亮着。".encode()),
                 context="远处传来船只入港的声音。")
    write(first, moved)
    assert batch(start, "second") == "switched"
    assert read(second) == dict(advanced, offset=moved["offset"], context=moved["context"])
    if preview:
        preview(other, second, 6, moved["offset"])
    write(second, dict(copied, offset=0, context=CHAPTER_BODY))
    assert batch(other, "first") == "switched"
    assert read(first) == dict(initial, offset=0, context=CHAPTER_BODY)
    print("Batch switch kept a new paragraph within a chapter and an intentional jump backwards")

    final = dict(initial, chapter=chapter("first", 4), finishedChapter=chapter("first", 4))
    write(first, final)
    call("content", source=sources["first"], url=final["chapter"], book_url=start["bookUrl"], toc_url=toc)
    assert batch(start, "second") == "switched"
    assert read(second) == dict(final, source=sources["second"], chapter=chapter("second", 7),
                                finishedChapter=chapter("second", 7))
    assert read(first) == final
    print("Completion carried across matching last chapters")
    return shared, start, sources, final


def verify_choice(command, server, origin, progress, read, write):
    # Both copies of 来信 now have the same neighbours. Reverse matching
    # must not assume that a unique title in the older source is enough.
    routes = server.RequestHandlerClass.routes
    routes["/shared/toc"] = routes["/shared/toc"].replace(
        '/second/chapter-1">序', '/second/chapter-1">开篇').replace(
        '/second/chapter-3">岔路', '/second/chapter-3">海风').replace(
        '/second/chapter-7">尾声', '/second/chapter-7">尾声</a></div>'
        '<div class="chapter"><a class="title" href="/second/chapter-8">番外')
    run(command, "import", sources=[source_spec(origin, key) for key in ("first", "second")])
    sources = {item["name"]: item["source"] for item in run(command, "sources")}
    toc = origin + "/shared/toc"
    book = run(command, "add_book", book=dict(source=sources["first"], bookUrl=origin + "/first/book",
                                              tocUrl=toc, name=BOOK, author=AUTHOR))
    run(command, "toc", source=sources["first"], url=toc, book_url=book["bookUrl"])
    first = progress / (book["id"] + ".json")
    saved = dict(version=1, source=sources["first"], toc=toc, chapter=origin + "/first/chapter-2",
                 document="1" * 16, offset=24, px=48, context=PASSAGE)
    write(first, saved)
    shared = dict(id=book["id"], progress=str(progress))
    plan = run(command, "prepare_switch", **shared, source=sources["second"], url=origin + "/second/book")
    assert plan["suggested"] is None
    other = run(command, "read_switch", **shared, target=plan["target"], binding=plan["binding"],
                chapter=plan["chapters"][1]["url"], manual=True)
    second = progress / f'{book["id"]}.{other["bindingId"]}.json'
    for chapter in (2, 8):
        changed = dict(saved, source=sources["second"], chapter=f"{origin}/second/chapter-{chapter}")
        write(second, changed)
        back = run(command, "prepare_switch", **shared, source=sources["first"], url=book["bookUrl"])
        assert back["suggested"] is None
        assert run(command, "batch_switch_book", **shared, binding=other["bindingId"],
                   source=sources["first"])["status"] == "position"
        assert run(command, "shelf") == [other]
        assert read(first) == saved and read(second) == changed
    manual = run(command, "read_switch", **shared, binding=back["binding"], target=back["target"],
                 chapter=back["chapters"][2]["url"], manual=True)
    position = read(first)
    assert manual["source"] == sources["first"] and position["chapter"].endswith("first/chapter-3")
    assert position["offset"] == 0 and "context" not in position
    print("Ambiguous and missing chapters required a choice, batch left both positions intact")
    end = origin + "/first/chapter-4"
    write(first, dict(saved, chapter=end, finishedChapter=end))
    assert run(command, "batch_switch_book", **shared, binding=book["bindingId"],
               source=sources["second"])["status"] == "switched"
    resumed = read(second)
    assert resumed["chapter"].endswith("second/chapter-7") and "finishedChapter" not in resumed
    print("An extra chapter in the target prevented a false completion")


def offline(command, shared, start, sources, final, read):
    reply = run(command, "batch_switch_book", **shared, binding=run(command, "shelf")[0]["bindingId"],
                source=sources["first"])
    assert reply["status"] == "switched", reply
    assert read(Path(shared["progress"]) / (start["id"] + ".json")) == final
    print("Offline round trip succeeded")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("worker", type=Path)
    parser.add_argument("--reader", type=Path)
    parser.add_argument("--font", type=Path)
    args = parser.parse_args()
    if bool(args.reader) != bool(args.font):
        parser.error("supply --reader and --font together")
    with TemporaryDirectory() as temp:
        root = Path(temp)
        progress = root / "progress"
        progress.mkdir()
        cmd = [args.worker.resolve(), root / "state"]

        def preview(book, position, index, offset):
            manifest = root / "book.json"
            manifest.write_text(json.dumps(book))
            result = subprocess.run([args.reader, "--book", args.font, manifest, *cmd, position, root / "page.pgm"],
                                    check=True, capture_output=True, text=True, timeout=30)
            assert f"chapter={index} page=1 offset={offset} px=" in result.stdout, result.stdout
            print("Native reader reopened the selected paragraph", index, offset)

        def read(path):
            return json.loads(path.read_bytes())

        def write(path, value):
            path.write_text(json.dumps(value))

        with site() as (server, origin):
            saved = verify(cmd, server, origin, progress, read, write, race=True,
                           preview=preview if args.reader else None)
        offline(cmd, *saved, read)
        with site() as (server, origin):
            verify_choice([cmd[0], root / "ambiguous"], server, origin, progress, read, write)
