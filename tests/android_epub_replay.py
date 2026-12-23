"""Round-trip actual EPUB chapters through Android's EPUB and WebDAV implementations."""

from argparse import ArgumentParser
from base64 import b64decode, b64encode
from html.parser import HTMLParser
import json
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
from uuid import uuid4
from zipfile import ZipFile

from android_progress_replay import ANDROID_RUNNER, PHONE_PREFIX, TEST, server
from webdav_replay import Device


class Paragraphs(HTMLParser):
    def __init__(self):
        super().__init__()
        self.paragraphs = []
        self.after_image = []
        self.images = 0
        self.current = None

    def handle_starttag(self, tag, attrs):
        if tag == "p":
            self.current = ""
        if tag in ("img", "image"):
            self.images += 1
            if self.current is not None:
                self.current = ""

    def handle_data(self, value):
        if self.current is not None:
            self.current += value

    def handle_endtag(self, tag):
        if tag == "p" and self.current is not None:
            if len(self.current.strip()) >= 36:
                text = self.current.strip()
                self.paragraphs.append(text)
                if self.images:
                    self.after_image.append(text)
            self.current = None


def table_content():
    before = "<p>石阶上方的旧钟刚响过三声，河水绕过后院缓缓北流。</p>"
    locations = "青岩 白沙 南浦 东渡 石湾 北桥 福港 听泉 兰皋 松原 山阴 清溪 云栖 文津 竹屿 长汀".split()
    rows = ["<tr><th>出发时刻登记</th><th>航线记录</th></tr>"]
    for index, location in enumerate(locations, start=1):
        text = location + "码头的客船要等潮水涨到岸边再开，掌舵人把灯挂在舷侧照着系船石。"
        rows.append(f"<tr><td>航次{index:02}</td><td>{text}</td></tr>")
    after = "".join(
        f"<p>{location}船账整理完毕，值夜的两个人关上窗户，沿着石板路回到东侧的宿舍。</p>"
        for location in reversed(locations)
    )
    return before + "<table><caption>春季渡船早班时刻表</caption><tbody>" + "".join(rows) + "</tbody></table>" + after


