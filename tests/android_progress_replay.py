"""Round-trip a reading position through the pinned Android app's actual WebDAV client."""

from argparse import ArgumentParser
from base64 import b64decode, b64encode
from contextlib import contextmanager
import fcntl
from hashlib import sha256
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import unquote

from android_books_replay import AndroidDav as AndroidBooksDav
from android_source_replay import ANDROID_RUNNER
from source_replay import AUTHOR, BOOK, ReplayHandler, make_sources
from webdav_replay import Dav, Device

TEST = "io.legado.app.model.webBook.KindleAndroidProgressTest"
PHONE_PREFIX = "/dav/legado/bookProgress/"
TEXT = "  她读完了书。𠮷🌙来时那条路还亮着灯。\n\n　　下一段从这里开始。林间响起一阵风。\n"


class AndroidDav(Dav):
    routes = {**ReplayHandler.routes, "/json/chapter-1": {"body": TEXT}}

    def phone_etag(self, revision):
        return f"progress-{revision}" if self.server.bare_phone_etag else f'"{revision}"'

    def do_PROPFIND(self):
        if unquote(self.path) != PHONE_PREFIX or self.headers.get("Depth") != "1":
            return super().do_PROPFIND()
        self.rfile.read(int(self.headers.get("Content-Length", 0)))
        if not self.authorize():
            return
        if PHONE_PREFIX not in self.server.collections:
            self.respond(404)
            return
        entry = AndroidBooksDav.entry
        rows = [entry(PHONE_PREFIX, True)]
        rows.extend(entry(path, False, len(data)) for path, (_, data) in self.server.progress.items())
        rows.extend(getattr(self.server, "extra_responses", []))
        self.respond(207, ('<D:multistatus xmlns:D="DAV:">' + "".join(rows) + "</D:multistatus>").encode())

    def do_MKCOL(self):
        if self.authorize():
            self.server.collections.add(unquote(self.path))
            self.respond(201)

    def do_GET(self):
        path = unquote(self.path)
        if path.startswith("/json/"):
            return ReplayHandler.do_GET(self)
        if not path.startswith(PHONE_PREFIX):
            return super().do_GET()
        if not self.authorize():
            return
        if path not in self.server.progress:
            self.respond(404)
            return
        revision, data = self.server.progress[path]
        self.server.phone_reads += 1
        change = getattr(self.server, "phone_change", None)
        if change is not None and change[0] == path:
            self.server.phone_change = None
            self.server.progress[path] = (revision + 1, change[1])
        etag = self.phone_etag(revision)
        if self.server.weak_phone_reads_remaining:
            self.server.weak_phone_reads_remaining -= 1
            etag = "W/" + etag
        self.respond(200, data, ETag=etag)

    def do_PUT(self):
        path = unquote(self.path)
        if not path.startswith(PHONE_PREFIX):
            return super().do_PUT()
        if not self.authorize():
            return
        data = self.rfile.read(int(self.headers["Content-Length"]))
        version = self.server.progress.get(path, (0, None))[0]
        match = self.headers.get("If-Match")
        self.server.phone_matches.append(match)
        if self.server.reject or (match is not None and match != self.phone_etag(version)) or (
            self.server.bare_phone_etag and version and match is None
        ) or (
            self.headers.get("If-None-Match") == "*" and version
        ):
            self.respond(412)
            return
        self.server.progress[path] = (version + 1, data)
        self.respond(201)


@contextmanager
def server():
    with ThreadingHTTPServer(("127.0.0.1", 0), AndroidDav) as http:
        http.progress = {}
        http.reject = False
        http.bare_phone_etag, http.phone_matches = False, []
        http.collections = {"/dav/"}
        http.phone_reads, http.weak_phone_reads_remaining = 0, 0
        thread = Thread(target=http.serve_forever, daemon=True)
        thread.start()
        try:
            yield http
        finally:
            http.shutdown()
            thread.join()


