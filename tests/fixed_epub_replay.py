"""Replay the public IDPF fixed-layout EPUB samples through the worker and native preview."""

import argparse
from base64 import b64decode
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
from zipfile import ZIP_DEFLATED, ZipFile
import zlib

from source_replay import request


SAMPLES = (
    "page-blanche.epub", "page-blanche-bitmaps-in-spine.epub",
    "sous-le-vent.epub", "svg-in-spine.epub", "haruko-html-jpeg.epub",
)


def manga_pages(source, target, landscape=False, comic=False):
    # Haruko ends with a reflowable credits chapter. Keep the fixed manga pages intact.
    with ZipFile(source) as existing, ZipFile(target, "w") as modified:
        for member in existing.infolist():
            data = existing.read(member)
            if member.filename == "OPS/package.opf":
                credits = b'idref="about"  properties="page-spread-left rendition:layout-reflowable"'
                assert credits in data
                data = data.replace(credits, credits + b' linear="no"', 1)
                if comic:
                    data = data.replace(b'</metadata>', b'<meta name="book-type" content="comic"/></metadata>', 1)
                if landscape:
                    assert b'>portrait</meta>' in data
                    data = data.replace(b'>portrait</meta>', b'>landscape</meta>', 1)
                    item = b'idref="p02" properties="page-spread-right"'
                    assert item in data
                    data = data.replace(item, b'idref="p02" properties="rendition:spread-none"', 1)
            modified.writestr(member, data)