def fragment_fixture(path, version, illustrations=False, creators=("测试作者",), tables=False):
    image_entries = ('<item id="small" href="small.gif" media-type="image/gif"/>'
                     '<item id="large" href="large.png" media-type="image/png"/>') if illustrations else ""
    with ZipFile(path, "w") as archive:
        archive.writestr("mimetype", "application/epub+zip")
        archive.writestr("META-INF/container.xml", """<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container" version="1.0">
            <rootfiles><rootfile full-path="book.opf" media-type="application/oebps-package+xml"/></rootfiles></container>""")
        toc_entry = ('<item id="n" href="toc.ncx" media-type="application/x-dtbncx+xml"/>' if version == 2 else
                     '<item id="n" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>')
        spine_toc = ' toc="n"' if version == 2 else ''
        author_entries = "".join(f"<dc:creator>{name}</dc:creator>" for name in creators)
        archive.writestr("book.opf", f"""<package xmlns="http://www.idpf.org/2007/opf"
            xmlns:dc="http://purl.org/dc/elements/1.1/" version="{version}.0" unique-identifier="id">
            <metadata><dc:identifier id="id">fragment-replay</dc:identifier>
            <dc:title>回廊</dc:title>{author_entries}<dc:language>zh</dc:language></metadata>
            <manifest>{toc_entry}
            <item id="a" href="a.xhtml" media-type="application/xhtml+xml"/>
            <item id="b" href="b.xhtml" media-type="application/xhtml+xml"/>
            <item id="c" href="c.xhtml" media-type="application/xhtml+xml"/>{image_entries}</manifest>
            <spine{spine_toc}><itemref idref="a"/><itemref idref="b"/><itemref idref="c"/></spine></package>""")
        if version == 2:
            archive.writestr("toc.ncx", """<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1"><head/>
            <docTitle><text>回廊</text></docTitle><navMap>
            <navPoint id="a" playOrder="1"><navLabel><text>第一章 雨夜</text></navLabel><content src="a.xhtml#first"/></navPoint>
            <navPoint id="b" playOrder="2"><navLabel><text>第二章 来客</text></navLabel><content src="a.xhtml#second"/></navPoint>
            <navPoint id="c" playOrder="3"><navLabel><text>第三章 信封</text></navLabel><content src="c.xhtml#third"/></navPoint>
            </navMap></ncx>""")
        else:
            archive.writestr("nav.xhtml", """<html xmlns="http://www.w3.org/1999/xhtml"
                xmlns:epub="http://www.idpf.org/2007/ops"><head><title>目录</title></head><body>
                <nav epub:type="toc"><ol><li><a href="a.xhtml#first">第一章 雨夜</a></li>
                <li><a href="a.xhtml#second">第二章 来客</a></li>
                <li><a href="c.xhtml#third">第三章 信封</a></li></ol></nav></body></html>""")
        contents = {
            "a": '<h1 id="first">第一章 雨夜</h1><p>窗外雨势正急，木门上还挂着一盏旧灯。</p>'
                 '<h1 id="second">第二章 来客</h1><p>夜里来了一位客人，手中拎着一把折伞。</p>',
            "b": '<p>橋邊\n燈亮著。</p>'
                 '<p>穿过临水的回廊时她听见了水声。两侧的石阶被雨打湿，前面的灯还亮着。</p>',
            "c": '<p>直到远处响起三声钟，她才把伞放在门口。</p>'
                 '<h1 id="third">第三章 信封</h1><p>早上的桌上只剩一封信。</p>',
        }
        if illustrations:
            icon = Path(__file__).resolve().parents[1] / "device/assets/launch-icon.png"
            archive.writestr("large.png", icon.read_bytes())
            archive.writestr("small.gif", b64decode("R0lGODdhBAAEAIAAAAAAAAAAACwAAAAABAAEAAAICQABCBxIsCCAgAA7"))
            contents["b"] = ('<p>行内<img src="small.gif" alt="小图"/>图标和正文在一起。'
                             '<img src="large.png" alt="第一张"/>图片右侧的文字仍在这一段。</p>'
                             '<p><img src="large.png" alt="第二张"/>分隔之后的正文。</p>' + contents["b"])
        if tables:
            contents["b"] += table_content()
        for name, body in contents.items():
            archive.writestr(f"{name}.xhtml", '<html xmlns="http://www.w3.org/1999/xhtml">'
                             f'<head><title>回廊</title></head><body>{body}</body></html>')


