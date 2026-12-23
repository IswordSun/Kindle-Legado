"""Repair artwork in existing chapters without republishing the text or reading position."""
import argparse
import hashlib
import json
import os
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Event

from source_illustrations_replay import ART_B64, art_server, fixture, make_art, run


def prepare(worker, server, origin):
    spec = fixture(server, origin)
    server.images.pop("/art/panel.png")
    server.routes["/art/embedded"] = (
        '<article><p>旅店外写着〔插图〕。</p><img src="port.png"><p>船已远去。</p></article>')
    source, = run(worker, "import", sources=spec)["files"]
    book = run(worker, "add_book", book=dict(name="灯塔来信", author="青禾", source=source,
                                             bookUrl=origin+"/art/book", tocUrl=origin+"/art/toc"))
    ref = dict(id=book["id"], binding=book["bindingId"])
    key = dict(source=source, book_url=book["bookUrl"])
    toc = run(worker, "toc", **key, url=book["tocUrl"])
    chapters = [dict(**key, toc_url=book["tocUrl"], url=toc[i]["url"],
                     next=toc[i+1]["url"] if i+1 < len(toc) else None) for i in (0, len(toc)-1)]
    for chapter in chapters:
        run(worker, "content", **chapter, cache_only=True)
    return ref, chapters


def verify(worker, server, origin, progress):
    ref, chapters = prepare(worker, server, origin)
    position = progress/(ref["id"]+".json")
    position.write_text(json.dumps(dict(version=1, source=chapters[1]["source"], toc=chapters[1]["toc_url"],
                                        chapter=chapters[1]["url"], document="sample", offset=3, context="店外", px=42)))
    old_position = position.read_bytes()
    def details():
        before = server.visits.copy()
        info = run(worker, "shelf_details", **ref, progress=str(progress))
        assert server.visits == before
        assert info["download"] == "complete" and info["continuous"] == 1
        return info

    def read(n):
        return run(worker, "content", **chapters[n], cached_read=True)

    def repair(item):
        return run(worker, "repair_illustrations", **ref, **item)["status"]

    original = [read(0), read(1)]
    info = details()
    print("Offline scan", info["download"], info.get("missingImages"), info.get("artTargets"))
    assert info.get("missingImages") == 3, info
    assert run(worker, "shelf_details", **ref, progress=str(progress), full_art=True) == info
    second, first = info["artTargets"]
    assert [second["index"], first["index"]] == [1, 0]
    assert origin not in json.dumps(info["artTargets"])
    before = server.visits.copy()
    assert repair(dict(first, token="0"*64)) == "changed" and repair(dict(first, index=1)) == "changed"
    assert server.visits == before
    assert repair(first) == "unavailable" and read(0) == original[0]
    assert server.visits["/art/part/light.bmp"] == 1
    page = server.routes["/art/first"]
    server.images["/art/panel.png"] = make_art()
    for replacement in (page.replace("雨停了", "海面起雾了"), page.replace("panel.png", "other.png")):
        before = server.visits.copy()
        server.routes["/art/first"] = replacement
        assert repair(first) == "changed" and read(0) == original[0]
        assert all(server.visits[p] == before[p] for p in ("/art/panel.png", "/art/other.png"))
    print("Unchanged cached chapter after server error, text edit, image replacement and stale selections")
    server.routes["/art/first"] = page.replace("避风的港湾", "新脚注")
    server.requests.clear()
    assert repair(first) == "repaired"
    assert server.requests == [("/art/panel.png", chapters[0]["url"], "artwork")]
    repaired = read(0)
    pics = repaired.pop("chapterImages")
    assert {**repaired, "chapterImages": pics[1:2]} == original[0]
    assert len(pics) == 3 and pics[0]["base64"] == pics[2]["base64"] == ART_B64
    before = server.visits.copy()
    assert details()["artTargets"] == [second] and repair(first) == "ready"
    assert server.visits == before
    server.images["/art/port.png"] = make_art(100)
    assert repair(second) == "repaired"
    assert "artTargets" not in details() and "missingImages" not in details()
    assert position.read_bytes() == old_position
    assert read(1)["body"] == original[1]["body"] and len(read(1)["chapterImages"]) == 1
    print("One request for two copies, retained good artwork, note, text, image offsets and position")
    return chapters, [read(i) for i in range(2)]


