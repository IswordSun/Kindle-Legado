"""Exercise cached-book export without a working source and reopen the resulting EPUB."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import resource
from shutil import copyfile
import signal
import subprocess
from tempfile import TemporaryDirectory
from threading import Thread
from xml.etree import ElementTree as ET
from zipfile import ZipFile, ZIP_STORED

from footnotes_replay import FootnotePages
from source_replay import make_sources, request


TITLES = ("第一章 带脚注", "第二章 暂缺", "第三章 长章")
LONG_TEXT = "海岸的潮汐" * 24000


def export_routes():
    routes = {**FootnotePages.routes}
    routes["/html/toc"] = "".join(
        f'<div class="chapter"><a class="title" href="{path}">{title}</a></div>'
        for path, title in zip(("notes", "missing", "long"), TITLES)
    )
    routes["/html/missing"] = "<article><p>这段正文暂未下载。</p></article>"
    routes["/html/long"] = f"<article><p>{LONG_TEXT}</p></article>"
    return routes


def seed(call, origin):
    rule = make_sources(origin)[0]
    rule["ruleContent"].update(content="@css:article@text", nextContentUrl="@css:a[rel=next]@href")
    source, = call("import", sources=rule)["files"]
    book = call("add_book", book={
        "name": "灯塔 / 海岸 <东> & 西", "author": "测试作者", "source": source,
        "bookUrl": origin + "/html/book", "tocUrl": origin + "/html/toc",
    })
    toc = call("toc", source=source, url=book["tocUrl"], book_url=book["bookUrl"])
    assert [item["name"] for item in toc] == list(TITLES)
    chapters = [
        call("content", source=source, url=toc[index]["url"],
             next=toc[index + 1]["url"] if index < len(toc) - 1 else None,
             book_url=book["bookUrl"], toc_url=book["tocUrl"])
        for index in (0, 2)
    ]
    assert len(chapters[0]["footnotes"]["references"]) == 2
    assert chapters[1]["body"] == LONG_TEXT
    return book


def check_epub(path):
    with ZipFile(path) as archive:
        mime = archive.infolist()[0]
        assert mime.filename == "mimetype" and mime.compress_type == ZIP_STORED
        assert archive.read(mime) == b"application/epub+zip"
        markup = {name: ET.fromstring(archive.read(name))
                  for name in archive.namelist() if name.endswith((".xhtml", ".opf"))}
        ns = {"x": "http://www.w3.org/1999/xhtml", "dc": "http://purl.org/dc/elements/1.1/"}
        assert markup["book.opf"].find(".//dc:title", ns).text == "灯塔 / 海岸 <东> & 西"
        assert markup["book.opf"].find(".//dc:creator", ns).text == "测试作者"
        assert markup["book.opf"].find(".//dc:description", ns).text == "已导出 2 / 3 章"
        assert [node.text for node in markup["nav.xhtml"].findall(".//x:a", ns)] == [TITLES[0], TITLES[2]]
        links = markup["chapter-0.xhtml"].findall(".//x:a", ns)
        assert len(links) == 2
        for link, text in zip(links, ("第一条注释说明。", "第二条注释说明。")):
            member, note = link.attrib["href"].split("#")
            assert text in "".join(markup[member].find(f".//*[@id='{note}']").itertext())
        body = "".join(node.text or "" for name, root in markup.items()
                       if name.startswith("chapter-") and name != "chapter-0.xhtml"
                       for node in root.findall(".//x:p", ns))
        assert body == LONG_TEXT


def verify(worker, root):
    state = root / "state"
    inbox = root / "inbox"
    inbox.mkdir()
    exports = root / "exports"

    def require(op, *, device=state, **fields):
        reply = request([str(worker), str(device)], op, **fields)
        assert reply["ok"], (op, reply)
        return reply["result"]

    with ThreadingHTTPServer(("127.0.0.1", 0), FootnotePages) as server:
        server.routes = export_routes()
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            book = seed(require, f"http://127.0.0.1:{server.server_port}")
        finally:
            server.shutdown()
            thread.join()

    before = {file: file.read_bytes() for file in state.rglob("*.txt")}
    args = dict(id=book["id"], binding=book["bindingId"], inbox=str(inbox))
    assert require("export_cached_book", **{**args, "binding": "0" * 32}, format="txt") == {"status": "changed"}
    assert not exports.exists()

    exports.mkdir()
    interrupted = exports / ".kindle-export-abandoned.part"
    interrupted.write_bytes(b"unfinished")
    with ThreadPoolExecutor(max_workers=2) as pool:
        first, second = list(pool.map(lambda _: require("export_cached_book", **args, format="txt"), range(2)))
    assert first["file"] != second["file"]
    for result in (first, second):
        assert result["status"] == "exported" and (result["exported"], result["total"]) == (2, 3), result
        assert "部分缓存" in result["file"] and "/" not in result["file"]
        exported = (exports / result["file"]).read_text()
        assert exported.startswith(book["name"] + "\n作者　测试作者")
        assert TITLES[1] not in exported and exported.index(TITLES[0]) < exported.index(TITLES[2])
        assert exported.count("第一条注释说明。") == 1 and "第二条注释说明。" in exported
        assert LONG_TEXT in exported and "2 / 3" in exported
    result = require("export_cached_book", **args, format="epub")
    path = exports / result["file"]
    check_epub(path)
    assert not interrupted.exists() and not list(exports.glob("*.part"))
    assert before == {file: file.read_bytes() for file in state.rglob("*.txt")}

    def limit_file_size():
        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
        resource.setrlimit(resource.RLIMIT_FSIZE, (64 * 1024, 64 * 1024))

    published = {path.name: path.read_bytes() for path in exports.iterdir()}
    failed = subprocess.run([str(worker), str(state)], input=json.dumps({
        "op": "export_cached_book", "format": "txt", **args,
    }), capture_output=True, text=True, timeout=30, preexec_fn=limit_file_size)
    failure = json.loads(failed.stdout)
    assert not failure["ok"] and "File too large" in failure["error"], failure
    assert published == {path.name: path.read_bytes() for path in exports.iterdir()}

    local_files = inbox / "books"
    local_files.mkdir()
    copyfile(path, local_files / path.name)
    offline = root / "offline"
    assert require("import_local_books", device=offline, inbox=str(inbox))["added"] == 1
    [local] = require("shelf", device=offline)
    toc = require("toc", device=offline, source=local["source"], url=local["tocUrl"])
    assert [entry["name"] for entry in toc["navigation"] if entry["name"] in TITLES] == [TITLES[0], TITLES[2]], toc
    body = require("content", device=offline, source=local["source"], url=toc["chapters"][0]["url"])
    assert len(body["epubNotes"]) == 2
    assert require("export_cached_book", device=offline, id=local["id"], binding=local["bindingId"],
                   inbox=str(inbox), format="txt") == {"status": "local"}

    # The same source and chapter addresses without matching work cache cannot export another book.
    other = require("add_book", book={
        "name": "另一册", "author": book["author"], "source": book["source"],
        "bookUrl": book["bookUrl"] + "-different", "tocUrl": book["tocUrl"],
    })
    assert require("export_cached_book", id=other["id"], binding=other["bindingId"],
                   inbox=str(inbox), format="epub") == {"status": "empty"}
    assert len(list(exports.iterdir())) == 3


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=lambda value: Path(value).resolve())
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-book-export-") as root:
        verify(args.worker, Path(root))
    print("Offline TXT and EPUB export, footnotes, concurrent filenames, cache isolation and EPUB reimport passed")


if __name__ == "__main__":
    main()