def exercise(args, temporary, http, sample, fragment_case=False, illustrated=False, inline_images=False):
    device = Device(temporary, args.worker, http)
    shutil.copyfile(sample, device.books / "sample.epub")
    assert device.require("import_local_books", inbox=str(device.inbox))["added"] == 1
    [book] = device.shelf()
    toc = device.require("toc", source=book["source"], url=book["tocUrl"])
    profile = json.loads(device.config.read_text())
    profile["androidProgress"] = {"directory": "legado"}
    if inline_images:
        profile["androidProgress"]["inlineImages"] = True
    device.config.write_text(json.dumps(profile))
    adb = ["adb", "-s", args.serial]
    port = f"tcp:{http.server_port}"
    filename = f"kindle-epub-probe-{uuid4().hex}.epub"
    android_path = f"cache/{filename}"
    with sample.open("rb") as data:
        subprocess.run([*adb, "shell", "-T", f"run-as com.legado.app.debug sh -c 'cat > {android_path}'"],
                       stdin=data, check=True, capture_output=True)
    subprocess.run([*adb, "reverse", "--no-rebind", port, port], check=True, capture_output=True)
    try:
        def phone(index=0, title="", marker="", *, inspect=False, emit=False, image_index=None):
            fixture = dict(url=profile["url"], title=title, name=book["name"], author=book["author"],
                           index=index, body="", marker=marker, emit=emit, epubFile=filename, inspect=inspect,
                           imageIndex=image_index, inlineImages=inline_images)
            encoded = b64encode(json.dumps(fixture, ensure_ascii=False).encode()).decode()
            output = subprocess.check_output([*adb, "shell", "am", "instrument", "-w", "-r",
                "-e", "fixture", encoded, "-e", "class", TEST, ANDROID_RUNNER], text=True, timeout=55)
            assert "OK (1 test)" in output, output
            [payload] = [line.split("=", 1)[1] for line in output.splitlines()
                         if line.startswith("INSTRUMENTATION_STATUS: kindleProgress=")]
            return json.loads(b64decode(payload))

        def step(push, **fields):
            return device.require("android_progress", config=str(device.config), progress=str(device.progress),
                                  id=book["id"], binding=book["bindingId"], push=push, **fields)

        android_toc = phone(inspect=True)
        kindle_toc = {}
        for point in toc["navigation"]:
            kindle_toc.setdefault(point["name"], []).append(point["chapter"])
        if fragment_case:
            chapter = next(chapter for chapter in android_toc if chapter["title"] == "第二章 来客")
            assert chapter["url"].endswith("a.xhtml#second")
            spine, marker = 1, "穿过临水的回廊时她听见了水声"
            url = toc["chapters"][spine]["url"]
        else:
            for chapter in android_toc:
                candidates = kindle_toc.get(chapter["title"], [])
                if len(candidates) != 1 or chapter["index"] == 0:
                    continue
                [spine] = candidates
                url = toc["chapters"][spine]["url"]
                content = device.require("content", source=book["source"], url=url)
                html = b64decode(content["bodyBase64"]).decode()
                has_image = any(tag in html.lower() for tag in ("<img", "<image"))
                if "<table" in html.lower() or (not illustrated and "<svg" in html.lower()) or has_image != illustrated:
                    continue
                paragraphs = Paragraphs()
                paragraphs.feed(html)
                candidates = paragraphs.after_image if illustrated else paragraphs.paragraphs
                if not candidates:
                    continue
                marker = candidates[0][:14]
                if (not illustrated and any(c.isspace() for c in marker)) or html.count(marker) != 1:
                    continue
                break
            else:
                raise AssertionError("no distinctive EPUB paragraph in the shared table of contents")

        index, title = chapter["index"], chapter["title"]
        print(f"Sample {sample.name[:15]}: Android chapter {index}, Kindle spine item {spine}", flush=True)
        def round_trip(expected, image_index=None, query=None):
            query = marker if query is None else query
            imported = phone(index, title, query, emit=True, image_index=image_index)
            bookmark = device.bookmark(book)
            before = bookmark.read_bytes() if bookmark.exists() else None
            preview = step(False)
            assert preview["status"] == "preview" and preview["excerpt"].startswith(expected), (preview, expected)
            assert (bookmark.read_bytes() if bookmark.exists() else None) == before
            assert step(False, confirm=preview["token"]) == {"status": "received"}
            saved = device.position(book)
            assert saved["chapter"] == url and saved["offset"] >= 0, saved

            if args.reader and args.font:
                manifest = temporary / "book.json"
                manifest.write_text(json.dumps({"source": book["source"], "tocUrl": book["tocUrl"]}))
                text = subprocess.check_output([str(args.reader), "--book", str(args.font), str(manifest),
                    *device.worker, str(bookmark), str(temporary / "page.pgm")], text=True, timeout=25)
                assert f"chapter={spine + 1} page=" in text and f"offset={saved['offset']} " in text, text
                if image_index is not None:
                    assert "images=0" not in text and "images=" in text, text

            preview = step(True)
            assert preview["status"] == "preview" and preview["excerpt"].startswith(expected), preview
            assert step(True, confirm=preview["token"]) == {"status": "sent"}
            returned = phone(index, title, query, image_index=image_index)
            assert returned["durChapterPos"] == imported["durChapterPos"]
            print("Android, Kindle, Android:", expected, returned["durChapterPos"], flush=True)

        round_trip(marker)
        if illustrated:
            round_trip("【图片：小图" if fragment_case else "【图片", image_index=0)
            if fragment_case:
                round_trip("行内", query="行内")
                round_trip("【图片：第二张", image_index=2)
        print("EPUB round trip and Kindle rendering passed", sample.name[:15])
    finally:
        subprocess.run([*adb, "reverse", "--remove", port], check=True, capture_output=True)
        subprocess.run([*adb, "shell", "run-as", "com.legado.app.debug", "rm", "-f", android_path],
                       check=True, capture_output=True)