def exercise(args, root, http):
    device = Device(root, args.worker, http)
    filename = device.books / "跨端进度 + 50%.txt"
    if args.online:
        origin = f"http://127.0.0.1:{http.server_port}"
        [source] = device.require("import", sources=make_sources(origin)[1])["files"]
        device.require("add_book", book=dict(name=BOOK, author=AUTHOR, source=source,
                                           bookUrl=f"{origin}/json/book", tocUrl=f"{origin}/json/toc"))
    else:
        if args.sample:
            shutil.copyfile(args.sample, filename)
        else:
            filename.write_text("第一章 到站\n\n" + TEXT)
        assert device.require("import_local_books", inbox=str(device.inbox))["added"] == 1
    [book] = device.shelf()
    chapters = device.require("toc", source=book["source"], url=book["tocUrl"])
    for index, chapter in enumerate(chapters):
        body = device.require("content", source=book["source"], url=chapter["url"])["body"]
        if len(body.encode()) > 27_000:
            continue
        lines = [line.strip() for line in body.splitlines() if len(line.strip()) >= 14]
        if len(lines) >= 2:
            first = lines[0][10:22] if not args.sample else lines[0][-12:]
            second = lines[-1][:12]
            if first != second and body.count(first) == body.count(second) == 1:
                break
    else:
        raise AssertionError("select a sample with two distinctive text paragraphs")
    profile = json.loads(device.config.read_text())
    profile["androidProgress"] = {"directory": "legado"}
    device.config.write_text(json.dumps(profile))
    adb = ["adb", "-s", args.serial]
    port = f"tcp:{http.server_port}"
    subprocess.run([*adb, "reverse", "--no-rebind", port, port], check=True, capture_output=True)
    try:
        def phone(marker, emit):
            fixture = dict(url=profile["url"], title=chapter["name"], name=book["name"],
                           author=book["author"], index=index, body=body, marker=marker, emit=emit)
            encoded = b64encode(json.dumps(fixture, ensure_ascii=False).encode()).decode()
            output = subprocess.check_output([*adb, "shell", "am", "instrument", "-w", "-r",
                "-e", "fixture", encoded, "-e", "class", TEST, ANDROID_RUNNER], text=True, timeout=50)
            assert "OK (1 test)" in output, output
            [payload] = [line.split("=", 1)[1] for line in output.splitlines()
                         if line.startswith("INSTRUMENTATION_STATUS: kindleProgress=")]
            return json.loads(b64decode(payload))

        def step(push, **fields):
            return device.require("android_progress", config=str(device.config), progress=str(device.progress),
                                  id=book["id"], binding=book["bindingId"], push=push, **fields)

        remote = phone(first, True)
        key = PHONE_PREFIX + book["name"] + "_" + book["author"] + ".json"
        assert key in http.progress and remote["durChapterTitle"] == chapter["name"]
        before = http.phone_reads
        http.weak_phone_reads_remaining = 1
        preview = step(False)
        assert http.phone_reads == before + 2
        assert preview["status"] == "preview" and preview["excerpt"].startswith(first), (preview, first)
        assert not device.bookmark(book).exists()
        version, data = http.progress[key]
        http.progress[key] = (version + 1, data)
        assert step(False, confirm=preview["token"]) == {"status": "changed"}
        preview = step(False)
        assert step(False, confirm=preview["token"]) == {"status": "received"}
        received = device.position(book)
        assert received["offset"] == len(body[:body.index(first)].encode())
        assert received["chapter"] == chapter["url"]

        received["offset"] = len(body[:body.index(second)].encode())
        device.bookmark(book).write_text(json.dumps(received))
        preview = step(True)
        assert preview["status"] == "preview" and preview["excerpt"].startswith(second)
        http.reject = True
        assert step(True, confirm=preview["token"]) == {"status": "changed"}
        assert json.loads(http.progress[key][1]) == remote
        http.reject = False
        assert step(True, confirm=step(True)["token"]) == {"status": "sent"}
        updated = phone(second, False)
        assert updated["durChapterIndex"] == index and updated["durChapterPos"] > 0
        if not args.online:
            assert sha256(filename.read_bytes()).hexdigest() == book["bookUrl"].removeprefix("local://")
        print("Android AppWebDav ↔ Kindle native bookmark passed",
              args.sample.name if args.sample else "online source" if args.online else "UTF-16 fixture")
    finally:
        subprocess.run([*adb, "reverse", "--remove", port], check=True, capture_output=True)