def linked_pages(target, samples, image_only=False, embedded=False):
    with ZipFile(samples / "page-blanche.epub") as book:
        photo = book.read("EPUB/Image/PageBlanche_Page_001.jpg")
    section = "%E5%8F%82%E8%80%83%23%E6%9D%A1%E7%9B%AE.xhtml"
    svg_property = ' properties="svg"' if embedded else ""
    opf = f"""<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="id">
      <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
        <dc:identifier id="id">urn:kindle-legado:fixed-links</dc:identifier>
        <dc:title>固定页面跳转</dc:title><dc:language>zh</dc:language>
        <meta property="dcterms:modified">2026-01-01T00:00:00Z</meta>
        <meta property="rendition:layout">pre-paginated</meta>
        <meta property="rendition:spread">landscape</meta><meta name="book-type" content="comic"/>
      </metadata>
      <manifest>
        <item id="right" href="Text/right.xhtml" media-type="application/xhtml+xml"{svg_property}/>
        <item id="left" href="Art/left.svg" media-type="image/svg+xml"/>
        <item id="text" href="Text/{section}" media-type="application/xhtml+xml"/>
        <item id="photo" href="Art/photo.jpg" media-type="image/jpeg"/>
        <item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>
      </manifest>
      <spine page-progression-direction="rtl">
        <itemref idref="right" properties="page-spread-right"/>
        <itemref idref="left" properties="page-spread-left"/>
        <itemref idref="text" linear="no" properties="rendition:layout-reflowable"/>
      </spine>
      </package>"""
    html = '<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops" lang="zh">'
    right = html + f"""<head><title>插图入口</title><meta name="viewport" content="width=600,height=800"/>
        <style>body {{ margin: 60px; }} p {{ margin: 32px 0; }} a {{ font-size: 28px; }}</style></head>
        <body><p><a href="../Art/left.svg">Open left page</a></p>
        <p><a href="{section}#%E7%9B%AE%E6%A0%87"><img src="../Art/photo.jpg" width="240" height="160" alt="Read notes"/></a></p>
        <p><a href="https://example.invalid/">外部网址</a></p>
        <p><a href="../../../missing.xhtml">未收录链接</a></p></body></html>"""
    if image_only:
        right = html + f"""<head><title>插图入口</title><meta name="viewport" content="width=600,height=800"/></head>
        <body><a href="{section}#目标"><img src="../Art/photo.jpg" width="240" height="160" alt="Read notes"/></a></body></html>"""
    if embedded:
        right = html + f"""<head><title>图内链接</title><meta name="viewport" content="width=600,height=800"/>
        <style>body {{ margin: 60px; }} p {{ margin: 24px 0; }} .map {{ margin-left: 140px; }}</style></head>
        <body><p>
        <svg xmlns="http://www.w3.org/2000/svg" width="120" height="72"
             style="width:240px;height:144px" viewBox="10 20 120 72">
           <title>内嵌图</title><g transform="translate(30 36)">
           <a href="{section}#内嵌"><rect x="10" y="10" width="36" height="20" fill="#202020"/></a></g></svg>
        </p><p class="map"><img src="../Art/photo.jpg" alt="图版"
                                 style="width:300px;height:180px" usemap="#目录图"/></p>
        <map name="目录图" id="目录图">
          <area shape="rect" coords="70,60,90,80"/>
          <area shape="circle" coords="80,70,40" href="{section}#圆形" alt="圆形区域"/>
          <area shape="poly" coords="150,20,240,20,240,120,205,120,205,60,150,60"
                href="{section}#多边" alt="多边形区域"/>
          <area shape="rect" coords="-25,125,50,200" href="{section}#矩形" alt="矩形区域"/>
          <area shape="default" href="{section}#其他" alt="其他区域"/>
        </map></body></html>"""
    left = f"""<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink"
        width="640" height="800" viewBox="20 30 640 800">
        <title>图版</title><g transform="translate(64 215)">
        <a xlink:href="../Text/{section}#%E7%9B%AE%E6%A0%87">
        <rect x="45" y="50" width="180" height="95" fill="#202020"/></a></g>
        <a href="../Text/right.xhtml"><rect x="100" y="435" width="145" height="85" fill="#555"/></a>
        </svg>"""
    sections = [
        ("mimetype", b"application/epub+zip"),
        ("META-INF/container.xml", b'<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container" version="1.0"><rootfiles><rootfile full-path="OPS/package.opf" media-type="application/oebps-package+xml"/></rootfiles></container>'),
        ("OPS/package.opf", opf),
        ("OPS/nav.xhtml", html + '<head><title>目录</title></head><body><nav epub:type="toc" id="toc"><ol><li><a href="Text/right.xhtml">插图入口</a></li><li><a href="Art/left.svg">图版</a></li></ol></nav></body></html>'),
        ("OPS/Text/right.xhtml", right),
        ("OPS/Art/left.svg", left),
        ("OPS/Art/photo.jpg", photo),
        ("OPS/Text/参考#条目.xhtml", html + '<head><title>附页</title></head><body>' +
         '<p>寻找线索。风停了，天色也渐暗。</p>' * 85 + '<p id="目标">目标段落从这里开始。</p>' +
         ''.join(f'<p id="{anchor}">{anchor}区域跳转成功。</p>' for anchor in ('内嵌', '圆形', '多边', '矩形', '其他')) +
         '</body></html>'),
    ]
    with ZipFile(target, "w") as book:
        for name, body in sections:
            book.writestr(name, body, compress_type=ZIP_DEFLATED if name != "mimetype" else None)