def replay_table_positions(worker, temporary, http):
    device = Device(temporary, worker, http)
    profile = json.loads(device.config.read_text())
    profile["androidProgress"] = {"directory": "legado"}
    device.config.write_text(json.dumps(profile))
    fragment_fixture(device.books / "tables.epub", 3, tables=True)
    assert device.require("import_local_books", inbox=str(device.inbox))["added"] == 1
    [book] = device.shelf()
    key = PHONE_PREFIX + f'{book["name"]}_{book["author"]}.json'
    fields = dict(config=str(device.config), progress=str(device.progress),
                  id=book["id"], binding=book["bindingId"])

    # Recorded with the 3.26101819 reader, with its chapter title and two-space indent enabled.
    cases = (
        (215, "航次03", 2),
        (682, "着系船石。", 0),
        (925, "云栖船账整理完毕", 2),
    )
    for revision, (offset, excerpt, indent) in enumerate(cases, start=1):
        wire = dict(name=book["name"], author=book["author"], durChapterTitle="第二章 来客",
                    durChapterIndex=1, durChapterPos=offset, durChapterTime=1000)
        http.progress[key] = (revision * 10, json.dumps(wire, ensure_ascii=False).encode())
        bookmark = device.bookmark(book)
        before = bookmark.read_bytes() if bookmark.exists() else None
        received = device.require("android_progress", push=False, **fields)
        assert received["status"] == "preview" and received["excerpt"].startswith(excerpt), received
        assert (bookmark.read_bytes() if bookmark.exists() else None) == before
        assert device.require("android_progress", push=False, confirm=received["token"], **fields) == {"status": "received"}
        assert device.position(book)["chapter"].endswith("/1"), device.position(book)
        sent = device.require("android_progress", push=True, **fields)
        assert sent["status"] == "preview" and sent["excerpt"].startswith(excerpt), sent
        assert device.require("android_progress", push=True, confirm=sent["token"], **fields) == {"status": "sent"}
        returned = json.loads(http.progress[key][1])
        # Kindle anchors on the first visible glyph when Android saved the indentation.
        assert (returned["durChapterIndex"], returned["durChapterPos"]) == (1, offset + indent), returned
    print("EPUB table: Android progress on a row, within a cell and after the table passed")


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=lambda value: Path(value).resolve())
    parser.add_argument("--serial", default="emulator-5554")
    parser.add_argument("--reader", type=lambda value: Path(value).resolve())
    parser.add_argument("--font", type=lambda value: Path(value).resolve())
    parser.add_argument("--sample", type=Path, nargs="+", default=[])
    parser.add_argument("--illustrated", type=Path, nargs="+", default=[])
    parser.add_argument("--table-replay", action="store_true", help="replay Android table positions without an emulator")
    args = parser.parse_args()
    if args.table_replay:
        with TemporaryDirectory(prefix="kindle-android-tables-") as directory, server() as http:
            replay_table_positions(args.worker, Path(directory), http)
        return
    for version in (2, 3):
        with TemporaryDirectory(prefix="kindle-android-fragment-") as directory, server() as http:
            root = Path(directory)
            fixture = root / f"epub{version}-fragment.epub"
            fragment_fixture(fixture, version)
            exercise(args, root, http, fixture, fragment_case=True)
    for sample in args.sample:
        with TemporaryDirectory(prefix="kindle-android-epub-") as directory, server() as http:
            exercise(args, Path(directory), http, sample)
    with TemporaryDirectory(prefix="kindle-android-illustration-spans-") as directory, server() as http:
        root = Path(directory)
        fixture = root / "illustration-spans.epub"
        fragment_fixture(fixture, 3, illustrations=True)
        exercise(args, root, http, fixture, fragment_case=True, illustrated=True)
    for sample in args.illustrated:
        for inline_images in (False, True):
            with TemporaryDirectory(prefix="kindle-android-illustrated-") as directory, server() as http:
                exercise(args, Path(directory), http, sample, illustrated=True, inline_images=inline_images)


if __name__ == "__main__":
    main()