def exercise_rules(args, root, http):
    from android_epub_replay import fragment_fixture

    device = Device(root, args.worker, http)
    opening = "第一章 海风"
    marker = "次日清晨来到码头"
    (device.books / "灯塔.txt").write_text(f"{opening}\n\n    CLOUD 船在桥边。\n\n{marker}，走过长街。\n")
    fragment_fixture(device.books / "回廊.epub", 3)
    fragment_fixture(device.books / "回廊 EPUB 2.epub", 2, creators=("另一位作者",))
    assert device.require("import_local_books", inbox=str(device.inbox))["added"] == 3
    origin = f"http://127.0.0.1:{http.server_port}"
    source_definition = make_sources(origin)[1]
    [source] = device.require("import", sources=source_definition)["files"]
    device.require("add_book", book=dict(name=BOOK, author=AUTHOR, source=source,
                                        bookUrl=f"{origin}/json/book", tocUrl=f"{origin}/json/toc"))
    profile = json.loads(device.config.read_text())
    profile["androidProgress"] = {"directory": "legado", "replacementRules": True}
    device.config.write_text(json.dumps(profile))

    def rule(number, pattern, replacement, *, title=False, scope="", **kwargs):
        return {"id": number, "pattern": pattern, "replacement": replacement, "scopeTitle": title,
                "scopeContent": not title, "isRegex": False, "scope": scope, **kwargs}

    rules = [
        rule(1, r"(?<=章 )海风$", "港口之行", title=True, scope="灯塔", isRegex=True),
        rule(2, r"(?<![A-Z])CLOUD(?<kept> 船在桥边。)", "安卓🌙上出现的一长串文字${kept}", scope="灯塔", isRegex=True),
        rule(3, "来客", "带伞的来客", title=True, scope="回廊"),
        rule(4, r"夜里来了一位客人(，手中拎着一把折伞。)", "凌晨两点来了位拄伞的客人$1", scope="回廊", isRegex=True),
        rule(5, r"她读完了书(。𠮷🌙来时那条路还亮着灯。)", "她把那本长篇小说读完了$1",
             scope=source_definition["bookSourceUrl"], isRegex=True),
        rule(9, "安卓🌙上出现", "手机屏幕上出现", scope="灯塔", order=9),
    ]
    file = device.inbox / "android-progress-rules.json"
    device.state.mkdir(exist_ok=True)
    (device.state / "android-replace-rules.json").write_text(json.dumps({
        "enabled": True, "rules": {"91": rule(91, "CLOUD", "KINDLE", scope="灯塔")}
    }))

    def step(book, push=False, **fields):
        return device.require("android_progress", config=str(device.config), progress=str(device.progress),
                              id=book["id"], binding=book["bindingId"], push=push, **fields)

    def units(text):
        return len(text.encode("utf-16-le")) // 2

    for book in device.shelf():
        is_epub = book["name"] == "回廊"
        if is_epub:
            title, shown, index = "第二章 来客", "第二章 带伞的来客", 1
            prior = "　　夜里来了一位客人，手中拎着一把折伞。\n　　橋邊 燈亮著。\n"
            active = prior.replace("夜里来了一位客人", "凌晨两点来了位拄伞的客人")
            expected = "穿过临水的回廊时她听见了水声"
            # Only two significant characters remain in the first XHTML file.
            retained = "折伞"
        elif book["name"] == "灯塔":
            title, shown, index = opening, "第一章 港口之行", 0
            prior = "　　CLOUD 船在桥边。\n"
            active = prior.replace("CLOUD", "手机屏幕上出现的一长串文字")
            expected = marker
            retained = "桥边"
        else:
            chapter = device.require("toc", source=source, url=book["tocUrl"])[0]
            title = shown = chapter["name"]
            index = 0
            active = f'　　{TEXT.splitlines()[0].strip().replace("她读完了书", "她把那本长篇小说读完了")}\n'
            expected = "下一段从这里开始"
            retained = "来时那条路"
        key = PHONE_PREFIX + book["name"] + "_" + book["author"] + ".json"
        offset = units(shown + "\n" + active + "　　")
        record = dict(name=book["name"], author=book["author"], durChapterIndex=index,
                      durChapterTitle=shown, durChapterPos=offset, durChapterTime=1600000000000)
        http.progress[key] = (1, json.dumps(record).encode())
        file.unlink(missing_ok=True)
        assert step(book) == {"status": "phone_rules_missing"}
        file.write_text(json.dumps(rules))
        preview = step(book)
        assert preview["status"] == "preview" and preview["excerpt"].startswith(expected), (record, preview)
        assert not device.bookmark(book).exists()
        assert step(book, confirm=preview["token"]) == {"status": "received"}
        bookmark = device.position(book)
        assert bookmark["context"].startswith(expected), bookmark

        preview = step(book, True)
        assert preview["chapter"] == shown and preview["excerpt"].startswith(expected), preview
        assert step(book, True, confirm=preview["token"]) == {"status": "sent"}
        outgoing = json.loads(http.progress[key][1])
        assert (outgoing["durChapterTitle"], outgoing["durChapterPos"]) == (shown, offset), outgoing

        retained_offset = units(shown + "\n" + active[:active.index(retained)])
        record["durChapterPos"] = retained_offset
        http.progress[key] = (http.progress[key][0] + 1, json.dumps(record).encode())
        preview = step(book)
        assert preview["excerpt"].startswith(retained), (book["name"], preview)
        assert step(book, confirm=preview["token"]) == {"status": "received"}
        bookmark = device.position(book)
        assert bookmark["context"].startswith(retained), bookmark
        preview = step(book, True)
        assert step(book, True, confirm=preview["token"]) == {"status": "sent"}
        assert json.loads(http.progress[key][1])["durChapterPos"] == retained_offset

        file.write_text(json.dumps(rules + [rule(6, "fish", "@js:'script result'", isRegex=True)]))
        assert step(book) == {"status": "phone_rules_unsupported"}
        assert device.position(book) == bookmark
        if book["name"] == "灯塔":
            file.write_text(json.dumps(rules + [
                rule(7, r"(?<=第一)章", "标题" * 200, title=True, scope="灯塔", isRegex=True),
            ]))
            assert step(book) == {"status": "phone_rules_limit"}
            accepted_version = http.progress[key]
            assert step(book, True) == {"status": "phone_rules_limit"}
            assert http.progress[key] == accepted_version
            assert device.position(book) == bookmark
        print(book["name"], "uses Android's replacement coordinates and saves the unreplaced Kindle anchor")

    title = "第一章 长章"
    long_paragraph = "灯塔" * 14000
    marker = "第二段等待下一页。"
    (device.books / "长章.txt").write_text(f"{title}\n\n{long_paragraph}\n\n{marker}\n", encoding="utf-8")
    assert device.require("import_local_books", inbox=str(device.inbox))["added"] == 1
    book = next(book for book in device.shelf() if book["name"] == "长章")
    file.write_text(json.dumps([rule(8, r"(?<=【)广告(?=】)", "", scope="长章", isRegex=True)]))
    key = PHONE_PREFIX + book["name"] + "_" + book["author"] + ".json"
    record = dict(name=book["name"], author=book["author"], durChapterIndex=0,
                  durChapterTitle=title, durChapterPos=units(f"{title}\n　　{long_paragraph}\n　　"),
                  durChapterTime=1600000000000)
    http.progress[key] = (1, json.dumps(record).encode())
    assert step(book)["excerpt"].startswith(marker)


