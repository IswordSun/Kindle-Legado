"""Verify the native app's worker operations and shelf identity."""

import argparse
from base64 import b64decode
from concurrent.futures import ThreadPoolExecutor
from hashlib import md5
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread

from source_replay import BOOK, KEYWORD, ReplayHandler, make_sources, request


class ShelfPages(ReplayHandler):
    routes = {**ReplayHandler.routes, "/json/oversized": {"body": '"' * (2 * 1024 * 1024)}}


def binding(book):
    return {key: book[key] for key in ("source", "bookUrl", "tocUrl")}


def previous_id(book):
    identity = json.dumps([book["source"], book["bookUrl"]], ensure_ascii=False, separators=(",", ":"))
    return md5(identity.encode()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-library-") as state:
        command = [str(args.worker.resolve()), state]

        def require(op, **fields):
            response = request(command, op, **fields)
            assert response["ok"], (op, response)
            return response["result"]

        with ThreadingHTTPServer(("127.0.0.1", 0), ShelfPages) as server:
            origin = f"http://127.0.0.1:{server.server_port}"
            thread = Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                assert require("shelf") == []
                first, second = make_sources(origin)
                assert require("import", sources=first)["imported"] == 1
                assert require("import", sources=[second])["imported"] == 1
                sources = require("sources")
                assert len(sources) == 2 and all(row["enabled"] for row in sources)
                source = next(row["source"] for row in sources if row["name"] == "HTML 回放")
                second_source = next(row["source"] for row in sources if row["name"] == "JSON 回放")
                require("set_source", source=source, enabled=False)
                assert not next(row["enabled"] for row in require("sources") if row["source"] == source)
                assert not request(command, "search", source=source, key=KEYWORD, page=1)["ok"]
                require("set_source", source=source, enabled=True)
                results = require("search", source=source, key=KEYWORD, page=1)
                assert len(results) == 1 and results[0]["name"] == BOOK
                detail = require("detail", source=source, url=results[0]["bookUrl"])
                book = {key: detail[key] for key in ("name", "author", "bookUrl", "tocUrl")}
                book["source"] = source
                assert book["tocUrl"] != book["bookUrl"]
                old_id = previous_id(book)
                # Open a shelf written before there were separate book and binding IDs.
                Path(state, "kindle-shelf.json").write_text(json.dumps([dict(book, id=old_id)]))
                saved = require("add_book", book=book)
                assert saved["id"] == saved["bindingId"] == old_id
                assert require("add_book", book=book) == saved
                require("set_source", source=source, enabled=False)
                renamed = dict(first, bookSourceName="Lantern 第二版", lastUpdateTime=1234567,
                               enabled=True, kindleSourceFile="../ignored.legado.json")
                renamed["ruleSearch"] = dict(first["ruleSearch"], name="@css:.author@text")
                imported = require("import", sources=[renamed, second, renamed])
                assert imported["files"] == [source, second_source]
                assert [imported[key] for key in ("added", "updated", "unchanged", "skipped")] == [0, 1, 1, 1]
                current = next(row for row in require("sources") if row["source"] == source)
                assert current["name"] == renamed["bookSourceName"] and current["version"] == "1234567"
                assert set(current["capabilities"]) >= {"search", "toc", "content"}
                assert not current["enabled"] and require("shelf") == [saved]
                assert {path.name for path in Path(state).rglob("*.legado.json")} == {source, second_source}
                assert not request(command, "search", source=source, key=KEYWORD, page=1)["ok"]
                require("set_source", source=source, enabled=True)
                [result] = require("search", source=source, key=KEYWORD, page=1)
                assert result["name"] == book["author"] and result["bookUrl"] == book["bookUrl"]
                unchanged = require("import", sources=renamed)
                assert unchanged["files"] == [source] and unchanged["unchanged"] == 1
                # Every simultaneous save must survive the read/modify/write cycle.
                peers = [dict(book, bookUrl=f'{book["bookUrl"]}?edition={i}') for i in range(5)]
                with ThreadPoolExecutor(max_workers=5) as pool:
                    copies = list(pool.map(lambda entry: require("add_book", book=entry), peers))
                assert all(entry["name"] == BOOK for entry in copies)
                assert len({saved["id"], *(entry["id"] for entry in copies)}) == 6

                second_book = require("detail", source=second_source, url=origin + "/json/book")
                target = binding(dict(second_book, source=second_source))
                assert target["tocUrl"] != book["tocUrl"]
                # Competing readers can commit at most one switch from the same binding.
                with ThreadPoolExecutor(max_workers=2) as pool:
                    replies = list(pool.map(
                        lambda _: request(command, "switch_book", id=old_id, current=binding(book), target=target),
                        range(2),
                    ))
                [switched] = [reply["result"] for reply in replies if reply["ok"]]
                assert switched["id"] == old_id and switched["bindingId"] == previous_id(target)
                assert binding(switched) == target and switched["previousBindings"] == [binding(book)]
                assert switched == require("add_book", book=book), "adding a previous binding changed the active source"
                assert not request(command, "switch_book", id=old_id, current=target, target=binding(copies[0]))["ok"]
                assert require("shelf")[0] == switched, "a failed switch changed the shelf"

                url = require("toc", source=source, url=book["tocUrl"])[0]["url"]
                by_id = {entry["id"]: entry for entry in copies}
                first_opened, second_opened = list(by_id)[:2]
                require("content", source=source, url=url, shelf_id=first_opened, cache_only=True)
                assert require("shelf")[0] == switched, "caching moved an unread book"
                require("content", source=source, url=url, shelf_id=first_opened)
                require("content", source=source, url=url, shelf_id=second_opened)
                opened = require("shelf")
                assert [row["id"] for row in opened[:2]] == [second_opened, first_opened]
                assert require("add_book", book=by_id[first_opened]) == opened[1]
                assert require("shelf")[:2] == opened[:2], "adding an existing book changed reading order"

                unread = copies[2]
                large = dict(source=second_source, url=origin + "/json/oversized")
                for cache_only in (True, False):
                    rejected = request(command, "content", cache_only=cache_only, shelf_id=unread["id"], **large)
                    assert not rejected["ok"] and rejected.get("errorCode") == "CHAPTER_ENCODING_REQUIRED", rejected
                assert require("content", accept_body_base64=True, cache_only=True, **large) == {"cached": True}
                encoded = require("content", accept_body_base64=True, **large)
                assert b64decode(encoded["bodyBase64"], validate=True) == b'"' * (2 * 1024 * 1024)
                require("content", source=source, url=url)
                assert require("shelf") == opened, "a failed or unconfirmed reading changed the shelf"
                assert not request(command, "mark_book_opened", id=old_id, binding=old_id)["ok"]
                assert require("shelf") == opened, "a stale source changed reading order"
                require("mark_book_opened", id=first_opened, binding=by_id[first_opened]["bindingId"])
                opened = require("shelf")
                assert [row["id"] for row in opened[:2]] == [first_opened, second_opened]
                copies = [next(row for row in opened if row["id"] == copy["id"]) for copy in copies]
            finally:
                server.shutdown()
                thread.join()
        # Previously saved bindings can be selected again without consulting either server.
        restored = require("switch_book", id=old_id, current=target, target=binding(book))
        assert restored["id"] == restored["bindingId"] == old_id and restored["previousBindings"] == [target]
        books = require("shelf")
        assert len(books) == 6 and restored in books and all(entry in books for entry in copies)

        switched = require("switch_book", id=old_id, current=binding(book), target=target)
        assert not request(command, "remove_book", id=old_id, binding=old_id)["ok"]
        # A failed archive write must leave the live shelf untouched.
        history = Path(state, "kindle-shelf-removed.json")
        blocked_history = history.with_suffix(".new")
        blocked_history.mkdir()
        assert not request(command, "remove_book", id=old_id, binding=switched["bindingId"])["ok"]
        assert not history.exists() and switched in require("shelf")
        blocked_history.rmdir()
        # An interrupted visible-shelf write must keep the book and allow a retry.
        blocked = Path(state, "kindle-shelf.new")
        blocked.mkdir()
        assert not request(command, "remove_book", id=old_id, binding=switched["bindingId"])["ok"]
        assert switched in require("shelf")
        [saved_history] = json.loads(history.read_bytes())
        assert saved_history["id"] == old_id and saved_history["previousBindings"] == [binding(book)]
        blocked.rmdir()
        left = require("remove_book", id=old_id, binding=switched["bindingId"])
        assert len(left) == 5 and all(entry in left for entry in copies)
        assert left == require("remove_book", id=old_id, binding=switched["bindingId"])
        assert left == require("shelf")
        visible = json.loads(Path(state, "kindle-shelf.json").read_bytes())
        assert {row["id"] for row in visible} == {entry["id"] for entry in copies}
        readded = require("add_book", book=dict(second_book, source=second_source))
        assert readded["id"] == old_id and readded["bindingId"] == switched["bindingId"]
        assert readded["previousBindings"] == [binding(book)]
        restored = require("switch_book", id=old_id, current=target, target=binding(book))
        assert restored["id"] == old_id and restored["bindingId"] == old_id
        assert require("content", source=source, url=url)["body"]
        assert len(require("shelf")) == 6 and all(entry in require("shelf") for entry in copies)
        print("Shelf import, concurrent saves, source switches, removal, and offline re-add passed")


if __name__ == "__main__":
    main()
