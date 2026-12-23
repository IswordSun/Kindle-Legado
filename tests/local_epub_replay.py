"""Check that local EPUB imports use the same typography across publisher styles."""

import argparse
from base64 import b64decode
from hashlib import file_digest, sha256
import json
from io import BytesIO
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
from urllib.parse import quote
from zipfile import ZIP_STORED, ZipFile

from source_replay import request


LONG_PICTURE_ANCHOR = "图版" * 64 + "-group"
LONG_PROSE_ANCHOR = "section-" + "continuation-" * 90 + "prose"


def make_epub(path, *, publisher_size, inline_size, emphasize=True, sparse_nav=False, extra="",
              repeated_images=0, grouped_nav=False, fixed=False, publisher_extra="", split_title="",
              mimetype="application/epub+zip", illustrated_nav=False):
    phrase = "<em>窗外下着雨。</em>" if emphasize else "窗外下着雨。"
    image_manifest = ""
    if repeated_images:
        image_manifest = '<item id="mark" href="mark.gif" media-type="image/gif"/>'
        extra += '<p>夜雨<img class="font_patch" src="mark.gif" alt="側批"/>灯还亮着。</p>' * repeated_images
    chapter = f'''<html xmlns="http://www.w3.org/1999/xhtml"><head>
    <link rel="stylesheet" href="publisher.css"/>
    <style>h1 {{ font-size: {publisher_size}em; text-align: right; }}</style>
    </head><body>
    <h1>第一章</h1><p style="font-size: {inline_size}em; text-indent: 8em;">{phrase}</p>
    <blockquote><p>灯还亮着。</p></blockquote>{extra}
    </body></html>'''
    target, caption = "chapter.xhtml", "第一章"
    if sparse_nav:
        chapter = chapter.replace("<h1>第一章</h1>", '<p id="chapter100">上回结尾。\n第一○○回：归来</p>')
        chapter = chapter.replace("</body>", '<p id="chapter101">第一○一回：启程</p><h2 id="license">许可</h2></body>')
        target, caption = "chapter.xhtml#license", "许可"
    navigation = f'<ol><li><a href="{target}">{caption}</a></li></ol>'
    if illustrated_nav:
        chapter = chapter.replace("</body>", f'''
        <p><svg xmlns="http://www.w3.org/2000/svg" id="plate"><g id="{LONG_PICTURE_ANCHOR}">
        <image href="mark.gif" width="100" height="136"/></g></svg></p>
        <p id="{LONG_PROSE_ANCHOR}">插图之后的正文。</p></body>''')
        navigation = f'''<ol><li><a href="chapter.xhtml">第一章</a></li>
        <li><a href="chapter.xhtml#plate"><img src="mark.gif" alt="插图章节"/></a></li>
        <li><a href="chapter.xhtml#{quote(LONG_PICTURE_ANCHOR)}" aria-label="组内插图"><img src="mark.gif" alt=""/></a></li>
        <li><a href="chapter.xhtml#{LONG_PROSE_ANCHOR}">回到正文</a></li></ol>'''
    if grouped_nav:
        chapter = chapter.replace("</body>", '<h2 id="next">第二节</h2></body>')
        navigation = '''<ol><li><span>上卷</span><ol>
          <li><span>第一册</span><ol><li><a href="chapter.xhtml">第一章</a></li></ol></li>
          <li><a href="chapter.xhtml#next">第二节</a></li>
          </ol></li></ol>'''
    rendition = '<meta property="rendition:layout">pre-paginated</meta>' if fixed else ""
    opening_item, opening_spine = "", ""
    if split_title:
        chapter = chapter.replace("<h1>第一章</h1>", '<h3 id="section">夜读</h3>')
        opening_item = '<item id="opening" href="opening.xhtml" media-type="application/xhtml+xml"/>'
        opening_spine = '<itemref idref="opening"/>'
        navigation = (f'<ol><li><a href="opening.xhtml#title">第一章 {split_title}</a></li>'
                      '<li><a href="chapter.xhtml#section">夜读</a></li></ol>')
    if fixed:
        chapter = chapter.replace("<head>", '<head><meta name="viewport" content="width=600,height=800"/>')
    with ZipFile(path, "w") as archive:
        archive.writestr("mimetype", mimetype, compress_type=ZIP_STORED)
        archive.writestr("META-INF/container.xml", '''<container
          xmlns="urn:oasis:names:tc:opendocument:xmlns:container" version="1.0">
          <rootfiles><rootfile full-path="book.opf" media-type="application/oebps-package+xml"/></rootfiles>
          </container>''')
        archive.writestr("book.opf", f'''<package xmlns="http://www.idpf.org/2007/opf"
          xmlns:dc="http://purl.org/dc/elements/1.1/" version="3.0" unique-identifier="id">
          <metadata><dc:identifier id="id">test-book</dc:identifier><dc:title>夜雨</dc:title>
          <dc:language>zh</dc:language>{rendition}</metadata><manifest>
          <item id="chapter" href="chapter.xhtml" media-type="application/xhtml+xml"/>
          <item id="css" href="publisher.css" media-type="text/css"/>
          <item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>
          {opening_item}{image_manifest}</manifest><spine>{opening_spine}<itemref idref="chapter"/></spine></package>''')
        archive.writestr("nav.xhtml", f'''<html xmlns="http://www.w3.org/1999/xhtml"
          xmlns:epub="http://www.idpf.org/2007/ops"><body><nav epub:type="toc">
          {navigation}</nav></body></html>''')
        archive.writestr("publisher.css", f"p {{ font-size: {publisher_size}em; color: white; }}\n{publisher_extra}")
        archive.writestr("chapter.xhtml", chapter)
        if split_title:
            archive.writestr("opening.xhtml", '<html xmlns="http://www.w3.org/1999/xhtml"><body>'
                             f'<h2>第一章</h2><h2 id="title">{split_title}</h2></body></html>')
        if repeated_images:
            archive.writestr("mark.gif", b64decode("R0lGODdhBAAEAIEAAAAAAP///wAAAAAAACwAAAAABAAEAAAICwABCBQYYKDBgQEBADs="))