def verify_links(root, worker, samples):
    inbox = root / "inbox/books"
    inbox.mkdir(parents=True)
    path = inbox / "linked.epub"
    linked_pages(path, samples)
    url = "local://" + sha256(path.read_bytes()).hexdigest()
    command = [str(worker), str(root / "state")]

    def call(op, **fields):
        reply = request(command, op, **fields)
        assert reply["ok"], reply
        return reply["result"]

    assert call("import_local_books", inbox=str(inbox.parent))["added"] == 1
    toc = call("toc", source="local-book", url=url)
    assert toc["linearChapterCount"] == 2 and len(toc["chapters"]) == 3, toc
    view = dict(width=600, height=800, scale=0, crop=False, x=0, y=0)
    xhtml = call("fixed_page", url=url, index=0, view=view)
    destinations = {(link["spine"], link["fragment"]) for link in xhtml["links"]}
    assert destinations == {(1, ""), (2, "目标")}, xhtml["links"]
    image = next(link for link in xhtml["links"] if link["spine"] == 2)
    assert abs(image["x1"] - image["x0"] - 240) <= 1 and abs(image["y1"] - image["y0"] - 160) <= 1, image

    svg = call("fixed_page", url=url, index=1, view={**view, "width": 640})
    rect = next(link for link in svg["links"] if link["spine"] == 2)
    assert [rect[key] for key in ("x0", "y0", "x1", "y1")] == [89, 235, 269, 330], rect
    pixels = zlib.decompress(b64decode(svg["raster"]))
    assert pixels[260 * 640 + 180] < 60 and pixels[260 * 640 + 60] == 255
    zoom = call("fixed_page", url=url, index=1, view={**view, "width": 640, "scale": 150,
                                                       "crop": True, "x": 44, "y": 62})
    scaled = next(link for link in zoom["links"] if link["spine"] == 2)
    assert scaled != rect and scaled["x1"] > scaled["x0"]
    spread = call("fixed_page", url=url, index=0, view={**view, "width": 1180, "height": 720})
    assert (spread["first"], spread["last"]) == (0, 1)
    halves = [link for link in spread["links"] if link["spine"] == 2]
    assert len(halves) == 2 and halves[0]["x1"] < halves[1]["x0"], halves
    assert call("content", source="local-book", url=f"{url}/2")["format"] == "epub"

    comic = inbox / "linked-comic.epub"
    linked_pages(comic, samples, image_only=True)
    assert call("import_local_books", inbox=str(inbox.parent))["added"] == 1
    fingerprint = sha256(comic.read_bytes()).hexdigest()
    index = root / "state/books" / fingerprint / "fixed.json"
    old = json.loads(index.read_bytes())
    assert old["epub"]["pages"][0]["media"] == "Html"
    old["epub"].pop("linked_wrappers")
    old["epub"]["pages"][0].update(path="OPS/Art/photo.jpg", media="Image", width=0, height=0)
    index.write_text(json.dumps(old))
    url = f"local://{fingerprint}"
    call("toc", source="local-book", url=url)
    result = call("fixed_page", url=url, index=0, view=view)
    assert {(link["spine"], link["fragment"]) for link in result["links"]} == {(2, "目标")}
    assert json.loads(index.read_bytes())["epub"]["pages"][0]["media"] == "Html"

    sample = inbox / "embedded-links.epub"
    linked_pages(sample, samples, embedded=True)
    assert call("import_local_books", inbox=str(inbox.parent))["added"] == 1
    book_url = "local://" + sha256(sample.read_bytes()).hexdigest()
    full = call("fixed_page", url=book_url, index=0, view=view)
    links = full["links"]
    assert [(row["spine"], row.get("shape"), row.get("fragment")) for row in links] == [
        (None, "r", None), (2, "c", "圆形"), (2, "p", "多边"), (2, "r", "矩形"),
        (2, "r", "其他"), (2, None, "内嵌"),
    ], links
    hole, circle, polygon, rectangle, default, inline = links
    origin_x, origin_y = default["x0"], default["y0"]
    assert origin_x == 200 and default["x1"] - origin_x == 300, default
    assert abs(default["y1"] - origin_y - 180) <= 1, default
    cx, cy, radius = [n / 16 for n in circle["coords"]]
    assert (cx, radius) == (origin_x + 80, 40) and abs(cy - origin_y - 70) <= 1
    assert polygon["coords"][0::2] == [(origin_x + n)*16 for n in (150, 240, 240, 205, 205, 150)]
    assert rectangle["x0"] == origin_x and rectangle["y1"] == default["y1"]
    assert hole["x0"] < cx < hole["x1"] and hole["y0"] < cy < hole["y1"]
    assert (inline["x0"], inline["x1"]) == (120, 192), inline
    pixels = zlib.decompress(b64decode(full["raster"]))
    y = (inline["y0"] + inline["y1"]) // 2
    assert pixels[y * 600 + 156] < 60 and pixels[y * 600 + 116] == 255

    spread = call("fixed_page", url=book_url, index=0, view={**view, "width": 1180, "height": 720})
    assert (spread["first"], spread["last"]) == (0, 1)
    geom = next(row for row in spread["links"] if row.get("fragment") == "圆形")
    assert geom["x0"] > 590 and geom["coords"][0] > cx * 16, geom
    clipped = call("fixed_page", url=book_url, index=0, view={**view, "scale": 150, "crop": True, "x": 90, "y": 180})
    assert all(0 <= row["x0"] < row["x1"] <= view["width"] and
               0 <= row["y0"] < row["y1"] <= view["height"] for row in clipped["links"])
    assert next(row for row in clipped["links"] if row.get("fragment") == "圆形") != circle


