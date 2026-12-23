"""Replay Android annotations through the Kindle bookshelf backup entry point."""

import argparse
import fcntl
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
from shutil import copyfile
from tempfile import TemporaryDirectory
from threading import Thread
from zipfile import ZipFile

from android_epub_replay import fragment_fixture
from source_replay import AUTHOR, BOOK, CHAPTERS, ReplayHandler, make_sources, request


def bridge(worker, root):
    inbox = root / "inbox"
    (inbox / "books").mkdir(parents=True)
    work = [str(worker), str(root / "state")]

    def require(op, **fields):
        result = request(work, op, **fields)
        assert result["ok"], result
        return result["result"]

    def exchange(action, **fields):
        return require("shelf_exchange", inbox=str(inbox), progress=str(root / "progress"),
                       exchange={"action": action, "file": "backup", **fields})

    def restore(expected):
        preview = exchange("preview")
        assert preview["annotations"] == expected, preview
        result = exchange("apply", token=preview["token"])
        assert result["status"] == "applied", result
        return result["marks"]

    return inbox, require, exchange, restore


def verify(worker, root, origin):
    inbox, require, exchange, restore = bridge(worker, root)
    (inbox / "books/来信.txt").write_text("第一章 海风\n　　雾从海上飘来。那里亮起了一盏灯。\n"
                                         "一二一二一。谁在窗外？\n第二章 起航\n")
    assert require("import_local_books", inbox=str(inbox))["added"] == 1
    [local] = require("shelf")
    [_, source] = require("import", sources=make_sources(origin))["files"]
    book_url, toc_url, chapter_url = (origin + "/json/" + part for part in ("book", "toc", "chapter-1"))
    online = require("add_book", book={"name": BOOK, "author": AUTHOR, "source": source,
                                      "bookUrl": book_url, "tocUrl": toc_url})
    base = dict(bookName=local["name"], bookAuthor=local["author"], chapterName="第一章 海风", chapterIndex=0)
    bookmark = dict(base, time=1796800000000, bookText="第一章 海风\n雾从海上飘来。那里亮起了一盏灯。", content="手机书签")
    highlight = dict(base, time=1796800000001, bookUrl="/sdcard/Books/来信.txt", bookText="那里亮起了\n一盏灯。", note="手机笔记")
    ambiguous = dict(base, time=1796800000002, bookText="一二一", note="需要核对")
    remote = dict(time=1796800000003, bookName=BOOK, bookAuthor=AUTHOR, bookUrl=book_url, chapterUrl=chapter_url,
                  chapterName=CHAPTERS[0][0], chapterIndex=0, bookText="灯塔的灯依旧亮着", note="在线划线")

    def archive():
        with ZipFile(inbox / "legado-backup.zip", "w") as archive:
            archive.writestr("bookmark.json", json.dumps([bookmark]))
            archive.writestr("highlight.json", json.dumps([highlight, ambiguous, remote]))

    archive()
    preview = exchange("preview")
    with (root / "state/kindle-reading.lock").open("a+") as lease:
        fcntl.flock(lease, fcntl.LOCK_EX)
        assert exchange("apply", token=preview["token"]) == {"status": "reading"}
    assert not (root / "progress").exists()
    assert restore(4) == dict(imported=2, matched=0, pending=2)
    local_marks = root / "progress" / (local["id"] + ".json.annotations.json")
    saved = json.loads(local_marks.read_text())
    marks = {item["androidKey"][0]: item for item in saved["items"]}
    assert marks["b"]["start"] == marks["b"]["end"] and marks["b"]["quote"].startswith("雾从海上飘来。")
    assert marks["h"]["quote"] == "那里亮起了一盏灯。" and marks["h"]["note"] == "手机笔记"
    assert restore(4) == dict(imported=0, matched=2, pending=2)
    require("toc", source=source, url=toc_url, book_url=book_url)
    require("content", source=source, url=chapter_url, book_url=book_url, toc_url=toc_url)
    assert restore(4) == dict(imported=1, matched=2, pending=1)
    online_items = json.loads((root / "progress" / (online["id"] + ".json.annotations.json")).read_text())["items"]
    assert [item["quote"] for item in online_items] == [remote["bookText"]]
    highlight["note"] = "手机改了笔记"
    archive()
    assert restore(4) == dict(imported=1, matched=2, pending=1)
    saved = json.loads(local_marks.read_text())
    selected = next(item for item in saved["items"] if item["start"] < item["end"])
    assert selected["note"] == selected["androidNote"] == highlight["note"]
    selected["note"] = "Kindle 上也改过"
    saved["items"] = [selected]
    local_marks.write_text(json.dumps(saved))
    highlight["note"] = "手机再次修改"
    archive()
    assert restore(4) == dict(imported=0, matched=2, pending=2)
    assert json.loads(local_marks.read_text())["items"] == [selected]
    pending = json.loads((inbox / "legado-annotations-pending.json").read_text())
    assert sorted(item["record"]["note"] for item in pending.values()) == ["手机再次修改", "需要核对"]


