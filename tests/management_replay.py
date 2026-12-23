"""Exercise shared Kindle source tools, the idle scheduler, manual order and backups."""
import argparse
import json
import fcntl
from http.server import ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread

from source_replay import make_routes, make_sources, request, KEYWORD
from shelf_refresh_setting_replay import CatalogHandler


def verify(worker, root, server):
    state = root / "data/source-state"
    command = [str(worker), str(state)]
    origin = f"http://127.0.0.1:{server.server_port}"
    url = origin + "/sources"
    server.routes = make_routes()
    server.requests = []
    rules = make_sources(origin)
    rules[1]["bookSourceGroup"] = "书站甲,精选"
    server.routes["/sources"] = rules

    def call(op, **args):
        result = request(command, op, **args)
        assert result['ok'], (op, result)
        return result['result']

    def bad(op, **args):
        assert not request(command, op, **args)["ok"], op

    bad("import_sources_url", url="file:///tmp/abc")
    bad("import_sources_url", url=origin + "/missing", subscribe=True)
    assert not call("update_settings")["subscriptions"]
    assert call("import_sources_url", url=url)["added"] == 2
    assert not call("update_settings")["subscriptions"]
    response = call("import_sources_url", url=url, subscribe=True)
    assert response["unchanged"] == 2
    html, source = response["files"]
    assert [row["source"] for row in call("source_view", filter="精选")] == [source]
    assert len(call("source_view", filter="小说")) == 2
    bad("set_source_group", sources=[html, "../missing"], group="错误")
    assert not call("source_view", filter="错误")
    assert call("set_source_group", sources=[html, source], group="平台，推荐")["updated"] == 2
    assert len(call("source_view", filter="推荐")) == 2
    assert call("set_source_group", sources=[html], group="")["updated"] == 1
    assert call("set_source_group", sources=[source], group="书站甲,精选")["updated"] == 1
    assert call("test_source", key=KEYWORD, source=source)["passed"] == 4
    field = dict(source=source, field="ruleContent.content")
    before = call("source_edit", **field)
    assert before["value"] == "$.body", before
    assert call("source_edit", **field, revision=before["revision"], value="$.text")["updated"] == 1
    assert call("source_edit", **field)["value"] == "$.text"
    bad("source_edit", **field, revision=before["revision"], value="replaced")
    bad("source_edit", source=source, field="bookSourceUrl")
    bad("source_edit", source="../bad.legado.json")
    call("set_source", source=source, enabled=False)
    record, = call("update_settings")["subscriptions"]
    assert origin not in json.dumps(record)
    n = len(server.requests)
    idle = call("update_tick")
    assert not idle["more"] and len(server.requests) == n
    assert idle["nextCheckAt"] == record["checked"] + 86400
    conf = state / "kindle-updates.json"

    def due():
        schedule = json.loads(conf.read_text())
        schedule["subscriptions"][0]["checked"] = 0
        conf.write_text(json.dumps(schedule))

    due()
    assert call("update_tick")["updated"] == 0
    assert call("source_edit", **field)["value"] == "$.text"
    server.routes["/sources"] = [rules[1]]
    due()
    refresh = call("update_tick")
    assert refresh["updated"] == 0 and refresh["protected"] == 1, refresh
    assert len(call("sources")) == 2 and not call("source_view", filter="精选")[0]["enabled"]
    assert call("source_edit", **field)["value"] == "$.text"
    server.routes["/sources"] = []
    due()
    bad("update_tick")
    failed = call("update_settings")["subscriptions"][0]
    assert failed["failed"]
    assert call("update_tick")["nextCheckAt"] == failed["checked"] + 3600
    assert call("set_source_group", sources=[html], group="个人收藏")["updated"] == 1
    assert len(call("sources")) == 2
    server.routes["/sources"] = rules
    assert call("update_tick", subscription=record["id"])["protected"] == 2
    assert call("source_view", filter="个人收藏")[0]["source"] == html
    assert call("source_edit", **field)["value"] == "$.text"
    assert call("import_sources_url", url=url)["updated"] == 2
    assert call("source_edit", **field)["value"] == "$.body"
    assert not call("update_settings", remove=record["id"])["subscriptions"]
    assert not list(state.glob("kindle-feed-*.json"))
    assert len(call("sources")) == 2
    call("set_source", source=source, enabled=True)
    for name, key, path in [("甲",source,"json"),("乙",html,"html")]:
        call("add_book", book=dict(name=name, author="作者", source=key,
                                   bookUrl=f"{origin}/{path}/book", tocUrl=f"{origin}/{path}/toc"))
    books = call("shelf_view")["books"]
    a, b = [row["id"] for row in books]
    call("shelf_edit", edit=dict(action="move_before", id=b, before=a))
    reordered = call("shelf_view")["books"]
    assert [book["manualRank"] for book in reordered] == [2,1]
    for book in reordered:
        book.pop("manualRank")
    assert reordered == books
    bad("shelf_edit", edit=dict(action="move_before", id="unknown", before=a))
    bad("update_settings", hours=5)
    assert call("update_settings", hours=1)["hours"] == 1
    assert call("update_tick")["more"]
    finished = call("update_tick")
    assert not finished["more"] and finished["nextCheckAt"] == json.loads(conf.read_text())["last"] + 3600
    n = len(server.requests)
    assert not call("update_tick")["more"] and len(server.requests) == n
    server.routes["/json/toc"]["items"].append({"title":"新章节", "url":"chapter-100"})
    call("update_settings", hours=6)
    assert sum(call("update_tick").get("added",0) for _ in (1,2)) == 1
    assert sum(book.get("unreadChapters",0) for book in call("shelf_view")["books"]) == 1
    call("update_settings", hours=0)
    assert not call("update_tick")["more"]
    assert not conf.exists()
    progress = root / "data/progress"
    progress.mkdir()
    position = progress / f"{a}.json"
    checkpoints = [progress / f"{key}.json.{suffix}" for key in (a, f"{a}.{b}")
                   for suffix in ("download", "download-task")]
    extra = progress / "keep.json.download"
    for path in checkpoints + [position, extra]:
        path.write_text("keep")
    url = f"{origin}/json/chapter-1"
    call("content", source=source, url=url)
    assert call("cache_info", source=source, url=url, kind="content")["state"] == "current"
    chapter = state / "reader/cache/chapters/demo"
    chapter.write_text("chapter")
    cover = state / "reader/cache/covers/demo"
    cover.write_text("cover")
    book = root / "data/books/mybook/book.epub"
    book.parent.mkdir(parents=True)
    book.write_bytes(b"mybook")
    info = call("storage", action="info")
    assert info["books"] == 6 and info["chapters"] >= 7 and info["metadata"]
    assert not call("storage", action="clear_metadata")["metadata"] and chapter.exists()
    assert call("cache_info", source=source, url=url, kind="content")["state"] == "current"
    assert all(path.exists() for path in checkpoints)
    assert not call("storage", action="clear_cache")["chapters"] and book.exists() and cover.exists()
    assert call("cache_info", source=source, url=url, kind="content")["state"] == "missing"
    assert extra.exists() and position.exists() and not any(path.exists() for path in checkpoints)
    bad("storage", action="../books")
    bad("storage", action="restore")
    with (root / ".kindle-maintenance.lock").open() as guard:
        fcntl.flock(guard, fcntl.LOCK_SH)
        bad("storage", action="backup")
        fcntl.flock(guard, fcntl.LOCK_EX)
        bad("sources")
    assert call("storage", action="backup")["backups"] > 6
    assert call("storage", action="info")["ready"]
    latest = root / "backups/latest/data/books/mybook/book.epub"
    latest.write_bytes(b"corrupt")
    book.write_bytes(b"changed")
    bad("storage",action="restore")
    assert book.read_bytes() == b"changed"
    latest.write_bytes(b"mybook")
    call("delete_sources",sources=[source])
    for lease in (root / ".kindle-maintenance.lock", state / "kindle-reading.lock"):
        with lease.open("a+") as reader:
            fcntl.flock(reader, fcntl.LOCK_SH)
            bad("storage", action="restore")
            assert book.read_bytes() == b"changed"
            assert not (root / "backups/.restore-pending").exists()
    call("storage",action="restore")
    assert not (root / "backups/.restore-pending").exists()
    assert book.read_bytes() == b"mybook" and len(call("sources")) == 2
    assert (root / "backups/before-restore/books/mybook/book.epub").read_bytes() == b"changed"
    assert [x["manualRank"] for x in call("shelf_view")["books"]] == [2,1]
    for kind, label in enumerate(["音频", "漫画", "文件"], 1):
        custom = dict(rules[0], bookSourceType=kind, bookSourceUrl=f"{origin}/{kind}")
        call("import", sources=[custom])
        assert len(call("source_view", filter=label)) == 1
    (state / "foreign").symlink_to(root)
    bad("storage", action="backup")
    print("Source URL, edit conflicts, subscription, refresh, ordering, scoped cleanup and verified restore passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as tmp, ThreadingHTTPServer(("127.0.0.1",0),CatalogHandler) as server:
        Thread(target=server.serve_forever,daemon=True).start()
        try:
            verify(args.worker.resolve(),Path(tmp),server)
        finally:
            server.shutdown()
