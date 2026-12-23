"""Check the optional Android reading record backup exchange."""

import argparse
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZipFile

from source_replay import request


def verify(worker, root):
    state, inbox = root / "state", root / "inbox"
    inbox.mkdir()
    command = [str(worker), str(state)]
    archive = inbox / "legado-backup.zip"

    def call(op, **fields):
        reply = request(command, op, **fields)
        assert reply["ok"], reply
        return reply["result"]

    def exchange(action, **fields):
        return call("shelf_exchange", inbox=str(inbox), exchange=dict(action=action, **fields))

    def put(*rows):
        with ZipFile(archive, "w") as z:
            z.writestr("readRecord.json", json.dumps(rows, ensure_ascii=False))

    def apply():
        preview = exchange("preview_history")
        assert preview["status"] == "history_preview", preview
        received = exchange("apply_history", token=preview["token"])
        assert received == dict(preview, status="history_applied"), received
        return received

    def record(device, seconds, *, book="三國志演義", author="羅貫中", last=1796900000000):
        return dict(deviceId=device, bookName=book, author=author, readTime=seconds * 1000, lastRead=last)

    source = call("import", sources={"bookSourceName": "史籍", "bookSourceUrl": "https://example.test"})["files"][0]
    book = {"source": source, "bookUrl": "https://example.test/sanguo", "tocUrl": "https://example.test/toc",
            "name": "三國志演義", "author": "羅貫中"}
    saved = call("add_book", book=book)
    ledger = state / "reading-time-v2"
    original = f'1 120\n20261210 120\nyears\n2026 120\nbooks\n{saved["id"]} 120 "三國志演義"\t20261210:120\n'
    ledger.write_text(original)
    first = dict(record("phone", 600), lastChapterTitle="桃園結義", lastChapterIndex=0, lastChapterPos=24)
    second = record("tablet", 900)
    other = record("phone", 120, book="桃花源記", author="陶淵明")
    put(first, second, other, record("", 9000), dict(first, readTime=-1))
    preview = exchange("preview_history")
    assert (preview["added"], preview["ignored"]) == (3, 2), preview
    assert not (state / "android-read-records.json").exists()
    put(first, second, other)
    assert exchange("apply_history", token=preview["token"]) == {"status": "history_stale"}
    assert apply()["added"] == 3
    stats = call("reading_statistics")
    assert stats["imported"] == "1620"
    assert stats["ranking"] == [{"title": book["name"], "seconds": "1620"},
                                {"title": other["bookName"], "seconds": "120"}]
    stable = (state / "android-read-records.json").stat().st_mtime_ns
    assert apply()["updated"] == 0
    assert (state / "android-read-records.json").stat().st_mtime_ns == stable
    put(dict(first, readTime=800000), dict(first, lastRead=first["lastRead"] + 1000, lastChapterPos=119), second, other)
    assert apply()["updated"] == 1
    put(first)
    assert apply()["updated"] == 0

    exported = exchange("export_history")
    assert (exported["status"], exported["records"], exported["ignored"]) == ("history_exported", 4, 0), exported
    with ZipFile(inbox / "kindle-reading-history.zip") as z:
        rows = json.loads(z.read("readRecord.json"))
    [kindle] = [row for row in rows if row["deviceId"].startswith("kindle-legado-")]
    assert kindle["readTime"] == 120000 and kindle["lastRead"] == 1796860800000, kindle
    [phone] = [row for row in rows if row["deviceId"] == "phone" and row["bookName"] == book["name"]]
    assert (phone["readTime"], phone["lastRead"]) == (800000, first["lastRead"] + 1000), phone
    assert (phone["lastChapterTitle"], phone["lastChapterIndex"], phone["lastChapterPos"]) == ("桃園結義", 0, 119)
    put(*rows)
    assert apply()["ignored"] == 1
    assert call("reading_statistics")["imported"] == "1820"
    assert exchange("export_history") == exported
    with ZipFile(inbox / "kindle-reading-history.zip") as z:
        assert json.loads(z.read("readRecord.json")) == rows

    # Android has no book-source identity in history. Keep an ambiguous title separate.
    call("add_book", book=dict(book, bookUrl="https://example.test/another-edition"))
    assert call("reading_statistics")["ranking"] == [
        {"title": book["name"], "seconds": "1700"},
        {"title": book["name"], "seconds": "120"},
        {"title": other["bookName"], "seconds": "120"}]
    assert ledger.read_text() == original
    assert saved["id"] in {row["id"] for row in call("shelf")}
    print("Android reading history preview, repeat import, old snapshots, device deduplication, ranked totals and export passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-reading-history-") as temp:
        verify(args.worker.resolve(), Path(temp))
