"""Verify per-book participation in bookshelf refresh and Android backup restore."""

import argparse
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory
from threading import Thread
from zipfile import ZipFile

from source_replay import ReplayHandler, make_routes, make_sources, request


class CatalogHandler(ReplayHandler):
    @property
    def routes(self):
        return self.server.routes

    def do_GET(self):
        self.server.requests.append(self.path)
        super().do_GET()

    def log_message(self, *_args):
        pass


def verify(worker, root, server):
    origin = f"http://127.0.0.1:{server.server_port}"
    inbox = root / "inbox"
    inbox.mkdir()

    def require(op, *, state="state", **fields):
        reply = request([str(worker), str(root / state)], op, **fields)
        assert reply["ok"], (op, reply)
        return reply["result"]

    def exchange(action, **fields):
        return require("shelf_exchange", inbox=str(inbox), exchange={"action": action, **fields})

    def binding(row):
        return {key: row[key] for key in ("source", "bookUrl", "tocUrl")}

    def ref(row):
        return {"id": row["id"], "binding": row["bindingId"]}

    def rows(**kwargs):
        return {row["id"]: row for row in require("shelf", **kwargs)}

    html, source = require("import", sources=make_sources(origin))["files"]
    book = require("add_book", book={"name": "灯塔", "author": "作者", "source": source,
                                    "bookUrl": origin + "/json/book", "tocUrl": origin + "/json/toc"})
    other = require("add_book", book={"name": "雨夜", "author": "作者", "source": html,
                                     "bookUrl": origin + "/html/book-2", "tocUrl": origin + "/html/toc"})
    assert "skipShelfRefresh" not in book
    assert require("refresh_shelf_catalog", **ref(book), batch=True)["total"] == 2
    assert require("set_shelf_refresh", id=book["id"], binding=other["bindingId"], skip=True) == {"status": "changed"}
    assert require("set_shelf_refresh", **ref(book), skip=True) == {"status": "saved", "skipShelfRefresh": True}
    assert rows()[book["id"]]["skipShelfRefresh"] is True
    assert "skipShelfRefresh" not in rows()[other["id"]]

    server.routes["/json/toc"]["items"].append({"title": "第三章 新消息", "url": "chapter-3"})
    before = list(server.requests)
    assert require("refresh_shelf_catalog", **ref(book), batch=True) == {"status": "skipped"}
    assert server.requests == before
    cached = require("toc", source=source, url=book["tocUrl"], book_url=book["bookUrl"])
    assert len(cached) == 2 and server.requests == before
    assert require("refresh_shelf_catalog", **ref(other), batch=True)["total"] == 2
    manual = require("refresh_shelf_catalog", **ref(book))
    assert manual["added"] == 1 and manual["total"] == 3

    target = {"source": html, "bookUrl": origin + "/html/book", "tocUrl": origin + "/html/toc"}
    switched = require("switch_book", id=book["id"], current=binding(book), target=target)
    assert switched["id"] == book["id"] and switched["skipShelfRefresh"] is True
    assert require("set_shelf_refresh", **ref(book), skip=False) == {"status": "changed"}
    assert require("refresh_shelf_catalog", **ref(switched), batch=True) == {"status": "skipped"}
    require("remove_book", **ref(switched))
    restored = require("add_book", book={**target, "name": book["name"], "author": book["author"]})
    assert restored["id"] == book["id"] and restored["skipShelfRefresh"] is True

    assert exchange("export")["books"] == 2
    exported = inbox / "kindle-legado-backup.zip"
    with ZipFile(exported) as archive:
        contents = {key: archive.read(key) for key in archive.namelist()}
    saved = json.loads(contents["bookshelf.json"])
    assert {row["name"]: row["canUpdate"] for row in saved} == {"灯塔": False, "雨夜": True}
    shutil.copyfile(exported, inbox / "legado-backup.zip")

    def backup_on(device):
        args = {"inbox": str(inbox), "state": device}
        preview = require("shelf_exchange", **args, exchange={"action": "preview", "file": "backup"})
        return require("shelf_exchange", **args, exchange={"action": "apply", "file": "backup", "token": preview["token"]})

    assert backup_on("second")["added"] == 2
    assert {row["name"]: row.get("skipShelfRefresh", False) for row in rows(state="second").values()} == {"灯塔": True, "雨夜": False}

    # A backup preview becomes stale if the user changes the setting before confirmation.
    preview = exchange("preview", file="backup")
    assert require("set_shelf_refresh", **ref(restored), skip=False)["status"] == "saved"
    assert exchange("apply", file="backup", token=preview["token"]) == {"status": "stale"}
    assert "skipShelfRefresh" not in rows()[book["id"]]
    assert require("refresh_shelf_catalog", **ref(restored), batch=True)["status"] == "refreshed"
    assert backup_on("state")["matched"] == 2
    assert rows()[book["id"]]["skipShelfRefresh"] is True

    for row in saved:
        row.pop("canUpdate")
        if row["name"] == "雨夜":
            row["canUpdate"] = "false"
    with ZipFile(inbox / "legado-backup.zip", "w") as archive:
        for name, content in contents.items():
            archive.writestr(name, json.dumps(saved, ensure_ascii=False) if name == "bookshelf.json" else content)
    assert backup_on("state")["matched"] == 2
    assert rows()[book["id"]]["skipShelfRefresh"] is True
    assert "skipShelfRefresh" not in rows()[other["id"]]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=lambda value: Path(value).resolve())
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-shelf-refresh-") as temp, ThreadingHTTPServer(("127.0.0.1", 0), CatalogHandler) as server:
        server.requests = []
        server.routes = make_routes()
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            verify(args.worker, Path(temp), server)
        finally:
            server.shutdown()
            thread.join()
    print("Shelf refresh skip, manual refresh, persistence and Android backup round trip passed")


if __name__ == "__main__":
    main()