def make_large_epub(path):
    make_epub(path, publisher_size=1, inline_size=1)
    block = b"\0" * (1024 * 1024)
    with ZipFile(path, "a", compression=ZIP_STORED) as archive:
        with archive.open("unused.bin", "w") as member:
            for _ in range(33):
                member.write(block)


def make_linked_epub(path, additional_links=0):
    template = BytesIO()
    make_epub(template, publisher_size=1, inline_size=1, repeated_images=1)
    xhtml = 'http://www.w3.org/1999/xhtml'
    ops = 'http://www.idpf.org/2007/ops'

    def document(body):
        return f'<html xmlns="{xhtml}" xmlns:epub="{ops}"><head><title>夜雨</title></head><body>{body}</body></html>'

    appended = "".join(f'<p id="extra{i}"><a href="#extra{i}">目录条目 {i}</a></p>' for i in range(additional_links))
    with ZipFile(template) as original, ZipFile(path, "w") as archive:
        for member in original.infolist():
            payload = original.read(member)
            if member.filename == "chapter.xhtml":
                payload = document('''
                    <p><a id="start" href="#%E6%9C%AB%E5%B0%BE">前往本章末尾</a></p>
                    <p><a href="supplement.xhtml#%E9%99%84%E5%BD%95">打开文字附录</a></p>
                    <p><a href="second.xhtml#target">跳到第二章</a></p>
                    <p>脚注示例<a epub:type="noteref" href="#note">[1]</a>。外链<a href="https://example.invalid/">示例</a></p>
                    <p><a href="plate.svg"><img src="mark.gif" alt="查看图版" style="width:80px;height:80px"/></a></p>
                    <p><a href="#absent">失效的锚点</a><a href="../../unlisted.xhtml">缺失的文件</a></p>'''
                    + '<p>河面上的灯离岸越来越远，船夫听见风从树林那边吹来。</p>' * 45
                    + '<p id="末尾">本章末尾的正文。<a href="#start">返回章首</a></p>'
                    + '<aside epub:type="footnote" id="note"><p>原版数字脚注。</p></aside>' + appended)
            elif member.filename == "book.opf":
                payload = payload.replace(b"</manifest>", b'''
                    <item id="second" href="second.xhtml" media-type="application/xhtml+xml"/>
                    <item id="supplement" href="supplement.xhtml" media-type="application/xhtml+xml"/>
                    <item id="plate" href="plate.svg" media-type="image/svg+xml"/></manifest>''')
                payload = payload.replace(b"</spine>", b'''
                    <itemref idref="supplement" linear="no"/>
                    <itemref idref="plate" linear="no" properties="rendition:layout-pre-paginated"/>
                    <itemref idref="second"/></spine>''')
            elif member.filename == "nav.xhtml":
                payload = payload.replace(b"</ol>", '<li><a href="second.xhtml">第二章</a></li></ol>'.encode())
            archive.writestr(member, payload)
        archive.writestr("supplement.xhtml", document('<p id="附录">附录正文。<a href="second.xhtml#target">接着阅读</a></p>'))
        archive.writestr("second.xhtml", document('<p id="target">第二章的正文。</p>'))
        archive.writestr("plate.svg", '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 600 800">'
                         '<circle cx="300" cy="400" r="250" fill="#252525"/></svg>')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reader", type=Path)
    parser.add_argument("worker", type=Path)
    parser.add_argument("font", type=Path)
    parser.add_argument("--alternate-font", type=Path, required=True,
                        help="another Chinese font to check publisher font selection")
    args = parser.parse_args()
    stylesheet = Path(__file__).resolve().parents[1] / "engine/imported-epub.css"
    with TemporaryDirectory(prefix="kindle-legado-epub-css-") as temporary:
        root = Path(temporary)
        inbox = root / "inbox/books"
        inbox.mkdir(parents=True)
        state = root / "source-state"
        worker = [str(args.worker.resolve()), str(state)]

        def require(op, **fields):
            result = request(worker, op, **fields)
            assert result["ok"], result
            return result["result"]

        make_epub(inbox / "a.epub", publisher_size=1, inline_size=1, mimetype="application/epub+zip\r\n")
        make_epub(inbox / "b.epub", publisher_size=4, inline_size=3)
        make_epub(inbox / "c.epub", publisher_size=4, inline_size=3, emphasize=False)
        originals = {name: (inbox / f"{name}.epub").read_bytes() for name in "abc"}
        assert require("import_local_books", inbox=str(inbox.parent)) == {
            "added": 3, "unchanged": 0, "failed": 0
        }
        for file in inbox.iterdir():
            file.unlink()

        def render(name, url, *, offset=0, expected_images=None, environment=None, resume_chapter=None):
            manifest = root / f"{name}.json"
            manifest.write_text(json.dumps({"source": "local-book", "tocUrl": url}))
            to_render = root / f"{name}.pgm"
            position = root / f"{name}.position.json"
            if resume_chapter is not None:
                position.write_text(json.dumps({"version": 1, "source": "local-book", "toc": url,
                                                "chapter": resume_chapter, "document": "", "offset": 0, "px": 42}))
            run = subprocess.run(
                [str(args.reader.resolve()), "--book", str(args.font.resolve()), str(manifest), *worker,
                 str(position), str(to_render)],
                check=True, capture_output=True, text=True, timeout=35, env=environment,
            )
            page = "chapter=1 page=" if offset else "chapter=1 page=1 "
            assert page in run.stdout and f" offset={offset} " in run.stdout, run.stdout
            if expected_images is not None:
                assert f" images={expected_images}\n" in run.stdout, run.stdout
            return to_render.read_bytes()

        rendered = {}
        for name, original in originals.items():
            book_hash = sha256(original).hexdigest()
            book_dir = state / "books" / book_hash
            assert (book_dir / "book.epub").read_bytes() == original
            index_file = book_dir / "epub.json"
            index = json.loads(index_file.read_text())
            assert index["stylesheet"] == stylesheet.read_text()
            url = f"local://{book_hash}"
            [entry] = require("toc", source="local-book", url=url)["navigation"]
            assert entry["chapterNumber"] == 1
            rendered[name] = render(name, url)
            if name == "a":
                index.pop("stylesheet")
                index["stylesheets"] = ["publisher.css"]
                index_file.write_text(json.dumps(index))
                assert render("legacy", url) == rendered[name]
        assert rendered["a"] == rendered["b"], "publisher CSS changed the unified typography"
        assert rendered["b"] != rendered["c"], "semantic emphasis disappeared"

        faces = {
            "plain": "", "regular": ".style { font-weight: 400; }",
            "bold": ".style { font-weight: 700; }", "italic": ".style { font-style: oblique; }",
            "alternate": ".style { font-family: monospace; }",
            "pingfang": 'p { font-family: "PingFang SC", sans-serif; }',
            "serif": "div, p { font-family: serif; }",
            "publisher_song": 'p { font-family: "zw","DK-SONGTI","宋体","华文中宋"; }',
            "container": 'body, div, p { font-family: 思源宋体 !important; }',
            "whole_plain": "",
            "whole_serif": ".style { font-family: 思源宋体; }",
            "local_serif": ".style { font-family: 思源宋体; }",
            "whole_note_plain": "",
            "whole_note_serif": ".style { font-family: 思源宋体; }",
            "inline": "",
        }
        for name, css in faces.items():
            inline = ' style="font-style: italic; margin-left: 6em"' if name == "inline" else ""
            note = "_note_" in name
            marker = ('<sup><a class="duokan-footnote" href="#n">'
                      '<img src="mark.gif" alt="注"/></a></sup>') if note else ""
            span = f'<span class="style"{inline}>abc EFG{marker} 汉字</span>'
            paragraph = span if name.startswith("whole_") else f"字形 {span} 后文"
            footnote = '<aside id="n" role="doc-footnote"><p>脚注内容。</p></aside>' if note else ""
            make_epub(inbox / f"{name}.epub", publisher_size=1, inline_size=1, emphasize=False,
                      extra=f"<div><p>{paragraph}</p>{footnote}</div>", publisher_extra=css,
                      repeated_images=int(note))
        # Plain and inline may have identical linked CSS; the inline markup still supplies its own emphasis.
        face_hashes = {name: sha256((inbox / f"{name}.epub").read_bytes()).hexdigest() for name in faces}
        assert require("import_local_books", inbox=str(inbox.parent))["added"] == len(faces)
        face_files = root / "font-fallbacks"
        face_files.mkdir()
        # Make the publisher's old sans-serif/serif substitutions resolvable in the host test.
        # The fallback directory is active only with a regular base-font file.
        shutil.copyfile(args.font, face_files / "NotoSansCJKsc-Regular.otf")
        for filename in ["SourceHanSansSC-Regular.otf", "SourceHanSerifSC-Regular.otf"]:
            (face_files / filename).symlink_to(args.alternate_font.resolve(strict=True))
        environment = {**os.environ, "KL_CORE_FONT_FALLBACK_DIR": str(face_files)}
        face_pages = {name: render(name, f"local://{key}", environment=environment)
                      for name, key in face_hashes.items()}
        for name in ("bold", "italic", "alternate", "inline"):
            assert face_pages[name] != face_pages["plain"], f"{name} publisher typography was dropped"
        assert face_pages["regular"] == face_pages["plain"], "CSS weight 400 rendered as bold"
        for generic in ("pingfang", "serif", "publisher_song", "container"):
            assert face_pages[generic] == face_pages["plain"], f"{generic} overrode the body font"
        assert face_pages["whole_serif"] == face_pages["whole_plain"], "wrapper font overrode the body font"
        assert face_pages["local_serif"] != face_pages["plain"], "intentional inline font was dropped"
        assert face_pages["whole_note_serif"] == face_pages["whole_note_plain"], "image note interrupted the body font"
        assert face_pages["inline"] == face_pages["italic"], "inline publisher margin overrode the reader layout"
        for file in inbox.iterdir():
            file.unlink()

        opening = inbox / "opening.epub"
        make_epub(opening, publisher_size=1, inline_size=1, split_title="归来",
                  extra=f'<p>{"纸上的灯光随着风轻轻摇晃。" * 100}</p>')
        book_hash = sha256(opening.read_bytes()).hexdigest()
        url = f"local://{book_hash}"
        assert require("import_local_books", inbox=str(inbox.parent))["added"] == 1
        index = state / "books" / book_hash / "epub.json"
        legacy = json.loads(index.read_text())
        legacy.pop("reflow_openings")
        legacy["navigation_version"] = 2
        index.write_text(json.dumps(legacy))
        catalog = require("toc", source="local-book", url=url)
        with ZipFile(opening) as archive:
            body = archive.read("chapter.xhtml")
        assert catalog["chapters"] == [{"name": "夜读", "url": f"{url}/1", "openingUrl": f"{url}/0",
                                        "readingBytes": len(body)}]
        assert [(entry["chapter"], entry["fragment"]) for entry in catalog["navigation"]] == [(0, ""), (0, "section")]
        content = require("content", source="local-book", url=f"{url}/1", accept_body_base64=True)
        assert content["chapterOpening"] == {"number": "第一章", "title": "归来"}
        assert b64decode(content["bodyBase64"]) == body
        page = render("opening", url, resume_chapter=f"{url}/0")
        assert render("prose-resume", url, resume_chapter=f"{url}/1") == page
        pixels = page.split(b"\n", 3)[3]
        assert min(pixels[1072 * 500:1072 * 1000]) < 100, "chapter opening displaced all prose on page one"
        opening.unlink()

        phrase = "且說孔明引軍自東<em>向{wrap}</em>西，途中聞道{wrap}：「諸軍聽令。」"
        samples = {
            "folded": ("\r\n\t", "\n", "分 隔", "\n"),
            "unfolded": ("", " ", "分 隔", "\n"),
            "missing_english_space": ("", "", "分 隔", "\n"),
            "missing_chinese_space": ("", " ", "分隔", "\n"),
            "missing_breaks": ("", " ", "分 隔", " "),
        }
        pages = {}
        for name, (wrap, latin_gap, intentional, literal) in samples.items():
            file = inbox / f"{name}.epub"
            prose = phrase.format(wrap=wrap)
            extra = (f"<h2>測試{wrap}章題</h2><p>English{latin_gap}text，{intentional}&nbsp;留白。</p>"
                     f"<pre>保留{literal}原行</pre><p>甲<br/>乙</p>"
                     f"<p>{prose * 12}</p><p>此處是唯一的斷點位置。</p><p>{prose * 12}</p>")
            make_epub(file, publisher_size=1, inline_size=1, extra=extra)
            url = f"local://{sha256(file.read_bytes()).hexdigest()}"
            assert require("import_local_books", inbox=str(inbox.parent))["added"] == 1
            file.unlink()
            pages[name] = render(name, url)
            if name == "folded":
                position = root / f"{name}.position.json"
                bookmark = json.loads(position.read_text())
                folded_prose = prose.replace(wrap, " ").replace("<em>", "").replace("</em>", "")
                prefix = ("第一章\n窗外下着雨。\n灯还亮着。\n測試 章題\nEnglish text，分 隔\u00a0留白。\n"
                          f"保留\n原行\n甲\n乙\n{folded_prose * 12}\n\n")
                bookmark.update(offset=len(prefix.encode()))
                position.write_text(json.dumps(bookmark))
                later = render(name, url, offset=bookmark["offset"])
                restored = json.loads(position.read_text())
                assert restored["document"] == bookmark["document"], restored
                assert restored["offset"] == bookmark["offset"], restored
                assert restored["context"].startswith("此處是唯一的斷點位置。"), restored
                assert later != pages[name], "the saved position did not open a later page"
        assert pages["folded"] == pages["unfolded"], "an XHTML wrap changed the visible page"
        assert pages["unfolded"] != pages["missing_english_space"], "the English space disappeared"
        assert pages["unfolded"] != pages["missing_chinese_space"], "the intentional Chinese space disappeared"
        assert pages["unfolded"] != pages["missing_breaks"], "a preformatted line break disappeared"

        long_member = inbox / "long-member.epub"
        paragraph = "Reading follows the original text. " * 27
        make_epub(long_member, publisher_size=1, inline_size=1, extra=f"<p>{paragraph}</p>" * 1000)
        identity = sha256(long_member.read_bytes()).hexdigest()
        assert require("import_local_books", inbox=str(inbox.parent))["added"] == 1
        long_member.unlink()
        url = f"local://{identity}"
        first_page = render("long-member", url)
        position = root / "long-member.position.json"
        bookmark = json.loads(position.read_text())
        bookmark["offset"] = 900000
        position.write_text(json.dumps(bookmark))
        assert render("long-member", url, offset=bookmark["offset"]) != first_page
        assert json.loads(position.read_text())["document"] == bookmark["document"]

        illustrated = inbox / "marks.epub"
        make_epub(illustrated, publisher_size=1, inline_size=1, repeated_images=300)
        identity = sha256(illustrated.read_bytes()).hexdigest()
        assert require("import_local_books", inbox=str(inbox.parent))["added"] == 1
        render("marks", f"local://{identity}", expected_images=300)
        illustrated.unlink()

        picture_toc = inbox / "picture-toc.epub"
        make_epub(picture_toc, publisher_size=1, inline_size=1, illustrated_nav=True, repeated_images=1)
        identity = sha256(picture_toc.read_bytes()).hexdigest()
        assert require("import_local_books", inbox=str(inbox.parent))["added"] == 1
        url = f"local://{identity}"
        recovered = require("toc", source="local-book", url=url)
        assert [(entry["name"], entry["fragment"]) for entry in recovered["navigation"]] == [
            ("第一章", ""), ("插图章节", "plate"), ("组内插图", LONG_PICTURE_ANCHOR),
            ("回到正文", LONG_PROSE_ANCHOR),
        ], recovered
        index_file = state / "books" / identity / "epub.json"
        old = json.loads(index_file.read_text())
        old["navigation_version"] = 4
        old["navigation"] = [entry for entry in old["navigation"] if len(entry["fragment"].encode()) < 96]
        index_file.write_text(json.dumps(old))
        assert require("toc", source="local-book", url=url) == recovered
        assert json.loads(index_file.read_text())["navigation_version"] > 4

        ncx_book = inbox / "picture-ncx.epub"
        with ZipFile(picture_toc) as original, ZipFile(ncx_book, "w") as epub2:
            for member in original.infolist():
                if member.filename == "nav.xhtml":
                    continue
                data = original.read(member)
                if member.filename == "book.opf":
                    data = data.replace(b'version="3.0"', b'version="2.0"')
                    data = data.replace(b'href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"',
                                        b'href="toc.ncx" media-type="application/x-dtbncx+xml"')
                    data = data.replace(b"<spine>", b'<spine toc="nav">')
                epub2.writestr(member, data)
            epub2.writestr("toc.ncx", f'''<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1">
                <navMap>
                  <navPoint id="image" playOrder="1"><navLabel><text>组内插图</text></navLabel>
                  <content src="chapter.xhtml#{quote(LONG_PICTURE_ANCHOR)}"/></navPoint>
                  <navPoint id="prose" playOrder="2"><navLabel><text>回到正文</text></navLabel>
                  <content src="chapter.xhtml#{LONG_PROSE_ANCHOR}"/></navPoint>
                </navMap></ncx>''')
        url = f"local://{sha256(ncx_book.read_bytes()).hexdigest()}"
        picture_toc.unlink()
        assert require("import_local_books", inbox=str(inbox.parent))["added"] == 1
        toc = require("toc", source="local-book", url=url)
        assert [entry["fragment"] for entry in toc["navigation"]] == [LONG_PICTURE_ANCHOR, LONG_PROSE_ANCHOR]
        ncx_book.unlink()

        linked = inbox / "linked.epub"
        make_linked_epub(linked)
        identity = sha256(linked.read_bytes()).hexdigest()
        assert require("import_local_books", inbox=str(inbox.parent))["added"] == 1
        url = f"local://{identity}"
        catalog = require("toc", source="local-book", url=url)
        assert catalog["linearChapterCount"] == 2 and len(catalog["chapters"]) == 4
        assert [entry["chapter"] for entry in catalog["navigation"]] == [0, 1]
        assert [entry["linearBefore"] for entry in catalog["chapters"][2:]] == [1, 1]
        assert catalog["chapters"][3]["fixedPage"]
        content = require("content", source="local-book", url=f"{url}/0")
        assert {entry["href"]: (entry["spine"], entry["fragment"]) for entry in content["epubLinks"]} == {
            "#%E6%9C%AB%E5%B0%BE": (0, "末尾"), "supplement.xhtml#%E9%99%84%E5%BD%95": (2, "附录"),
            "second.xhtml#target": (1, "target"), "plate.svg": (3, ""), "#absent": (0, "absent"),
            "#start": (0, "start"),
        }
        assert len(content["epubNotes"]) == 1 and content["epubNotes"][0]["target"] == "#note"
        appendix = require("content", source="local-book", url=f"{url}/2")
        assert appendix["epubLinks"] == [{"href": "second.xhtml#target", "spine": 1, "fragment": "target"}]
        render("body-links", url, expected_images=1)
        linked.unlink()

        many_links = inbox / "long-inline-directory.epub"
        make_linked_epub(many_links, additional_links=600)
        identity = sha256(many_links.read_bytes()).hexdigest()
        assert require("import_local_books", inbox=str(inbox.parent))["added"] == 1
        url = f"local://{identity}"
        result = require("content", source="local-book", url=f"{url}/0")
        assert len(result["epubLinks"]) == 606
        assert result["epubLinks"][-1] == {"href": "#extra599", "spine": 0, "fragment": "extra599"}
        render("long-inline-directory", url, expected_images=1)
        many_links.unlink()

        sparse = inbox / "sparse.epub"
        make_epub(sparse, publisher_size=1, inline_size=1, sparse_nav=True)
        original = sparse.read_bytes()
        hash_value = sha256(original).hexdigest()
        assert require("import_local_books", inbox=str(inbox.parent))["added"] == 1
        directory = state / "books" / hash_value
        index_file = directory / "epub.json"
        url = f"local://{hash_value}"
        recovered = require("toc", source="local-book", url=url)
        assert {item["fragment"]: (item["name"], item["chapterNumber"]) for item in recovered["navigation"]} == {
            "chapter100": ("第一○○回：归来", 1), "chapter101": ("第一○一回：启程", 2), "license": ("许可", 0),
        }
        index = json.loads(index_file.read_text())
        index.pop("navigation_version")
        index["navigation_checked"] = True
        for point in index["navigation"]:
            point.pop("numbered_heading")
        index_file.write_text(json.dumps(index))
        assert require("toc", source="local-book", url=url) == recovered
        assert json.loads(index_file.read_text())["navigation_version"] > 0
        assert (directory / "book.epub").read_bytes() == original
        sparse.unlink()

        for fixed in (False, True):
            grouped = inbox / "grouped.epub"
            make_epub(grouped, publisher_size=1, inline_size=1, grouped_nav=True, fixed=fixed)
            original = grouped.read_bytes()
            identity = sha256(original).hexdigest()
            url = f"local://{identity}"
            directory = state / "books" / identity
            index_file = directory / ("epub-fixed.json" if fixed else "epub.json")
            assert require("import_local_books", inbox=str(inbox.parent))["added"] == 1
            grouped.unlink()

            toc = require("toc", source="local-book", url=url)
            assert [(item["name"], item["chapter"], item["fragment"], item["depth"], item["chapterNumber"])
                    for item in toc["navigation"]] == [
                ("上卷", None, "", 0, 0), ("第一册", None, "", 1, 0),
                ("第一章", 0, "", 2, 1), ("第二节", 0, "next", 1, 2),
            ]
            old = json.loads(index_file.read_text())
            old["navigation_version"] = 1
            for item in old["navigation"]:
                item.pop("headings", None)
            index_file.write_text(json.dumps(old))
            assert require("toc", source="local-book", url=url) == toc
            updated = json.loads(index_file.read_text())
            assert updated["navigation_version"] > 1 and len(updated["navigation"]) == 2
            assert (directory / "book.epub").read_bytes() == original

        large = inbox / "large.epub"
        make_large_epub(large)
        with large.open("rb") as archive:
            identity = file_digest(archive, "sha256").hexdigest()
        assert large.stat().st_size > 32 * 1024 * 1024
        assert require("import_local_books", inbox=str(inbox.parent))["added"] == 1
        assert require("import_local_books", inbox=str(inbox.parent))["unchanged"] == 1
        large.unlink()
        with (state / "books" / identity / "book.epub").open("rb") as archive:
            assert file_digest(archive, "sha256").hexdigest() == identity
        assert render("large", f"local://{identity}") == rendered["a"]
    print("Unified EPUB CSS, long sections, EPUB 2/3 directory anchors, body links and large archive import passed")


if __name__ == "__main__":
    main()
