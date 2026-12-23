"""Replay source discovery, chapter matching, failed commits, and offline return."""

import argparse
from collections import Counter
from hashlib import md5
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import sqlite3
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import quote, urlsplit

from library_replay import previous_id
from search_replay import search_server
from source_replay import AUTHOR, BOOK, KEYWORD, ReplayHandler, make_sources, request


PASSAGE = "灯塔的灯依旧亮着。远处传来船只入港的声音。"
CHAPTER_BODY = "一封未署名的信。" + PASSAGE


class SwitchHandler(ReplayHandler):
    catalogs = {
        "first": ["开篇", "来信", "海风", "尾声"],
        "second": ["序", "来信", "岔路", "开篇", "来信", "海风", "尾声"],
        "third": ["另一篇", "另一封信"],
    }
    routes = {
        "/shared/toc": "".join(
            f'<section class="{source}">' + "".join(
                f'<div class="chapter"><a class="title" href="/{source}/chapter-{i}">{title}</a></div>'
                for i, title in enumerate(catalog, 1)
            ) + "</section>"
            for source, catalog in catalogs.items()
        ),
        **{f"/{source}/book": f'<h1>{BOOK}</h1><span class="author">{AUTHOR}</span><a class="toc" href="/shared/toc">目录</a>'
           for source in catalogs},
        **{f"/{source}/chapter-{i}": f"<article>{CHAPTER_BODY}</article>"
           for source, chapter_names in catalogs.items() for i in range(1, len(chapter_names) + 1)},
        "/second/chapter-5": f"<article>备用源补录了章首。{CHAPTER_BODY}</article>",
    }

    def do_GET(self):
        path = urlsplit(self.path).path
        self.server.visits[path] += 1
        if path == self.server.blocked:
            self.send_error(503)
            return
        if path.endswith("/search"):
            source = path.split("/")[1]
            data = (f'<div class="result"><a class="name" href="/{source}/book">{BOOK}</a>'
                    f'<span class="author">{AUTHOR}</span></div>').encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
            return
        super().do_GET()


def source_spec(origin, label):
    spec = make_sources(origin)[0]
    spec.update(bookSourceName=label, bookSourceUrl=f"{origin}/{label}",
                searchUrl=origin + f"/{label}/search?key={{{{key}}}}")
    spec["ruleToc"]["chapterList"] = f"@css:.{label} .chapter"
    return spec


