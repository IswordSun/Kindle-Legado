"""Title-only and mixed illustrations must be repairable from book details."""

import argparse
from base64 import b64encode
from concurrent.futures import ThreadPoolExecutor
from html import escape
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Event

from shared_illustrations_replay import art_server, prepare_shared, run
from source_chapter_art_replay import make_art


def heading(origin, path, width=64, preview="detail.png"):
    options = {"style": "text", "width": width, "click": f"java.showPhoto('{preview}')"}
    return f'<h2>海图{origin}/art/{path},{escape(json.dumps(options))}</h2>'


def seed_full_chapter(command, server, origin):
    """Leave nine missing placements ready for the native one-tap test."""
    _, key, ref = prepare_shared(command, server, origin)
    panels = ''.join(f'<p>航线 {i}</p><img src="chart.png">' for i in range(8))
    server.routes["/art/first"] = heading(origin, "chart.png") + f"<article>{panels}</article>"
    run(command, "content", **key, cache_only=True)
    assert run(command, "shelf_details", **ref)["missingImages"] == 9
    server.images["/art/chart.png"] = make_art(62)
    server.requests.clear()
    return ref, key


def verify(command, server, origin, root, *, local=False):
    _, mixed, ref = prepare_shared(command, server, origin)
    plain = dict(mixed, url=mixed["next"], next=None)
    server.routes["/art/first"] = heading(origin, "map.png") + server.routes["/art/first"]
    page = heading(origin, "sky.png") + "<article><p>海上的星星。</p></article>"
    server.routes["/art/embedded"] = page
    server.images.pop("/art/panel.png")
    info = dict(progress=str(root / "progress"))
    if local:
        position = root / "progress" / (ref["id"] + ".json")
        position.write_text(json.dumps(dict(version=1, source=plain["source"], toc=plain["toc_url"],
                                            chapter=plain["url"], offset=9, px=42)))
        before = position.read_bytes()

    def details(**opts):
        return run(command, "shelf_details", **ref, **info, **opts)

    def check_counts(missing):
        visits = server.visits.copy()
        view = details(full_art=True)
        epub = run(command, "export_cached_book", **ref, inbox=str(root / "inbox"), format="epub")
        counts = (view.get("missingImages", 0), epub["missingImages"])
        assert counts == (missing, missing), ("details vs EPUB", counts, missing)
        assert epub["images"] + missing == 6 and view["cached"] == 2
        assert server.visits == visits
        if local:
            assert position.read_bytes() == before
        return view

    def read(key):
        return run(command, "content", **key, cached_read=True, accept_image_refs=True)

    for key in (mixed, plain):
        run(command, "content", **key, cache_only=True)
    initial, first = read(plain), read(mixed)
    assert initial == {"chapterPageTitle": "海图", "body": "海上的星星。"}
    assert len(first["chapterImages"]) == 1 and first["footnotes"]["references"]
    targets = check_counts(5)["artTargets"]
    assert details()["artChapters"] == 2
    print("Two missing headers and three body placements agree in details and EPUB")

    def repair(index):
        target, = [t for t in targets if t["index"] == index]
        return run(command, "repair_illustrations", **ref, **target)["status"]

    server.requests.clear()
    server.images["/art/sky.png"] = make_art(34)
    server.images["/art/detail.png"] = make_art(44)
    for changed in (page.replace("sky.png", "detail.png"), page.replace("星星", "月亮")):
        server.routes["/art/embedded"] = changed
        assert repair(1) == "changed" and read(plain) == initial
    assert not server.requests
    server.routes["/art/embedded"] = heading(origin, "sky.png", 48, "other.png") + page.split("</h2>")[1]
    assert repair(1) == "repaired"
    restored = read(plain)
    assert restored["chapterTitleImageBase64"] == b64encode(make_art(34)).decode()
    assert restored["chapterTitleImageOptions"] == {"inline": True, "width": 64}
    assert server.requests == [("/art/sky.png", plain["url"], "artwork")]
    token = restored["chapterTitleImageAction"]
    photo = run(command, "chapter_title_photo", **plain, chapter_name="海图", chapter_index=1, action=token)
    assert photo["chapterTitleImageBase64"] == b64encode(make_art(44)).decode()
    visits = server.visits.copy()
    assert repair(1) == "ready" and visits == server.visits
    check_counts(4)
    print("Title-only repair preserved the original layout and explicit click action")

    server.images["/art/map.png"] = make_art(48)[:-12]
    server.images["/art/panel.png"] = make_art(66)
    assert repair(0) == "partial"
    partial = read(mixed)
    assert len(partial["chapterImages"]) == 4 and "chapterTitleImageBase64" not in partial
    assert dict(partial, chapterImages=first["chapterImages"]) == first
    check_counts(1)
    assert repair(0) == "unavailable" and read(mixed) == partial
    server.images["/art/map.png"] = make_art(48)
    server.requests.clear()
    assert repair(0) == "repaired"
    assert server.requests == [("/art/map.png", mixed["url"], "artwork")]
    full = read(mixed)
    assert {k: v for k, v in full.items() if not k.startswith("chapterTitleImage")} == partial
    check_counts(0)
    print("Truncated title rejected, good body art, footnotes and text retained on retry")
    return [(plain, restored), (mixed, full)]