def exercise_authors(args, root, http):
    from android_epub_replay import fragment_fixture

    device = Device(root, args.worker, http)
    name = "回廊"
    author = "Harbor Proof · 合著者"
    phone_author = "Proof, Harbor"
    fragment_fixture(device.books / "original.epub", 3, creators=("Harbor Proof", "合著者"))
    fragment_fixture(device.books / "different.epub", 3, creators=("Another Author",))
    assert device.require("import_local_books", inbox=str(device.inbox))["added"] == 2
    book = next(book for book in device.shelf() if book["author"] == author)
    assert book["name"] == name
    profile = json.loads(device.config.read_text())
    profile["androidProgress"] = {"directory": "legado"}
    device.config.write_text(json.dumps(profile))

    def step(push=False, **fields):
        return device.require("android_progress", config=str(device.config), progress=str(device.progress),
                              id=book["id"], binding=book["bindingId"], push=push, **fields)

    key = PHONE_PREFIX + f"{name}_{phone_author}.json"
    legacy = PHONE_PREFIX + f"{name}_{author}.json"
    chapter = "第二章 来客"
    before = chapter + "\n　　夜里来了一位客人，手中拎着一把折伞。\n　　橋邊 燈亮著。\n　　"
    offset = len(before.encode("utf-16-le")) // 2
    phone = dict(name=name, author=phone_author, durChapterIndex=1, durChapterTitle=chapter,
                 durChapterPos=offset, durChapterTime=1600000000000)

    def record(path, **overrides):
        revision = http.progress.get(path, (0, None))[0]
        http.progress[path] = (revision + 1, json.dumps({**phone, **overrides}).encode())

    assert step() == {"status": "missing"}
    record(legacy, author=author)
    assert step()["status"] == "preview"
    preview = step()
    record(key, author="Different name at the same key")
    assert step(confirm=preview["token"]) == {"status": "different_book"}
    assert not device.bookmark(book).exists()
    record(key)
    assert step(confirm=preview["token"]) == {"status": "changed"}
    preview = step()
    assert preview["excerpt"].startswith("穿过临水的回廊"), preview
    assert step(confirm=preview["token"]) == {"status": "received"}
    saved = device.position(book)

    del http.progress[key]
    preview = step(True)
    assert step(True, confirm=preview["token"]) == {"status": "sent"}
    assert json.loads(http.progress[legacy][1])["author"] == author
    assert key not in http.progress
    del http.progress[legacy]
    preview = step(True)
    assert step(True, confirm=preview["token"]) == {"status": "sent"}
    uploaded = json.loads(http.progress[key][1])
    assert {field: uploaded[field] for field in phone if field != "durChapterTime"} == {
        field: value for field, value in phone.items() if field != "durChapterTime"
    }, uploaded

    preview = step(True)
    remote = http.progress.copy()
    fragment_fixture(device.books / "collision.epub", 3, creators=("Harbor Proof", "另一作者"))
    assert device.require("import_local_books", inbox=str(device.inbox))["added"] == 1
    assert step() == {"status": "ambiguous_book"}
    assert step(True, confirm=preview["token"]) == {"status": "ambiguous_book"}
    assert http.progress == remote
    assert device.position(book) == saved
    print("EPUB author pairing handles original metadata, legacy destinations and same-title key collisions")