def verify_switch_resume(command, origin, server):
    def require(op, **fields):
        reply = request(command, op, **fields)
        assert reply["ok"], (op, reply)
        return reply["result"]

    html, api = make_sources(origin)
    slow = [dict(html, bookSourceName=f"A{index:02}", bookSourceUrl=f"{origin}/slow/{index}",
                 searchUrl=f"{origin}/slow/{index}/search") for index in range(12)]
    # This fixture serves one fixed search page. The device replay checks the actual book-name query.
    healthy = dict(html, bookSourceName="Z 备用源", searchUrl=html["searchUrl"].replace("{{key}}", quote(KEYWORD)))
    current, alternate, *_ = require("import", sources=[api, healthy, *slow])["files"]
    saved = require("add_book", book=dict(name=BOOK, author=AUTHOR, source=current,
                    bookUrl=origin + "/json/book", tocUrl=origin + "/json/toc"))
    first = require("switch_sources", id=saved["id"])
    assert first["books"] == [] and first["unfinished"] > 0 and not server.visits["/html/search"], first
    offset = first.get("nextSourceOffset")
    assert offset is not None and 0 < offset <= len(slow), first
    paths = [f"/slow/{index}/search" for index in range(offset)]
    earlier = [server.visits[path] for path in paths]
    resumed = require("switch_sources", id=saved["id"], sourceOffset=offset)
    assert resumed["unfinished"] == 0 and "nextSourceOffset" not in resumed, resumed
    assert [row["source"] for row in resumed["books"]] == [alternate], resumed
    assert [server.visits[path] for path in paths] == earlier
    assert not server.visits["/json/search"] and server.visits["/html/search"] == 1
    assert require("shelf") == [saved]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-source-switch-") as directory:
        root = Path(directory)
        progress = root / "progress"
        progress.mkdir()
        command = [str(args.worker.resolve()), str(root / "source-state")]

        def require(op, **fields):
            response = request(command, op, **fields)
            assert response["ok"], (op, response)
            return response["result"]

        def prepare(label):
            return require("prepare_switch", id=book_id, source=sources[label],
                           url=f"{origin}/{label}/book", progress=str(progress))

        def opened(plan, index, *, manual):
            return dict(id=book_id, binding=plan["binding"], target=plan["target"],
                        chapter=plan["chapters"][index]["url"], progress=str(progress), manual=manual)

        with ThreadingHTTPServer(("127.0.0.1", 0), SwitchHandler) as server:
            server.visits, server.blocked = Counter(), None
            thread = Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                origin = f"http://127.0.0.1:{server.server_port}"
                require("import", sources=[source_spec(origin, label) for label in server.RequestHandlerClass.catalogs])
                sources = {row["name"]: row["source"] for row in require("sources")}
                toc = origin + "/shared/toc"
                saved = require("add_book", book={"source": sources["first"], "bookUrl": origin+"/first/book",
                                                 "tocUrl": toc, "name": BOOK, "author": AUTHOR})
                book_id = saved["id"]
                original_chapters = require("toc", source=sources["first"], url=toc)
                assert [chapter["name"] for chapter in original_chapters] == SwitchHandler.catalogs["first"]
                current_chapter = original_chapters[1]["url"]
                require("content", source=sources["first"], url=current_chapter)
                old_path = progress / f"{book_id}.json"
                original = {"version": 1, "source": sources["first"], "toc": toc, "chapter": current_chapter,
                            "document": "1" * 16, "offset": len("一封未署名的信。".encode()), "px": 48}
                old_path.write_text(json.dumps(original))
                choices = require("switch_sources", id=book_id)["books"]
                assert {row["source"] for row in choices} == {sources["second"], sources["third"]}, choices
                matched = prepare("second")
                assert [entry["name"] for entry in matched["chapters"]] == SwitchHandler.catalogs["second"]
                assert matched["suggested"] == 4 and server.visits["/shared/toc"] == 2, matched
                original["context"] = PASSAGE
                old_path.write_text(json.dumps(original))
                args_for_switch = opened(matched, 4, manual=False)
                batch = dict(id=book_id, binding=saved["bindingId"], progress=str(progress))
                assert require("batch_switch_book", source=sources["first"], **batch)["status"] == "same"
                assert require("batch_switch_book", source=sources["third"], **batch)["status"] == "position"
                assert require("shelf") == [saved] and json.loads(old_path.read_text()) == original
                server.blocked = "/second/chapter-5"
                old_rule = next((root / "source-state").rglob(sources["first"]))
                parked_rule = old_rule.with_suffix(".hold")
                old_rule.rename(parked_rule)
                database = root / "source-state" / "reader" / "reader.db"
                source_url = f"{origin}/first"
                try:
                    with sqlite3.connect(database) as db:
                        rows = db.execute("SELECT user_ns,book_source_url,book_source_name,json,updated_at "
                                          "FROM book_sources WHERE book_source_url=?", (source_url,)).fetchall()
                        assert rows
                        db.execute("DELETE FROM book_sources WHERE book_source_url=?", (source_url,))
                    try:
                        assert not request(command, "toc", source=sources["first"], url=toc)["ok"]
                        batch_failed = request(command, "batch_switch_book", source=sources["second"], **batch)
                    finally:
                        with sqlite3.connect(database) as db:
                            db.executemany("INSERT OR REPLACE INTO book_sources "
                                           "(user_ns,book_source_url,book_source_name,json,updated_at) VALUES (?,?,?,?,?)", rows)
                finally:
                    parked_rule.rename(old_rule)
                assert not batch_failed["ok"] and batch_failed["errorCode"] == "SOURCE_HTTP_FAILED", batch_failed
                failed = request(command, "read_switch", **args_for_switch)
                assert not failed["ok"] and failed["errorCode"] == "SOURCE_HTTP_FAILED", failed
                assert require("shelf") == [saved] and list(progress.iterdir()) == [old_path]
                server.blocked = None
                second_path = progress / f'{book_id}.{previous_id(matched["target"])}.json'
                second_path.mkdir()
                failed = request(command, "read_switch", **args_for_switch)
                assert not failed["ok"] and require("shelf") == [saved], failed
                assert set(progress.iterdir()) == {old_path, second_path}, "switch left a temporary bookmark"
                second_path.rmdir()
                switched = require("read_switch", **args_for_switch)
                assert switched["id"] == book_id and switched["source"] == sources["second"], switched
                second_path = progress / f'{book_id}.{switched["bindingId"]}.json'
                second_bookmark = json.loads(second_path.read_text())
                assert second_bookmark == dict(original, source=sources["second"], chapter=args_for_switch["chapter"])
                ambiguous = prepare("third")
                assert ambiguous["suggested"] is None and require("shelf") == [switched]
                selected = require("read_switch", **opened(ambiguous, 1, manual=True))
                assert selected["id"] == book_id and selected["source"] == sources["third"]
                manual_path = progress / f'{book_id}.{selected["bindingId"]}.json'
                manual = json.loads(manual_path.read_text())
                assert manual["offset"] == 0 and manual["px"] == 48 and manual["chapter"].endswith("third/chapter-2")
                assert "context" not in manual
                assert json.loads(old_path.read_text()) == original
            finally:
                server.shutdown()
                thread.join()
        known = require("switch_sources", id=book_id)["books"]
        assert {row["source"] for row in known} == {sources["first"], sources["second"]}, known
        old = prepare("first")
        assert old["suggested"] == 1
        back = require("read_switch", **opened(old, 1, manual=False))
        assert back["id"] == back["bindingId"] == book_id
        assert json.loads(old_path.read_text()) == original and json.loads(second_path.read_text()) == second_bookmark

        # A pre-upgrade offline catalog can be migrated for its known source, even with the server down.
        legacy_state = root / "legacy-state"
        command[1] = str(legacy_state)
        require("import", sources=[source_spec(origin, label) for label in ("first", "second")])
        require("add_book", book={key: saved[key] for key in ("name", "author", "source", "bookUrl", "tocUrl")})
        catalogs = legacy_state / "reader/data/local/chapters"
        catalogs.mkdir(parents=True, exist_ok=True)
        legacy_file = catalogs / (md5(toc.encode()).hexdigest() + ".json")
        legacy_file.write_text(json.dumps([{"title": chapter["name"], "url": chapter["url"], "index": i}
                                           for i, chapter in enumerate(original_chapters)]))
        assert require("toc", source=sources["first"], url=toc) == original_chapters
        assert legacy_file.exists() and len(list(catalogs.glob("*.json"))) == 2
        assert not request(command, "toc", source=sources["second"], url=toc)["ok"], "an unrelated source reused the old catalog"
    with TemporaryDirectory(prefix="kindle-legado-switch-resume-") as state, search_server() as server:
        verify_switch_resume([str(args.worker.resolve()), state], f"http://127.0.0.1:{server.server_port}", server)
    print("Source discovery, continuation, chapter matching, failure rollback, manual selection, and offline return passed")


if __name__ == "__main__":
    main()
