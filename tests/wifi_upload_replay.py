"""Exercise the Wi-Fi upload worker over its HTTP interface."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from fcntl import LOCK_EX, flock
from http.client import HTTPConnection
import json
from pathlib import Path
import select
import socket
import subprocess
from tempfile import TemporaryDirectory
from time import monotonic, sleep
from urllib.parse import urlencode, urlsplit

from local_epub_replay import make_large_epub
from local_fb2_replay import fb2, zipped_fb2
from source_replay import request


def wait_for(predicate):
    deadline = monotonic() + 8
    while monotonic() < deadline:
        if predicate():
            return
        sleep(.03)
    raise AssertionError("condition timed out")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument("--maximum", action="store_true", help="upload a full 256 MiB TXT")
    parser.add_argument("--mobi", type=Path, help="a DRM-free MOBI or AZW3 book")
    parser.add_argument("--fixed", type=Path, help="a valid PDF, CBZ or fixed-layout EPUB book")
    parser.add_argument("--document", nargs="+", type=Path, default=[], help="HTML, DOCX or RTF books")
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-upload-") as temporary:
        state = Path(temporary) / "state"
        command = [str(args.worker.resolve()), str(state)]
        with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as worker:
            try:
                worker.stdin.write('{"op":"upload_books","address":"127.0.0.1"}')
                worker.stdin.close()
                assert select.select([worker.stdout], [], [], 15)[0], "upload server did not start"
                ready = json.loads(worker.stdout.readline())
                address = urlsplit(ready["address"])
                assert address.hostname == "127.0.0.1"
                code = ready["code"]
                assert len(code) == 8 and code.isdecimal()

                def http(method, path, body=None, key=code, length=None):
                    conn = HTTPConnection(address.hostname, address.port, timeout=60 if args.maximum else 8)
                    headers = {"X-Kindle-Code": key}
                    if length is not None:
                        headers["Content-Length"] = str(length)
                    try:
                        conn.request(method, path, body=body, headers=headers)
                        response = conn.getresponse()
                        return response.status, response.read()
                    finally:
                        conn.close()

                def upload(name, body, **kwargs):
                    return http("POST", "/upload?" + urlencode({"name": name}), body=body, **kwargs)

                def shelf():
                    reply = request(command, "shelf")
                    assert reply["ok"], reply
                    return reply["result"]

                status, page = http("GET", "/", key="")
                assert status == 200 and b'type="file"' in page and code.encode() not in page
                assert b'id="code" type="text"' in page
                assert b"512 MiB" in page
                assert upload("样书.txt", b"chapter", key="bad")[0] == 403
                rules = [{"bookSourceName":"示例", "bookSourceUrl":"https://demo.invalid"}]
                raw = json.dumps(rules, ensure_ascii=False).encode("utf-16")
                assert b".json" in page
                assert upload("sources.json", raw, key="bad")[0] == 403
                assert upload("../sources.json", raw)[0] == 400
                assert upload("oversize.json", b"", length=16*1024*1024+1)[0] == 413
                assert upload("broken.json", b"{}")[0] == 422
                status, body = upload("自定义书源.JSON", raw)
                assert status == 200 and json.loads(body)["added"] == 1, body
                assert json.loads(upload("副本.json", raw)[1])["unchanged"] == 1
                assert len(request(command, "sources")["result"]) == 1
                assert upload("样书.doc", b"chapter")[0] == 415
                assert upload("损坏.docx", b"chapter")[0] == 422
                assert upload("损坏.pdf", b"chapter")[0] == 422
                limits = (
                    (256 * 1024 * 1024, ("txt",)),
                    (16 * 1024 * 1024, ("fb2", "fbz", "fb2.zip", "html", "htm", "docx", "rtf")),
                    (512 * 1024 * 1024, ("mobi", "azw3")),
                    ((1 << 32) - 1, ("epub", "pdf", "cbz")),
                )
                for limit, extensions in limits:
                    for extension in extensions:
                        assert upload(f"太大的样书.{extension}", b"", length=limit + 1)[0] == 413, extension
                incoming = state / "books/.wifi-upload"
                with socket.create_connection((address.hostname, address.port), timeout=8) as connection:
                    connection.sendall((
                        "POST /upload?name=unfinished.txt HTTP/1.1\r\n"
                        f"Host: {address.netloc}\r\nX-Kindle-Code: {code}\r\n"
                        "Content-Length: 200000\r\n\r\n"
                    ).encode() + b"unfinished")
                    wait_for(lambda: any(incoming.iterdir()))
                wait_for(lambda: not any(incoming.iterdir()))
                assert shelf() == []

                original = "第一章 一封信\n她在窗边读信。\n".encode("gb18030")
                changed = "第一章 一封信\n他在雨里等车。\n".encode()
                assert upload("样书.txt", original) == (200, b'{"added":true}')
                assert upload("副本.TXT", original) == (200, b'{"added":false}')
                assert upload("样书.txt", changed) == (200, b'{"added":true}')
                books = shelf()
                assert len(books) == 2 and {book["name"] for book in books} == {"样书"}
                assert books[0]["id"] != books[1]["id"]
                for book in books:
                    chapters = request(command, "toc", source=book["source"], url=book["tocUrl"])["result"]
                    chapter = request(command, "content", source=book["source"], url=chapters[0]["url"])
                    assert chapter["ok"] and chapter["result"]["body"].startswith("第一章")

                text = "第一章 夜读\n窗边有一盏灯。𠀀\n"
                utf16 = {
                    f"{encoding}{suffix}": bom + text.replace("\n", "\r\n").encode(encoding)
                    for encoding, marker in (("utf-16le", b"\xff\xfe"), ("utf-16be", b"\xfe\xff"))
                    for suffix, bom in (("", b""), ("-bom", marker))
                }
                encoded_books = {**utf16, "换页符": text.replace("\n", "\f", 1).encode()}
                for name, data in encoded_books.items():
                    assert upload(f"{name}.txt", data) == (200, b'{"added":true}'), name
                for name in encoded_books:
                    [book] = [book for book in shelf() if book["name"] == name]
                    [chapter] = request(command, "toc", source=book["source"], url=book["tocUrl"])["result"]
                    body = request(command, "content", source=book["source"], url=chapter["url"])
                    assert chapter["name"] == "第一章 夜读" and body["result"]["body"] == text, name
                for data, message in ((b"\xff\xfe\x00\xd8", "无法识别 TXT 编码"),
                                      (b"\xfe\xff\x00", "无法识别 TXT 编码"),
                                      (b"abc\x00xyz", "TXT 含有无效控制字符"),
                                      (b" \t\r\n", "TXT 没有可导入的正文")):
                    status, error = upload("不能导入.txt", data)
                    assert status == 422 and error.decode().startswith(message), (status, error)
                # A valid TXT above the old limit must reach the shelf, including
                # the final chapter, without preserving two copies of plain UTF-8.
                large = Path(temporary) / "large.txt"
                last = "第二章 终点\n读到最后。".encode()
                size = 256 * 1024**2 if args.maximum else 16 * 1024**2 + len(last)
                with large.open("wb") as file:
                    block = b"x" * 65535 + b"\n"
                    count, extra = divmod(size - len(last), len(block))
                    for _ in range(count):
                        file.write(block)
                    file.write(block[len(block) - extra:] + last)
                assert large.stat().st_size == size
                with large.open("rb") as file:
                    assert upload("大书.txt", file, length=size) == (200, b'{"added":true}')
                [book] = [book for book in shelf() if book["name"] == "大书"]
                assert not (state / "books" / book["bookUrl"].removeprefix("local://") / "original.txt").exists()
                toc = request(command, "toc", source=book["source"], url=book["tocUrl"])["result"]
                assert toc[-1]["name"] == "第二章 终点"
                assert request(command, "content", source=book["source"], url=toc[-1]["url"])["result"]["body"].endswith("读到最后。")
                print(f"TXT upload of {size} bytes and final chapter verified")
                large = Path(temporary) / "large.epub"
                make_large_epub(large)
                with large.open("rb") as file:
                    assert upload("大文件.epub", file, length=large.stat().st_size) == (200, b'{"added":true}')
                [epub] = [book for book in shelf() if book["name"] == "夜雨"]
                catalog = request(command, "toc", source=epub["source"], url=epub["tocUrl"])
                assert catalog["ok"] and catalog["result"]["chapters"]
                compressed = zipped_fb2(fb2())
                assert upload("夜雨.FB2.ZIP", compressed) == (200, b'{"added":true}')
                assert upload("夜雨.FBZ", compressed) == (200, b'{"added":false}')
                assert upload("夜雨.ZIP", compressed)[0] == 415
                if args.mobi:
                    size = args.mobi.stat().st_size
                    with args.mobi.open("rb") as data:
                        assert upload(args.mobi.name, data, length=size) == (200, b'{"added":true}')
                        data.seek(0)
                        assert upload(f"副本{args.mobi.suffix.upper()}", data, length=size) == (200, b'{"added":false}')
                    print(f"{args.mobi.suffix} upload and duplicate detection passed at {size} bytes")
                if args.fixed:
                    assert upload(args.fixed.name, args.fixed.read_bytes()) == (200, b'{"added":true}')
                for sample in args.document:
                    assert upload(sample.name, sample.read_bytes()) == (200, b'{"added":true}')
                saved = shelf()
                queued = "第一章 未导入\n这本书仍在等待。".encode()
                with ThreadPoolExecutor(max_workers=1) as reader:
                    with (state / "local-books.lock").open("a+b") as lock:
                        flock(lock, LOCK_EX)
                        upload_response = reader.submit(upload, "等待.txt", queued)
                        wait_for(lambda: any(path.stat().st_size == len(queued) for path in incoming.iterdir()))
                        assert upload("第二份.txt", b"queued")[0] == 409
                        assert http("POST", "/finish")[0] == 204
                        assert upload_response.result(timeout=3)[0] == 410
                        assert worker.wait(timeout=3) == 0
                assert shelf() == saved
                added = 5 + len(encoded_books) + bool(args.mobi) + bool(args.fixed) + len(args.document)
                assert json.loads(worker.stdout.readline()) == {"ok": True, "result": {"added": added, "sources": 2}}
                assert not incoming.exists()
                try:
                    socket.create_connection((address.hostname, address.port), timeout=1).close()
                except ConnectionRefusedError:
                    pass
                else:
                    raise AssertionError("upload port stayed open")
            finally:
                if worker.poll() is None:
                    worker.terminate()
                    try:
                        worker.wait(timeout=3)
                    except subprocess.TimeoutExpired:
                        worker.kill()
    print("Wi-Fi upload authentication, TXT encodings, format and size limits, disconnect, deduplication and cancellation passed")


if __name__ == "__main__":
    main()