def exercise_pairs(args, root, http):
    from android_epub_replay import fragment_fixture

    device = Device(root, args.worker, http)
    fragment_fixture(device.books / "sample.epub", 3, creators=("Harbor Proof",))
    fragment_fixture(device.books / "other.epub", 3, creators=("Different Author",))
    assert device.require("import_local_books", inbox=str(device.inbox))["added"] == 2
    books = {book["author"]: book for book in device.shelf()}
    book = books["Harbor Proof"]
    config = json.loads(device.config.read_text())
    config["androidProgress"] = {"directory": "legado"}
    device.config.write_text(json.dumps(config))
    before = "第二章 来客\n　　夜里来了一位客人，手中拎着一把折伞。\n　　橋邊 燈亮著。\n　　"
    offset = len(before.encode("utf-16-le")) // 2
    phone_name = "回廊 (2) + 修订"
    filename = f"{phone_name}_Proof, Harbor.json"
    key = PHONE_PREFIX + filename
    phone = dict(name=phone_name, author="Proof, Harbor", durChapterIndex=1,
                 durChapterTitle="第二章 来客", durChapterPos=offset, durChapterTime=1600000000000)
    pair = {"action": "select", "key": filename}

    def step(row=book, push=False, **fields):
        return device.require("android_progress", config=str(device.config), progress=str(device.progress),
                              id=row["id"], binding=row["bindingId"], push=push, **fields)

    def listing(offset=0):
        return device.require("list_android_progress", config=str(device.config), offset=offset)

    assert listing() == {"status": "missing_folder"}
    http.collections.add(PHONE_PREFIX)
    http.progress[key] = (1, json.dumps(phone).encode())
    row = AndroidBooksDav.entry
    http.extra_responses = [
        row("https://other.example" + PHONE_PREFIX + "foreign.json", False, encode=False),
        row(PHONE_PREFIX + "sub/foreign.json", False),
        row(PHONE_PREFIX.rstrip("/") + "-else/foreign.json", False),
        row(PHONE_PREFIX + "deleted.json", False, status="404 Not Found"),
        row(PHONE_PREFIX + "folder.json/", True),
        row(PHONE_PREFIX + "cover.jpg", False),
    ]
    for count in range(6):
        http.progress[PHONE_PREFIX + f"0{count}.json"] = (1, b"{}")
    assert listing()["total"] == 7
    assert listing(6)["rows"] == [{"name": filename, "directory": False}]
    assert step() == {"status": "missing"}
    preview = step(pairing=pair)
    assert preview["phoneName"] == phone_name and preview["phoneAuthor"] == phone["author"], preview
    assert preview["excerpt"].startswith("穿过临水的回廊"), preview
    assert not device.bookmark(book).exists()
    http.progress[key] = (2, json.dumps(phone).encode())
    assert step(pairing=pair, confirm=preview["token"]) == {"status": "changed"}
    assert step() == {"status": "missing"}
    preview = step(pairing=pair)
    assert step(pairing=pair, confirm=preview["token"]) == {"status": "paired"}
    assert step(pairing=pair, confirm=preview["token"]) == {"status": "changed"}
    assert not device.bookmark(book).exists()
    assert step(books["Different Author"], pairing=pair) == {"status": "ambiguous_book"}

    pull = step()
    assert step(confirm=pull["token"]) == {"status": "received"}
    saved = device.position(book)
    assert saved["context"].startswith("穿过临水的回廊"), saved
    send = step(push=True)
    assert step(push=True, confirm=send["token"]) == {"status": "sent"}
    assert json.loads(http.progress[key][1])["name"] == phone_name
    assert PHONE_PREFIX + "回廊_Proof, Harbor.json" not in http.progress
    assert device.shelf() == list(books.values())

    http.credentials = b"other:example"
    device.config.write_text(json.dumps({**config, "username": "other"}))
    assert step() == {"status": "missing"}
    http.credentials = b"reader:example"
    device.config.write_text(json.dumps(config))
    del http.progress[key]
    assert step(push=True) == {"status": "pair_missing"}
    assert device.position(book) == saved
    assert step(pairing={"action": "clear"}) == {"status": "pair_cleared"}
    assert step() == {"status": "missing"}
    assert key not in http.progress and device.position(book) == saved
    print("Renamed EPUB progress lists, confirms and clears explicit pairs without guessing by title")


