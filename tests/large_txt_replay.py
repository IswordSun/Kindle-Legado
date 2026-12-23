"""Boundary cases for the streaming TXT importer. Use --maximum for a 256 MiB book."""

from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
from tempfile import TemporaryDirectory

from source_replay import request


def verify(worker, root, maximum):
    inbox = root / "inbox" / "books"
    inbox.mkdir(parents=True)
    state = root / "state"
    cmd = [str(worker), str(state)]

    def call(op, **args):
        reply = request(cmd, op, **args)
        assert reply["ok"], (op, reply.get("error"))
        return reply["result"]

    def import_one(filename, valid=True):
        result = call("import_local_books", inbox=str(inbox.parent))
        filename.unlink()
        assert result == {
            "added": int(valid),
            "failed": int(not valid),
            "unchanged": 0,
        }, result
        assert not (state / "books" / ".importing").exists()
        if valid:
            return call("shelf")[0]

    def catalog(book):
        return call("toc", source="local-book", url=book["tocUrl"])

    def body(entry):
        return call("content", source="local-book", url=entry["url"])["body"]

    block = 65536
    # Split a four-byte character, a surrogate pair or CRLF between input blocks.
    for codec, prefix, marker in (
        ("utf-8", block - 1, "𠀀"),
        ("utf-8", block - 1, "\r\n"),
        ("gb18030", 3 * block - 2, "𠀀"),
        ("utf-16-le", block // 2 - 1, "𠀀"),
        ("utf-16-be", block // 2 - 1, "\r\n"),
    ):
        text = "a" * prefix + marker + "\n第七章 风声\r\n旅途\f归来"
        raw = text.encode(codec)
        file = inbox / "边界.txt"
        file.write_bytes(raw)
        book = import_one(file)
        h = sha256(raw).hexdigest()
        assert book["bookUrl"] == "local://" + h
        toc = catalog(book)
        assert toc[-1]["name"] == "第七章 风声"
        normalized = text.replace("\r\n", "\n").replace("\f", "\n")
        assert "".join(map(body, toc)) == normalized
        copy = state / "books" / h / "original.txt"
        assert copy.read_bytes() == raw

    # Consecutive full blocks can both start and end inside UTF-8 characters.
    file = inbox / "中文段落.txt"
    text = "春天，白帆再次回到海岸。\n" * 28000
    file.write_text(text)
    book = import_one(file)
    assert "".join(map(body, catalog(book))) == text

    file = inbox / "长行.txt"
    text = "第一章 开头\n" + "雨" * (block * 2)
    # A title-like string in the middle of a split line is not a heading.
    text += "第9章 假标题\n第二章 结尾\n完。"
    file.write_text(text)
    book = import_one(file)
    toc = catalog(book)
    assert len(toc) > 3 and toc[-1]["name"] == "第二章 结尾"
    assert all("假标题" not in x["name"] for x in toc)
    assert "".join(map(body, toc)) == text
    assert not (state / "books" / book["bookUrl"][8:] / "original.txt").exists()

    file = inbox / "长篇.txt"
    file.write_text("".join(f"第{i}章\n正文\n" for i in range(1, 16385)))
    toc = catalog(import_one(file))
    assert len(toc) == 16384 and body(toc[-1]) == "第16384章\n正文\n"
    before = call("shelf")
    for data in (
        b"\xef\xbb\xbf" + b"a" * (5 * block) + b"\xf0\x90",
        b"x" * (6 * block) + b"\x01",
        "第一章\n".encode() * 16385,
        ("第一章" + '"' * 160 + "\n").encode() * 12000,
    ):
        file.write_bytes(data)
        import_one(file, valid=False)
    with file.open("wb") as out:
        out.truncate(256 * 1024**2 + 1)
    import_one(file, valid=False)
    assert call("shelf") == before
    print(
        "TXT chunk boundaries, 16384 sections, large catalog, invalid input and rollback passed"
    )
    if not maximum:
        return

    # No newline for nearly the entire book. A read_line-based importer would
    # allocate hundreds of MiB even if it decoded the input incrementally.
    tail = "\n第二章 归来\n读到最后。".encode()
    chunk = b"a" * (1024**2)
    digest = sha256()
    with file.open("wb") as out:
        for _ in range(255):
            out.write(chunk)
            digest.update(chunk)
        end = chunk[: -len(tail)] + tail
        out.write(end)
        digest.update(end)
    book = import_one(file)
    assert book["bookUrl"] == "local://" + digest.hexdigest()
    toc = catalog(book)
    assert body(toc[0]) == "a" * 98304 and body(toc[len(toc) // 2]) == "a" * 98304
    assert body(toc[-1]) == tail[1:].decode()
    path = state / "books" / digest.hexdigest()
    offset = 0
    for row in json.loads((path / "index.json").read_bytes()):
        assert row["start"] == offset and 0 < row["end"] - offset <= 98304
        offset = row["end"]
    assert offset == 256 * 1024**2
    with (path / "body.txt").open("rb") as stream:
        actual = sha256()
        for data in iter(lambda: stream.read(1024**2), b""):
            actual.update(data)
    assert actual.digest() == digest.digest()
    print(
        "256 MiB TXT: hash, contiguous chapter offsets, first, middle and last chapters passed"
    )


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument("--maximum", action="store_true")
    args = parser.parse_args()
    with TemporaryDirectory() as temp:
        verify(args.worker.resolve(), Path(temp), args.maximum)