def verify_shared(command, server, origin):
    _, key, ref = prepare_shared(command, server, origin)
    path = "/art/first"
    server.images.pop("/art/panel.png")
    server.routes[path] = heading(origin, "panel.png") + server.routes[path]
    initial = run(command, "content", **key)
    assert server.visits["/art/panel.png"] == 1
    view = run(command, "shelf_details", **ref)
    assert view["missingImages"] == 4
    target, = view["artTargets"]
    server.images["/art/panel.png"] = make_art(53)
    server.requests.clear()
    assert run(command, "repair_illustrations", **ref, **target)["status"] == "repaired"
    assert server.requests == [("/art/panel.png", key["url"], "artwork")]
    full = run(command, "content", **key, cached_read=True)
    assert full["body"] == initial["body"] and full["footnotes"] == initial["footnotes"]
    assert full["chapterTitleImageBase64"] == full["chapterImages"][0]["base64"]
    sidecar, = command[1].rglob("*.notes")
    records = json.loads(sidecar.read_bytes())
    title = records[0]["title_image"]
    title.pop("checked")
    sidecar.write_text(json.dumps(records))
    assert run(command, "content", **key, cached_read=True) == full
    title["base64"] = b64encode(make_art(53)[:-12]).decode()
    sidecar.write_text(json.dumps(records))
    assert run(command, "shelf_details", **ref)["missingImages"] == 1
    server.requests.clear()
    assert run(command, "repair_illustrations", **ref, **target)["status"] == "repaired"
    assert not server.requests and run(command, "content", **key, cached_read=True) == full
    print("Shared address fetched once, legacy damaged header restored from body")


def verify_race(command, server, origin):
    _, key, ref = prepare_shared(command, server, origin)
    path = "/art/first"
    server.routes[path] = heading(origin, "old.png") + server.routes[path]
    missing = run(command, "content", **key)
    target, = run(command, "shelf_details", **ref)["artTargets"]
    waiting, release = Event(), Event()

    class DelayedImage(dict):
        def get(self, address, default=None):
            if address == "/art/old.png":
                waiting.set()
                release.wait(10)
            return super().get(address, default)

    server.images = DelayedImage(server.images)
    server.images["/art/old.png"] = make_art(53)
    with ThreadPoolExecutor(max_workers=1) as pool:
        pending = pool.submit(run, command, "repair_illustrations", **ref, **target)
        try:
            assert waiting.wait(5)
            server.routes[path] = server.routes[path].replace("old.png", "heading.png")
            fresh = run(command, "content", **key, refresh=True)
            assert fresh["body"] == missing["body"] and "chapterTitleImageBase64" in fresh
        finally:
            release.set()
        assert pending.result()["status"] == "changed"
    assert run(command, "content", **key, cached_read=True) == fresh
    print("A newer title with identical body won the race against an earlier repair")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as temp:
        root = Path(temp)
        (root / "progress").mkdir()
        (root / "inbox" / "books").mkdir(parents=True)
        command = [args.worker.resolve(), root / "online"]
        with art_server() as (server, origin):
            saved = verify(command, server, origin, root, local=True)
        for key, expected in saved:
            assert run(command, "content", **key, cached_read=True, accept_image_refs=True) == expected
        print("Offline reopen passed")
        for test in (verify_shared, verify_race):
            with art_server() as (server, origin):
                test([command[0], root / test.__name__], server, origin)
