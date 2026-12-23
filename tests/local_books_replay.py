"""Exercise TXT import, shelf identity, and offline native rendering."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from source_replay import request


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reader", type=Path)
    parser.add_argument("worker", type=Path)
    parser.add_argument("font", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-txt-") as temp:
        root = Path(temp)
        inbox = root / "inbox" / "books"
        inbox.mkdir(parents=True)
        state = root / "state"
        worker = [str(args.worker.resolve()), str(state)]

        def require(op, **fields):
            response = request(worker, op, **fields)
            assert response["ok"], response
            return response["result"]

        def import_books():
            return require("import_local_books", inbox=str(inbox.parent))

        first = "第一回 重逢\n　　她回头看了窗外一眼。\n\n第一○○回 来信\n　　一个人站在门口。\n"
        raw = b"\xef\xbb\xbf" + first.replace("\n", "\r\n").encode()
        (inbox / "重逢.TXT").write_bytes(raw)
        (inbox / "重逢的副本.txt").write_bytes(raw)
        (inbox / "无效.txt").write_bytes(b"abc\0xyz")
        (inbox / "空白.txt").write_text(" \n　")
        (inbox / "跳过.doc").write_bytes(b"not a supported file")
        (inbox / "跳过.txt").symlink_to(inbox / "重逢.TXT")
        with (inbox / "过大.txt").open("wb") as large:
            large.truncate(256 * 1024 * 1024 + 1)
        with ThreadPoolExecutor(max_workers=2) as pool:
            replies = list(pool.map(lambda _: import_books(), range(2)))
        assert sorted(reply["added"] for reply in replies) == [0, 1], replies
        assert sorted(reply["unchanged"] for reply in replies) == [1, 2], replies
        assert all(reply["failed"] == 3 for reply in replies), replies

        [book] = require("shelf")
        assert book["bookUrl"] == "local://" + sha256(raw).hexdigest() == book["tocUrl"]
        assert book["name"] == "重逢" and book["source"] == "local-book"
        long_paragraph = "𠀀檐下落雨，窗里还亮着灯。" * 3500
        second = "第 1 章 别离\n\n" + long_paragraph + "\n\n第二章 信封\n最后一行。"
        (inbox / "重逢.TXT").write_bytes(second.encode("gb18030"))
        assert import_books() == {"added": 1, "unchanged": 1, "failed": 3}
        alternate, original = require("shelf")
        assert alternate["name"] == original["name"] and alternate["id"] != original["id"]

        def chapters(row):
            return require("toc", source=row["source"], url=row["tocUrl"])

        def chapter_text(row, chapter):
            return require("content", source=row["source"], url=chapter["url"])["body"]

        toc = chapters(original)
        assert [chapter["name"] for chapter in toc] == ["第一回 重逢", "第一○○回 来信"]
        for file in inbox.iterdir():
            file.unlink()
        assert "".join(chapter_text(original, chapter) for chapter in toc) == first
        split = chapters(alternate)
        assert len(split) >= 3 and all(len(chapter_text(alternate, chapter).encode()) <= 96 * 1024 for chapter in split)
        assert split[0]["name"] == "第 1 章 别离" and split[-1]["name"] == "第二章 信封"
        assert "".join(chapter_text(alternate, chapter) for chapter in split) == second
        assert not request(worker, "toc", source="local-book", url="local://../../etc")["ok"]
        assert require("shelf_cover", id=book["id"], binding=book["bindingId"]) == {}

        manifest, position, output = root / "book.json", root / "position.json", root / "page.pgm"
        manifest.write_text(json.dumps({"source": original["source"], "tocUrl": original["tocUrl"]}))
        command = [str(args.reader.resolve()), "--book", str(args.font.resolve()), str(manifest),
                   *worker, str(position), str(output)]
        run = subprocess.run(command, check=True, capture_output=True, text=True, timeout=35)
        assert "chapter=1 page=1 offset=0" in run.stdout, run.stdout
        saved = json.loads(position.read_text())
        assert "finishedChapter" not in saved
        saved.update(chapter=toc[1]["url"], offset=0)
        position.write_text(json.dumps(saved))
        run = subprocess.run(command, check=True, capture_output=True, text=True, timeout=35)
        assert "chapter=2 page=1 offset=0" in run.stdout, run.stdout
        assert output.read_bytes().startswith(b"P5\n1072 1448\n255\n")
        completed = json.loads(position.read_text())
        assert completed["finishedChapter"] == toc[1]["url"]
        completed.update(chapter=toc[0]["url"], offset=0)
        position.write_text(json.dumps(completed))
        run = subprocess.run(command, check=True, capture_output=True, text=True, timeout=35)
        assert "chapter=1 page=1 offset=0" in run.stdout, run.stdout
        assert json.loads(position.read_text())["finishedChapter"] == toc[1]["url"]

        title = "第一章 缩进"
        paragraph = "她回头看了窗外一眼，天色已经暗了。"
        last = "窗里还亮着灯。"
        tidy = f"{title}\n{paragraph}\n{last}\n"
        padded = f" 　{title}　 \t\n        {paragraph}\n \t　\n\n\t　{last}\n"
        separated = f"{title}\n{paragraph}\n \t　\n\n{last}\n"
        for name, content in (("简洁", tidy), ("带缩进", padded), ("有空行", separated)):
            (inbox / f"{name}.txt").write_text(content)
        (inbox / "间距.txt").write_text("田" * 33 + "\n" + "田" * 8 + "\n")
        assert import_books()["added"] == 4
        samples = {row["name"]: row for row in require("shelf")}
        style_file = root / "reader-style.conf"

        def render(name, indent, skip, restore=None, *, line=10, paragraph_gap=14, body_top=100):
            book = samples[name]
            [chapter] = chapters(book)
            manifest.write_text(json.dumps({"source": book["source"], "tocUrl": book["tocUrl"]}))
            position.unlink(missing_ok=True)
            if restore:
                position.write_text(json.dumps(restore))
            version, suffix = (7, " 1") if skip else (6, "")
            style_file.write_text(f"WRSTYLE{version}\n42 0 {line} 52 {indent} {int(paragraph_gap > 0)} 0 "
                                  f"{paragraph_gap} 6 52{suffix}\n"
                                  f"{args.font.resolve()}\n")
            subprocess.run(command, check=True, capture_output=True, text=True, timeout=35,
                           env={**os.environ, "KL_READER_STYLE": str(style_file)})
            # Compare the body without the clock and page number in the footer.
            pixels = output.read_bytes().split(b"\n", 3)[3]
            return pixels[1072 * body_top:1072 * 1350], json.loads(position.read_text())

        bodies = []
        for indent in (0, 1):
            body_with_blanks, bookmark = render("带缩进", indent, False)
            assert body_with_blanks == render("有空行", indent, False)[0]
            assert body_with_blanks != render("简洁", indent, False)[0]
            bookmark["offset"] = padded.encode().index(last.encode())
            compact, restored = render("带缩进", indent, True, bookmark)
            assert compact == render("简洁", indent, False)[0]
            assert restored["document"] == bookmark["document"]
            assert restored["offset"] == bookmark["offset"]
            bodies.append(compact)
        header = 1072 * 70
        assert bodies[0][:header] == bodies[1][:header]
        assert bodies[0][header:] != bodies[1][header:]
        assert chapter_text(samples["带缩进"], chapters(samples["带缩进"])[0]) == padded
        for paragraph_gap in (0, 5, 12, 24):
            pixels, _ = render("间距", 0, True, line=12, paragraph_gap=paragraph_gap, body_top=72)
            starts = []
            previous_ink = False
            for y in range(len(pixels) // 1072):
                ink = min(pixels[y * 1072:(y + 1) * 1072]) < 128
                if ink and not previous_ink:
                    starts.append(y)
                previous_ink = ink
            assert len(starts) == 3, starts
            line_gap = starts[1] - starts[0]
            section_gap = starts[2] - starts[1]
            assert section_gap - line_gap == paragraph_gap - 12, (paragraph_gap, starts)
    print("TXT import, chapter splitting, paragraph layout, and offline bookmark restore passed")


if __name__ == "__main__":
    main()