def exercise_chinese(args, root, http):
    from zipfile import ZipFile
    from android_epub_replay import fragment_fixture

    examples = [
        ("traditional_to_simplified", "聽見聲音", "听见声音",
         "交通燈在前方亮起，機車經過花園，㑮字符測試。",
         "交通信号灯在前方亮起，機車经过花园，𫝈字符测试。",
         "下一段從這裡開始，窗外仍然聽得到風聲。",
         "交通信号灯", "车站灯牌🌙"),
        ("simplified_to_traditional", "听见声音", "聽見聲音",
         "高速缓存在这儿，㓆字符测试。",
         "快取記憶體在這兒，𠗣字符測試。",
         "下一段从这里开始，窗外仍然听得到风声。",
         "快取記憶體", "記憶體測試🌙"),
    ]
    for mode, title, phone_title, first, phone_first, marker, pattern, replacement in examples:
        device = Device(root / mode, args.worker, http)
        profile = json.loads(device.config.read_text())
        profile["androidProgress"] = {"directory": "legado", "chineseConversion": mode, "replacementRules": True}
        device.config.write_text(json.dumps(profile))
        (device.inbox / "android-progress-rules.json").write_text(json.dumps([{
            "id": 1, "pattern": pattern, "replacement": replacement, "isRegex": False, "scopeContent": True,
        }]))
        (device.books / "简繁测试.txt").write_text(f"第一章 {title}\n\n{first}\n\n{marker}\n")
        original = root / f"{mode}.epub"
        fragment_fixture(original, 3)
        with ZipFile(original) as src, ZipFile(device.books / "sample.epub", "w") as dest:
            for name in src.namelist():
                data = src.read(name)
                if name in ("nav.xhtml", "a.xhtml"):
                    data = data.decode().replace("第二章 来客", f"第二章 {title}").replace(
                        "夜里来了一位客人，手中拎着一把折伞。", first).encode()
                if name == "b.xhtml":
                    data = data.decode().replace("橋邊\n燈亮著。", marker).encode()
                dest.writestr(name, data)
        assert device.require("import_local_books", inbox=str(device.inbox))["added"] == 2
        origin = f"http://127.0.0.1:{http.server_port}"
        source_definition = make_sources(origin)[1]
        [source] = device.require("import", sources=source_definition)["files"]
        device.require("add_book", book=dict(name=BOOK, author=AUTHOR, source=source,
                                            bookUrl=f"{origin}/json/book", tocUrl=f"{origin}/json/toc"))
        AndroidDav.routes["/json/chapter-1"] = {"body": f"{first}\n{marker}\n"}
        original_toc = ReplayHandler.routes["/json/toc"]
        AndroidDav.routes["/json/toc"] = {"items": [
            {**item, "title": f"第一章 {title}"} if index == 0 else item
            for index, item in enumerate(original_toc["items"])
        ]}

        def step(book, push=False, **fields):
            return device.require("android_progress", config=str(device.config), progress=str(device.progress),
                                  id=book["id"], binding=book["bindingId"], push=push, **fields)

        for book in device.shelf():
            index = 0
            if book["name"] == "回廊":
                index, shown = 1, f"第二章 {phone_title}"
            else:
                shown = f"第一章 {phone_title}"
            reading = f"{shown}\n　　{phone_first.replace(pattern, replacement)}\n　　"
            offset = len(reading.encode("utf-16-le")) // 2
            key = PHONE_PREFIX + f'{book["name"]}_{book["author"]}.json'
            phone = dict(name=book["name"], author=book["author"], durChapterIndex=index,
                         durChapterTitle=shown, durChapterPos=offset, durChapterTime=1600000000000)
            revision = 1
            if book["name"] == "简繁测试":
                inside_expansion = len(f"{shown}\n　　".encode("utf-16-le")) // 2 + 1
                http.progress[key] = (revision, json.dumps({**phone, "durChapterPos": inside_expansion}).encode())
                first_anchor = step(book)
                assert first_anchor.get("excerpt", "").startswith(first), (book, first_anchor)
                assert not device.bookmark(book).exists()
                revision += 1
            http.progress[key] = (revision, json.dumps(phone).encode())
            receive = step(book)
            assert receive.get("chapter") == shown and receive["excerpt"].startswith(marker), (book, receive)
            assert step(book, confirm=receive["token"]) == {"status": "received"}
            saved = device.position(book)
            assert saved["context"].startswith(marker), saved
            upload = step(book, True)
            assert step(book, True, confirm=upload["token"]) == {"status": "sent"}
            outgoing = json.loads(http.progress[key][1])
            assert (outgoing["durChapterTitle"], outgoing["durChapterPos"]) == (shown, offset), outgoing
        print(mode, "matches Android coordinates for online text, TXT and EPUB with independent replacement rules")