def verify_concurrent_refresh(worker, server, origin):
    ref, chapters = prepare(worker, server, origin)
    chapter = chapters[1]
    url = "/art/embedded"
    server.routes[url] = server.routes[url].replace("</article>", '<img src="buoy.png"></article>')
    missing = run(worker, "content", **chapter, refresh=True)
    details = run(worker, "shelf_details", **ref)
    assert details["missingImages"] == 4
    target = next(item for item in details["artTargets"] if item["index"] == 1)
    server.images["/art/port.png"] = make_art(100)
    assert run(worker, "repair_illustrations", **ref, **target)["status"] == "partial"
    current = run(worker, "content", **chapter, cached_read=True)
    assert current["body"] == missing["body"] and len(current["chapterImages"]) == 1
    assert run(worker, "shelf_details", **ref)["missingImages"] == 3

    # Simulate an explicit chapter refresh while the last image is in flight.
    waiting, release = Event(), Event()

    class DelayedImage(dict):
        def get(self, path, default=None):
            if path == "/art/buoy.png":
                waiting.set()
                release.wait(10)
            return super().get(path, default)

    server.images = DelayedImage(server.images)
    server.images["/art/buoy.png"] = make_art(50)
    before = server.visits["/art/port.png"]
    with ThreadPoolExecutor(max_workers=1) as pool:
        task = pool.submit(run, worker, "repair_illustrations", **ref, **target)
        try:
            assert waiting.wait(5)
            server.routes[url] = "<article><p>新章节，船已返航。</p></article>"
            updated = run(worker, "content", **chapter, refresh=True)
            assert "船已返航" in updated["body"]
        finally:
            release.set()
        assert task.result()["status"] == "changed"
    assert run(worker, "content", **chapter, cached_read=True) == updated
    assert server.visits["/art/port.png"] == before
    print("Partial repair retained, retry did not overwrite a concurrent refresh or redownload a good image")
    pending, = run(worker, "shelf_details", **ref)["artTargets"]
    run(worker, "remove_book", **ref)
    visits = server.visits.copy()
    assert run(worker, "repair_illustrations", **ref, **pending)["status"] == "changed"
    assert server.visits == visits
    print("A stale repair cannot fetch anything after removal from the shelf")


def verify_long(worker, server, origin):
    middle = "".join(f'<div class="chapter"><a class="title" href="x/{i}">章{i}</a></div>'
                     for i in range(11998))
    server.routes["/art/toc"] = server.routes["/art/toc"].replace("</div>", "</div>" + middle, 1)
    ref, chapters = prepare(worker, server, origin)
    first, = worker[1].rglob(hashlib.md5(chapters[0]["url"].encode()).hexdigest() + ".txt")
    for i in range(4096):
        name = hashlib.md5(f"{origin}/art/x/{i}".encode()).hexdigest() + ".txt"
        (first.parent / name).write_text(f"第{i}节，〔插图〕是个标记。\n" + "码头旁亮着一盏灯。" * 96)
    server.visits.clear()
    info = run(worker, "shelf_details", **ref, full_art=True)
    assert not server.visits and (info["cached"], info["total"]) == (4098, 12000)
    assert info["missingImages"] == 3 and [t["index"] for t in info["artTargets"]] == [0, 11999]
    server.images.update({"/art/panel.png": make_art(), "/art/port.png": make_art(100)})
    for target in info["artTargets"]:
        assert run(worker, "repair_illustrations", **ref, **target)["status"] == "repaired"
    after = run(worker, "shelf_details", **ref, full_art=True)
    assert "missingImages" not in after and after["cached"] == 4098
    assert not any(path.startswith("/art/x/") for path in server.visits)
    print("Full scan of 12000 chapters, 4098 cached, only chapters 1 and 12000 fetched for repair")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument("--long", action="store_true", help="also check a sparse 12000-chapter book")
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kl-art-repair-") as directory:
        root = Path(directory)
        os.environ.update(KL_SOURCE_CACHE=str(root/"cache"), KL_SOURCE_SESSION=str(root/"session"))
        worker = [args.worker.resolve(), root/"state"]
        progress = root/"progress"
        progress.mkdir()
        with art_server() as (server, origin):
            chapters, expected = verify(worker, server, origin, progress)
        for chapter, old in zip(chapters, expected):
            assert run(worker, "content", **chapter, cached_read=True) == old
        print("Both chapters reopened with all illustrations after server shutdown")
        with art_server() as (server, origin):
            verify_concurrent_refresh([worker[0], root/"other"], server, origin)
        if args.long:
            with art_server() as (server, origin):
                verify_long([worker[0], root/"long"], server, origin)
