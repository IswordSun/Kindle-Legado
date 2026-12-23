"""Drive the real C search loop and worker, including cancellation and a second batch."""

from hashlib import sha256
from http.server import ThreadingHTTPServer
from pathlib import Path
from subprocess import run
import sys
from tempfile import TemporaryDirectory
from threading import Thread

from book_export_replay import export_routes, seed
from epub_footnotes_replay import make_book
from footnotes_replay import FootnotePages
from local_epub_replay import make_epub
from source_replay import request


def verify(reader, worker, root):
    state = str(root / "state")

    def call(op, **fields):
        reply = request([worker, state], op, **fields)
        assert reply["ok"], reply
        return reply["result"]

    def scan(book, urls, query, count, first=0, skipped=0):
        run([reader, worker, state, book["source"], book["bookUrl"], book["tocUrl"], query,
             str(count), str(first), str(skipped), *urls], check=True, timeout=30)

    inbox = root / "inbox/books"
    inbox.mkdir(parents=True)
    novel, images, notes = inbox / "长篇.txt", inbox / "插图.epub", inbox / "脚注.epub"
    novel.write_text("".join(f"第{i}章 远航\n夜航归来。{'Harbour' if i in (7, 517) else '海风'}\n"
                             for i in range(1, 521)))
    make_epub(images, publisher_size=1, inline_size=1, repeated_images=2, illustrated_nav=True)
    make_book(notes)
    assert call("import_local_books", inbox=str(inbox.parent))["added"] == 3
    for file in (novel, images, notes):
        url = "local://" + sha256(file.read_bytes()).hexdigest()
        book = dict(source="local-book", bookUrl=url, tocUrl=url)
        toc = call("toc", source="local-book", url=url)
        chapters = toc if isinstance(toc, list) else toc["chapters"][:toc.get("linearChapterCount")]
        urls = [item["url"] for item in chapters]
        if file == novel:
            assert len(urls) == 520
            scan(book, urls, "HARBOUR", 2, first=6)
        elif file == images:
            scan(book, urls, "插图之后的正文", 1)
            scan(book, urls, "側批", 0)
        else:
            scan(book, urls, "注释后的段落", 1)

    with ThreadingHTTPServer(("127.0.0.1", 0), FootnotePages) as server:
        server.routes = export_routes()
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        origin = f"http://127.0.0.1:{server.server_port}"
        try:
            book = seed(call, origin)
        finally:
            server.shutdown()
            thread.join()
    urls = [origin + "/html/" + slug for slug in ("notes", "missing", "long")]
    scan(book, urls, "海岸的潮汐", 24000, first=2, skipped=1)
    scan(book, urls, "第一条注释说明", 0, skipped=1)
    print("Full book search OK (520 chapters, illustrated EPUB, notes, offline cache, hit limit)")


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        verify(sys.argv[1], str(Path(sys.argv[2]).resolve()), Path(tmp))