def supplementary_paintings(source, target, missing=False):
    with ZipFile(source) as existing, ZipFile(target, "w") as modified:
        for member in existing.infolist():
            data = existing.read(member)
            if member.filename.endswith(".opf"):
                for index in range(1, 5):
                    item = f'<itemref idref="s{index}b"'.encode()
                    assert item in data
                    data = data.replace(item, item + b' linear="no"')
            elif member.filename.endswith("/nav.xhtml"):
                link = b'<li><a href="2a-youth-text.xhtml#t2">Youth</a></li>'
                assert link in data
                pictures = b'<li><a href="1b-childhood-painting.xhtml">Childhood painting</a></li>'
                if missing:
                    pictures += b'<li><a href="3b-manhood-painting.xhtml">Missing painting</a></li>'
                data = data.replace(link, pictures + link)
            elif missing and member.filename.endswith("/3b-manhood-painting.xhtml"):
                continue
            modified.writestr(member, data)


def verify(root, worker, reader, font, samples):
    inbox = root / "inbox/books"
    inbox.mkdir(parents=True)
    state = root / "state"
    command = [str(worker), str(state)]

    def call(op, **fields):
        reply = request(command, op, **fields)
        assert reply["ok"], reply
        return reply["result"]

    def book_url(path):
        return "local://" + sha256(path.read_bytes()).hexdigest()

    for name in SAMPLES[:-1]:
        shutil.copyfile(samples / name, inbox / name)
    manga_pages(samples / SAMPLES[-1], inbox / SAMPLES[-1])
    override = inbox / "haruko-landscape.epub"
    manga_pages(samples / SAMPLES[-1], override, landscape=True)
    comic = inbox / "haruko-comic.epub"
    manga_pages(samples / SAMPLES[-1], comic, comic=True)
    urls = {path.name: book_url(path) for path in inbox.glob("*.epub")}
    assert call("import_local_books", inbox=str(inbox.parent)) == {
        "added": len(urls), "unchanged": 0, "failed": 0,
    }
    assert call("import_local_books", inbox=str(inbox.parent))["unchanged"] == len(urls)
    books = {item["bookUrl"]: item for item in call("shelf")}
    directories = {}
    for name, url in urls.items():
        directory = state / "books" / url.removeprefix("local://")
        assert (directory / "book.epub").read_bytes() == (inbox / name).read_bytes()
        assert (directory / "epub-fixed.json").is_file() and not (directory / "epub.json").exists()
        assert books[url]["coverFile"]
        toc = call("toc", source="local-book", url=url)
        assert toc["fixedLayout"] and toc["fixedEpub"] and len(toc["chapters"]) >= 6
        directories[name] = toc
    shutil.rmtree(inbox)

    def page(name, index, expected=None, **settings):
        view = dict(width=500, height=650, scale=0, crop=False, x=0, y=0)
        view.update(settings)
        rendered = call("fixed_page", url=urls[name], index=index, view=view)
        pages = (rendered["first"], rendered["last"])
        assert pages == (expected or (index, index)), (name, index, pages)
        rendered["pixels"] = zlib.decompress(b64decode(rendered.pop("raster")))
        assert len(rendered["pixels"]) == view["width"] * view["height"]
        assert any(value < 160 for value in rendered["pixels"])
        return rendered

    xhtml, bitmap, inline_svg, svg, manga = SAMPLES
    # Simulate a previously imported EPUB whose comic pages still point at XHTML wrappers.
    comic_dir = state / "books" / urls[comic.name].removeprefix("local://")
    comic_index = comic_dir / "fixed.json"
    manga_index = state / "books" / urls[manga].removeprefix("local://") / "fixed.json"
    indexed = json.loads(comic_index.read_bytes())
    legacy = json.loads(manga_index.read_bytes())
    assert indexed["epub"]["pages"][1]["media"] == "Image"
    assert legacy["epub"]["pages"][1]["media"] == "Html"
    assert directories[comic.name]["comicLayout"]
    legacy["epub"].pop("comic")
    comic_index.write_text(json.dumps(legacy))
    assert call("toc", source="local-book", url=urls[comic.name]) == directories[comic.name]
    assert json.loads(comic_index.read_bytes()) == indexed

    legacy_directory = state / "books" / urls[xhtml].removeprefix("local://")
    fixed_index, legacy_index = (legacy_directory / name for name in ("epub-fixed.json", "epub.json"))
    previous_catalog = fixed_index.read_bytes()
    fixed_index.rename(legacy_index)
    assert call("toc", source="local-book", url=urls[xhtml]) == directories[xhtml]
    assert fixed_index.read_bytes() == previous_catalog and not legacy_index.exists()
    assert directories[xhtml]["navigation"][0]["name"] == "Dédicace"
    assert not directories[xhtml]["fixedRtl"] and directories[manga]["fixedRtl"]
    assert directories[manga]["chapters"][0]["fixedOrientation"] == 1
    assert directories[override.name]["chapters"][0]["fixedOrientation"] == 2
    manga_toc = directories[manga]
    assert manga_toc["linearChapterCount"] == 12
    assert manga_toc["chapters"][12]["linearBefore"] == 12
    assert not manga_toc["chapters"][12].get("fixedPage")
    assert any(row["chapter"] == 12 and row["chapterNumber"] == 0 for row in manga_toc["navigation"])
    # The XHTML and direct image variants include the same drawing on different spine pages.
    def ink_bounds(pixels, width):
        points = [(i % width, i // width) for i, value in enumerate(pixels) if value < 160]
        xs, ys = zip(*points)
        return min(xs), min(ys), max(xs), max(ys)
    assert ink_bounds(page(xhtml, 3)["pixels"], 500) == ink_bounds(page(bitmap, 2)["pixels"], 500)
    assert ink_bounds(page(inline_svg, 0)["pixels"], 500)[1] > 650 // 4
    plain = page(svg, 0)
    assert page(svg, 0, crop=True)["pixels"] != plain["pixels"]
    zoom = page(svg, 0, scale=200, crop=True)
    shifted = page(svg, 0, scale=200, crop=True, x=100000, y=100000)
    assert (shifted["x"], shifted["y"]) == (zoom["maxX"], zoom["maxY"])
    assert shifted["pixels"] != zoom["pixels"]
    wide = {"width": 900, "height": 520}
    page(xhtml, 0, **wide)
    page(xhtml, 3, (3, 4), **wide)
    page(manga, 1)
    spread = page(manga, 2, (1, 2), **wide)
    raw = subprocess.check_output([
        str(worker.with_name("kindle-pages")), "epub-render", str(samples / manga),
        "spread", "900", "520", "0", "0", "0", "0",
        "html", "OPS/xhtml/p03.xhtml", "600", "837",
        "html", "OPS/xhtml/p02.xhtml", "600", "837",
    ], timeout=30)
    assert spread["pixels"] == raw.split(b"\n", 1)[1]
    page(override.name, 1, **wide)
    assert not request(command, "content", source="local-book",
                       url=directories[xhtml]["chapters"][0]["url"])["ok"]

    manifest = root / "book.json"
    position = root / "position.json"
    picture = root / "page.pgm"
    toc = urls[override.name]
    chapter = directories[override.name]["chapters"][1]["url"]
    manifest.write_text(json.dumps({"source": "local-book", "tocUrl": toc}))
    position.write_text(json.dumps({"version": 1, "source": "local-book", "toc": toc,
                                    "chapter": chapter, "offset": 0, "px": 42,
                                    "document": "0000000000000000"}))
    opened = subprocess.run([str(reader), "--book", str(font), str(manifest),
                             *command, str(position), str(picture)],
                            capture_output=True, text=True, check=True, timeout=30)
    assert "fixed page=2/" in opened.stdout, opened.stdout
    assert picture.read_bytes().startswith(b"P5\n1448 1072\n255\n")
    assert json.loads(position.read_text())["chapter"] == chapter

    # An old fixed catalog keeps its page identifiers and the finished marker.
    catalog_path = manga_index.with_name("epub-fixed.json")
    fixed_bytes = manga_index.read_bytes()
    legacy = json.loads(catalog_path.read_bytes())
    legacy["navigation_version"] = 5
    del legacy["supplemental"]
    legacy["navigation"] = [row for row in legacy["navigation"] if row["index"] < 12]
    catalog_path.write_text(json.dumps(legacy))
    assert call("toc", source="local-book", url=urls[manga]) == manga_toc
    assert manga_index.read_bytes() == fixed_bytes
    appendix = manga_toc["chapters"][12]["url"]
    end = manga_toc["chapters"][11]["url"]
    assert "About this document" in b64decode(call("content", source="local-book", url=appendix)["bodyBase64"]).decode()
    manifest.write_text(json.dumps({"source": "local-book", "tocUrl": urls[manga]}))
    position.write_text(json.dumps({"version": 1, "source": "local-book", "toc": urls[manga],
                                    "chapter": appendix, "offset": 0, "px": 42,
                                    "document": "0000000000000000", "finishedChapter": end}))
    rendered = subprocess.run([str(reader), "--book", str(font), str(manifest), *command,
                               str(position), str(picture)],
                              capture_output=True, text=True, check=True, timeout=30)
    assert "chapter=13 page=" in rendered.stdout, rendered.stdout
    saved = json.loads(position.read_text())
    assert saved["chapter"] == appendix and saved["finishedChapter"] == end


def verify_supplementary_paintings(root, worker, reader, font, samples):
    inbox = root / "inbox/books"
    inbox.mkdir(parents=True)
    book = inbox / "voyage-with-supplementary-paintings.epub"
    supplementary_paintings(samples / "cole-voyage-of-life.epub", book, missing=True)
    identity = sha256(book.read_bytes()).hexdigest()
    url = f"local://{identity}"
    state = root / "state"
    command = [str(worker), str(state)]

    def call(op, **fields):
        reply = request(command, op, **fields)
        assert reply["ok"], reply
        return reply["result"]

    assert call("import_local_books", inbox=str(inbox.parent))["added"] == 1
    directory = state / "books" / identity
    catalog = directory / "epub.json"
    assert catalog.is_file() and not (directory / "fixed.json").exists()
    toc = call("toc", source="local-book", url=url)
    assert toc["linearChapterCount"] == 6 and len(toc["chapters"]) == 9
    assert toc["chapters"][6] == {"name": "Childhood painting", "url": f"{url}/6", "linearBefore": 2,
                                  "orientation": 2, "fixedPage": True, "fixedOrientation": 2}
    assert any(row["chapter"] == 6 and row["chapterNumber"] == 0 for row in toc["navigation"])
    assert "Missing painting" not in {row["name"] for row in toc["navigation"]}
    legacy = json.loads(catalog.read_bytes())
    legacy["navigation_version"] = 5
    del legacy["supplemental"]
    legacy["navigation"] = [row for row in legacy["navigation"] if row["index"] < 6]
    catalog.write_text(json.dumps(legacy))
    view = dict(width=900, height=520, scale=0, crop=False, x=0, y=0)
    rendered = call("fixed_page", url=url, index=6, view=view)
    assert (rendered["first"], rendered["last"]) == (6, 6)
    assert any(value < 160 for value in zlib.decompress(b64decode(rendered["raster"])))
    assert call("toc", source="local-book", url=url) == toc
    assert not request(command, "fixed_page", url=url, index=9, view=view)["ok"]

    manifest = root / "book.json"
    bookmark = root / "position.json"
    picture = root / "page.pgm"
    manifest.write_text(json.dumps({"source": "local-book", "tocUrl": url}))
    bookmark.write_text(json.dumps({"version": 1, "source": "local-book", "toc": url, "chapter": f"{url}/6",
                                    "offset": 0, "px": 42, "document": "0000000000000000"}))
    rendered = subprocess.run([str(reader), "--book", str(font), str(manifest), *command,
                               str(bookmark), str(picture)],
                              capture_output=True, text=True, check=True, timeout=30)
    assert "fixed supplemental page=7" in rendered.stdout, rendered.stdout
    assert picture.read_bytes().startswith(b"P5\n1448 1072\n255\n")
    assert json.loads(bookmark.read_text())["chapter"] == f"{url}/6"


def verify_mixed(root, worker, reader, font, samples):
    inbox = root / "inbox/books"
    inbox.mkdir(parents=True)
    state = root / "state"
    command = [str(worker), str(state)]
    files = {
        "cole-voyage-of-life.epub": (False, [2, 4, 6, 8], "In the first painting"),
        "haruko-html-jpeg.epub": (True, list(range(12)), "About this document"),
    }
    for name in files:
        shutil.copyfile(samples / name, inbox / name)

    def call(op, **fields):
        reply = request(command, op, **fields)
        assert reply["ok"], reply
        return reply["result"]

    assert call("import_local_books", inbox=str(inbox.parent)) == {"added": 2, "unchanged": 0, "failed": 0}
    shutil.rmtree(inbox)
    for name, (rtl, fixed, phrase) in files.items():
        original = (samples / name).read_bytes()
        fingerprint = sha256(original).hexdigest()
        directory = state / "books" / fingerprint
        assert (directory / "book.epub").read_bytes() == original
        assert (directory / "epub-fixed.json").is_file() and not (directory / "epub.json").exists()
        url = "local://" + fingerprint
        toc = call("toc", source="local-book", url=url)
        assert toc["fixedEpub"] and not toc["fixedLayout"] and toc["fixedRtl"] == rtl
        chapters = toc["chapters"]
        assert [i for i, chapter in enumerate(chapters) if chapter.get("fixedPage")] == fixed
        flow, image = (12, 11) if rtl else (1, 2)
        assert any(row["chapter"] == flow for row in toc["navigation"])
        assert chapters[image]["fixedOrientation"] == (1 if rtl else 2)
        assert chapters[flow].get("orientation", 0) == (1 if rtl else 0)
        flow_url, image_url = chapters[flow]["url"], chapters[image]["url"]
        fixed_index, legacy_index = (directory / index for index in ("epub-fixed.json", "epub.json"))
        previous_catalog = fixed_index.read_bytes()
        fixed_index.rename(legacy_index)
        content = call("content", source="local-book", url=flow_url)
        assert fixed_index.read_bytes() == previous_catalog and not legacy_index.exists()
        assert content["format"] == "epub" and phrase in b64decode(content["bodyBase64"]).decode()
        assert not request(command, "content", source="local-book", url=image_url)["ok"]
        view = dict(width=900, height=520, scale=0, crop=False, x=0, y=0)
        page = call("fixed_page", url=url, index=image, view=view)
        assert (page["first"], page["last"]) == (image, image)
        assert not request(command, "fixed_page", url=url, index=flow, view=view)["ok"]

        manifest = root / "book.json"
        position = root / "position.json"
        picture = root / "page.pgm"
        manifest.write_text(json.dumps({"source": "local-book", "tocUrl": url}))
        for index, chapter_url, marker, viewport in (
            (image, image_url, f"fixed page={image + 1}/", "1072 1448" if rtl else "1448 1072"),
            (flow, flow_url, f"chapter={flow + 1} page=", "1072 1448"),
        ):
            position.write_text(json.dumps({"version": 1, "source": "local-book", "toc": url,
                                            "chapter": chapter_url, "offset": 0, "px": 42,
                                            "document": "0000000000000000"}))
            result = subprocess.run([str(reader), "--book", str(font), str(manifest), *command,
                                     str(position), str(picture)],
                                    capture_output=True, text=True, check=True, timeout=30)
            assert marker in result.stdout, (name, index, result.stdout)
            assert picture.read_bytes().startswith(f"P5\n{viewport}\n255\n".encode())
            assert json.loads(position.read_text())["chapter"] == chapter_url


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("worker", "reader", "font", "samples"):
        parser.add_argument(arg, type=lambda path: Path(path).resolve())
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-fixed-epub-") as directory:
        root = Path(directory)
        verify(root, args.worker, args.reader, args.font, args.samples)
        verify_mixed(root / "mixed", args.worker, args.reader, args.font, args.samples)
        verify_supplementary_paintings(root / "supplementary", args.worker, args.reader, args.font, args.samples)
        verify_links(root / "links", args.worker, args.samples)
    print("Fixed and mixed EPUB layout, supplemental navigation, RTL links, view geometry and resume passed")