def exercise_automatic(args, root, http):
    http.bare_phone_etag = True
    device = Device(root, args.worker, http)
    title = "第一章 到站"
    body = "旅人合上了书。𠮷🌙来时那条路还亮着灯。\n\n下一段从这里开始。林间响起一阵风。"
    (device.books / "跨端续读.txt").write_text(f"{title}\n\n{body}\n", encoding="utf-8")
    assert device.require("import_local_books", inbox=str(device.inbox))["added"] == 1
    [book] = device.shelf()
    [chapter] = device.require("toc", source=book["source"], url=book["tocUrl"])
    config = json.loads(device.config.read_text())
    config["androidProgress"] = {"directory": "legado"}
    device.config.write_text(json.dumps(config))
    key = PHONE_PREFIX + book["name"] + "_" + book["author"] + ".json"
    bookmark = device.bookmark(book)

    def step(push=False, automatic=True, **fields):
        return device.require("android_progress", config=str(device.config), progress=str(device.progress),
                              id=book["id"], binding=book["bindingId"], push=push, auto_sync=automatic, **fields)["status"]

    def phone(prefix, index=0):
        return json.dumps(dict(name=book["name"], author=book["author"], durChapterTitle=title,
                               durChapterIndex=index, durChapterPos=len(prefix.encode("utf-16-le")) // 2,
                               durChapterTime=1), ensure_ascii=False).encode()

    prefix = title + "\n　　旅人合上了书。𠮷🌙"
    ahead = phone(prefix)
    earlier = phone(title + "\n　　旅人")
    http.progress[key] = (1, ahead)
    assert step() == "disabled" and not bookmark.exists() and http.phone_reads == 0
    config["androidProgress"]["autoSync"] = True
    device.config.write_text(json.dumps(config))
    fingerprint = 0xcbf29ce484222325
    for byte in device.config.read_bytes():
        fingerprint = ((fingerprint ^ byte) * 0x100000001b3) & 0xffffffffffffffff
    profile = f"{fingerprint:016x}"
    del http.progress[key]
    assert step() == "missing" and step(True) == "missing" and not http.progress
    http.progress[key] = (1, ahead)
    with (device.state / "kindle-reading.lock").open("w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        assert step() == "reading" and not bookmark.exists()
    http.phone_change = (key, earlier)
    assert step() == "changed" and not bookmark.exists()
    http.progress[key] = (3, ahead)
    assert step() == "received"
    saved = device.position(book)
    assert saved["context"].startswith("来时那条路") and saved["chapter"] == chapter["url"], saved
    native = {**saved, "finishedChapter": chapter["url"]}
    bookmark.write_text(json.dumps(native))
    assert step() == "unchanged" and step(True) == "unchanged"
    http.progress[key] = (4, earlier)
    assert step() == "unchanged" and device.position(book) == native
    changed = {**config, "url": config["url"] + "other/"}
    device.config.write_text(json.dumps(changed))
    reads = http.phone_reads
    assert step(True, auto_profile=profile) == "profile_changed"
    assert http.phone_reads == reads and http.progress[key] == (4, earlier)
    device.config.write_text(json.dumps(config))
    http.reject = True
    assert step(True, auto_profile=profile) == "retry" and http.progress[key] == (4, earlier)
    http.progress[key] = (5, phone(title + "\n　　" + body.split("\n")[0]))
    http.reject = False
    assert step(True, auto_profile=profile) == "unchanged"
    http.progress[key] = (6, earlier)
    assert step(True, auto_profile=profile) == "sent"
    assert "progress-6" in http.phone_matches and None not in http.phone_matches
    assert json.loads(http.progress[key][1])["durChapterPos"] == json.loads(ahead)["durChapterPos"]
    latest = phone(title + "\n　　" + body.split("\n")[0] + "\n　　下一段")
    http.progress[key] = (8, latest)
    assert step() == "received"
    received = device.position(book)
    assert received["context"].startswith("从这里开始") and received["finishedChapter"] == chapter["url"], received
    http.progress[key] = (9, phone(prefix, index=1))
    assert step() == "chapter_mismatch" and step(True) == "chapter_mismatch" and device.position(book) == received
    print("Automatic Android progress defaults off, only advances, honors ETags and retains Kindle finished state")


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=lambda item: Path(item).resolve())
    parser.add_argument("--serial", default="emulator-5554")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--sample", type=Path)
    mode.add_argument("--online", action="store_true")
    mode.add_argument("--rules", action="store_true", help="verify different Kindle and Android rule sets with controlled progress fixtures")
    mode.add_argument("--authors", action="store_true", help="verify EPUB author pairing with controlled progress fixtures")
    mode.add_argument("--pairs", action="store_true", help="verify explicit phone progress pairing for different book titles")
    mode.add_argument("--chinese", action="store_true", help="verify converted Android titles and UTF-16 positions")
    mode.add_argument("--automatic", action="store_true", help="verify automatic progress and concurrent changes")
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-android-progress-") as directory, server() as http:
        if args.automatic:
            replay = exercise_automatic
        elif args.chinese:
            replay = exercise_chinese
        else:
            replay = exercise_pairs if args.pairs else exercise_authors if args.authors else exercise_rules if args.rules else exercise
        replay(args, Path(directory), http)


if __name__ == "__main__":
    main()