def verify_android_backup(worker, root, original, backup):
    inbox, require, _, restore = bridge(worker, root)
    copyfile(original, inbox / "books" / original.name)
    copyfile(backup, inbox / "legado-backup.zip")
    assert require("import_local_books", inbox=str(inbox))["added"] == 1
    [book] = require("shelf")
    with ZipFile(backup) as archive:
        names = [name for name in ("bookmark.json", "highlight.json") if name in archive.namelist()]
        total = sum(len(json.loads(archive.read(name))) for name in names)
    assert total >= 2
    assert restore(total) == dict(imported=total, matched=0, pending=0)
    assert restore(total) == dict(imported=0, matched=total, pending=0)
    return json.loads((root / "progress" / (book["id"] + ".json.annotations.json")).read_text())


def verify_fixed_page(worker, root):
    inbox, require, _, restore = bridge(worker, root)
    fixture = root / "flow.epub"
    fragment_fixture(fixture, 3)
    with ZipFile(fixture) as flow, ZipFile(inbox / "books/回廊.epub", "w") as hybrid:
        for name in flow.namelist():
            data = flow.read(name)
            if name == "book.opf":
                data = data.replace(b"</metadata>", b'<meta property="rendition:layout">pre-paginated</meta></metadata>')
                data = data.replace(b'<itemref idref="b"/>', b'<itemref idref="b" properties="rendition:layout-reflowable"/>')
            if name.endswith(".xhtml"):
                data = data.replace(b"<head>", b'<head><meta name="viewport" content="width=600,height=800"/>')
            hybrid.writestr(name, data)
    assert require("import_local_books", inbox=str(inbox))["added"] == 1
    [book] = require("shelf")
    publication = require("toc", source="local-book", url=book["tocUrl"])
    assert publication["fixedEpub"]
    fixed = dict(time=1796800000020, bookName=book["name"], bookAuthor=book["author"],
                 chapterIndex=0, chapterName="第一章 雨夜", bookText="木门上还挂着一盏旧灯")
    flow = dict(fixed, time=1796800000021, chapterIndex=1, chapterName="第二章 来客",
                bookText="穿过临水的回廊时她听见了水声")
    with ZipFile(inbox / "legado-backup.zip", "w") as archive:
        archive.writestr("highlight.json", json.dumps([fixed, flow]))
    assert restore(2) == dict(imported=1, matched=0, pending=1)
    pending = json.loads((inbox / "legado-annotations-pending.json").read_text())
    assert [row["record"] for row in pending.values()] == [fixed]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument("--android", type=Path, nargs=2, metavar=("EPUB", "BACKUP"))
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-android-mark-") as work:
        worker = args.worker.resolve()
        with ThreadingHTTPServer(("127.0.0.1", 0), ReplayHandler) as server:
            Thread(target=server.serve_forever, daemon=True).start()
            try:
                verify(worker, Path(work) / "regression", f"http://127.0.0.1:{server.server_port}")
            finally:
                server.shutdown()
        print("Android backup import passed for TXT and cached online text, including repeat, edits, and conflicts")
        verify_fixed_page(worker, Path(work) / "hybrid")
        print("Hybrid EPUB annotations import from flowing text and preserve fixed-page originals for review")
        if args.android:
            result = verify_android_backup(worker, Path(work) / "actual", *args.android)
            print(f"Imported and verified {len(result['items'])} real Android EPUB annotations")
