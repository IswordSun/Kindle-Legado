"""Check local and linked EPUB numerals through the worker and reader."""

import argparse
from base64 import b64decode
from binascii import crc32
import json
from pathlib import Path
import re
import subprocess
from struct import pack
from tempfile import TemporaryDirectory
from zipfile import ZIP_STORED, ZipFile
from zlib import compress

from source_replay import request


def xhtml(body):
    return ('<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">'
            f'<head><title>脚注回放</title></head><body>{body}</body></html>')


def make_replacement_book(path, *, extra_note=""):
    def chunk(name, data):
        return pack(">I", len(data)) + name + data + pack(">I", crc32(name + data))

    icon = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", pack(">IIBBBBB", 6, 6, 8, 0, 0, 0, 0)) +
            chunk(b"IDAT", compress(b"\0" * 42)) + chunk(b"IEND", b""))
    paragraphs = "".join(f'<p>原文第{i}段。港口晚风沿着石阶吹过，守夜人打开灯塔。海浪涌上木桥，'
                         '远处的帆船缓缓靠岸。夜晚安静，空气里还有白天落下的雨。</p>'
                         for i in range(1, 33))
    with ZipFile(path, "w") as epub:
        epub.writestr("mimetype", "application/epub+zip", ZIP_STORED)
        epub.writestr("META-INF/container.xml", '''
          <container xmlns="urn:oasis:names:tc:opendocument:xmlns:container" version="1.0">
          <rootfiles><rootfile full-path="book.opf" media-type="application/oebps-package+xml"/></rootfiles>
          </container>''')
        epub.writestr("book.opf", '''
          <package xmlns="http://www.idpf.org/2007/opf" xmlns:dc="http://purl.org/dc/elements/1.1/"
                   version="3.0" unique-identifier="id">
          <metadata><dc:title>灯塔札记</dc:title><dc:identifier id="id">urn:uuid:c25b0c25-fdd2-4948-8164-b4756aebeadc</dc:identifier>
          <dc:language>zh</dc:language><meta property="dcterms:modified">2026-01-01T00:00:00Z</meta></metadata>
          <manifest><item id="ch" href="chapter.xhtml" media-type="application/xhtml+xml"/>
          <item id="icon" href="note.png" media-type="image/png"/>
          <item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/></manifest>
          <spine><itemref idref="ch"/></spine></package>''')
        epub.writestr("nav.xhtml", xhtml('<nav epub:type="toc"><ol>'
                      '<li><a href="chapter.xhtml#start">第一章 海风</a></li>'
                      '<li><a href="chapter.xhtml#pier">码头见闻</a></li></ol></nav>'))
        epub.writestr("chapter.xhtml", xhtml(
            '<h1 id="start">第一章 海风</h1>'
            '<p><a id="r1" epub:type="noteref" href="#n1">[1]</a>　'
            '<a id="r2" epub:type="noteref" href="#n2"><img src="note.png" alt="注释"/></a>　'
            '<strong>港口</strong><em>晚风</em>。后续文字保留。这里也写着海风。</p>'
            '<p><img src="note.png" alt="正文插图"/></p>'
            f'<aside epub:type="footnote" id="n1"><p>数字脚注里的港口晚风。{extra_note}<a href="#r1">↩</a></p></aside>'
            '<aside epub:type="footnote" id="n2"><p>图片脚注里的港口晚风。<a href="#r2">↩</a></p></aside>'
            + paragraphs + '<h2 id="pier">码头见闻</h2><p>章内目录跳转落在这里。</p>'))
        epub.writestr("note.png", icon)


def make_book(path, *, include_unlisted=True):
    local = "同文件脚注。"
    linked = "这是引用到另一个 XHTML 文件的长脚注。" * 62
    legacy = "旧版电子书的反向链接脚注。"
    image_note = "图片注号关联的脚注正文。"
    duokan_note = "链接里含有完整的注释正文。"
    role_note = "明确标出的注号也能找到无角色的条目。"
    paired_note = "互相链接的注号和旧式命名锚点。"
    nested_image_note = "图片在内联标签中仍然可以识别。"
    body = xhtml(
        '<p>正文第一处<a id="r1" epub:type="noteref" href="#n1">[1]</a>，'
        '第二处<sup><a id="r2" role="doc-noteref" href="../notes/notes.xhtml#%6e2">2</a></sup>。'
        '<a href="https://example.org/notes.xhtml#n2" epub:type="noteref">[3]</a>'
        + ('<a href="../notes/unknown.xhtml#n2" epub:type="noteref">[4]</a>' if include_unlisted else '')
        + '<a id="r5" href="#n5"><sup>(5)</sup></a>'
        '<a id="r6" href="#n6"><sup>(6)</sup></a>'
        '<a id="r7" href="#n7"><sup>(7)</sup></a>'
        '<sup><a epub:type="noteref" href="#n8"> <img src="note.png" alt="注号"/></a></sup>'
        '<a href="#n8"><img src="note.png" alt="普通图片链接"/></a>'
        '<a class="duokan-footnote" id="r9" href="#n9"><img src="note.png" alt="注释"/></a>'
        '<a epub:type="noteref" id="r10" href="#n10">10</a>'
        '<a epub:type="noteref" href="#n11">11</a>'
        '<sup><a id="r12" href="#n12">[12]</a></sup>'
        '<a class="noteref" href="#n13"><span><img src="note.png" alt="注释"/></span></a>'
        '<a href="#plain">[14]</a>'
        + '</p>'
        f'<aside id="n1" epub:type="footnote"><p>{local}<a href="#r1">↩</a></p></aside>'
        f'<p class="fncontent"><a id="n5" href="#r5">(5)</a>　{legacy}</p>'
        '<p id="n6">普通链接<a href="#r6">返回</a></p>'
        '<p class="fncontent"><a id="n7" href="#r6">(7)</a>错误的返回目标</p>'
        f'<aside id="n8" epub:type="footnote"><p>{image_note}</p></aside>'
        '<ol class="duokan-footnote-content"><li class="duokan-footnote-item" id="n9">'
        f'<p><a class="duokan-footnote-link" href="#r9"><em>{duokan_note}</em></a>\u200b\u200b</p>'
        '</li></ol>'
        '<aside id="n10" epub:type="footnote"><p><a href="#r10">↩</a>\u200b\ufeff</p></aside>'
        f'<p id="n11">{role_note}</p>'
        f'<p><a name="n12" href="#r12">[12]</a> {paired_note}</p>'
        f'<aside id="n13" role="doc-endnote"><p>{nested_image_note}</p></aside>'
        '<p id="plain">普通章节跳转。</p>'
        '<p>注释后的段落仍可定位。</p>'
    )
    with ZipFile(path, "w") as epub:
        epub.writestr("mimetype", "application/epub+zip", ZIP_STORED)
        epub.writestr("META-INF/container.xml", '''
          <container xmlns="urn:oasis:names:tc:opendocument:xmlns:container" version="1.0">
          <rootfiles><rootfile full-path="book.opf" media-type="application/oebps-package+xml"/></rootfiles>
          </container>''')
        epub.writestr("book.opf", '''
          <package xmlns="http://www.idpf.org/2007/opf" xmlns:dc="http://purl.org/dc/elements/1.1/"
                   version="3.0" unique-identifier="id">
          <metadata><dc:title>脚注回放</dc:title><dc:identifier id="id">urn:uuid:60850ac3-5a92-4f8b-897e-d7a8620b9d04</dc:identifier>
          <dc:language>zh</dc:language><meta property="dcterms:modified">2026-01-01T00:00:00Z</meta></metadata>
          <manifest><item id="ch" href="text/chapter.xhtml" media-type="application/xhtml+xml"/>
          <item id="notes" href="notes/notes.xhtml" media-type="application/xhtml+xml"/>
          <item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/></manifest>
          <spine><itemref idref="ch"/><itemref idref="notes" linear="no"/></spine></package>''')
        epub.writestr("nav.xhtml", xhtml('<nav epub:type="toc"><ol><li><a href="text/chapter.xhtml">正文</a></li></ol></nav>'))
        epub.writestr("text/chapter.xhtml", body)
        epub.writestr("notes/notes.xhtml", xhtml(f'<aside id="n2" role="doc-footnote"><p>{linked}'
                                                 '<a href="../text/chapter.xhtml#r2">↩</a></p></aside>'))
        if include_unlisted:
            epub.writestr("notes/unknown.xhtml", xhtml('<aside id="n2" epub:type="footnote">未在 OPF 中声明</aside>'))
    return body, local, linked, legacy, image_note, duokan_note, role_note, paired_note, nested_image_note


def verify(reader, worker, font, root):
    inbox = root / "inbox/books"
    inbox.mkdir(parents=True)
    sample = inbox / "脚注回放.epub"
    body, local, linked, legacy, image_note, duokan_note, role_note, paired_note, nested_image_note = make_book(sample)
    command = [str(worker.resolve()), str(root / "state")]

    def call(op, **kwargs):
        result = request(command, op, **kwargs)
        assert result["ok"], result
        return result["result"]

    assert call("import_local_books", inbox=str(inbox.parent))["added"] == 1
    [book] = call("shelf")
    result = call("content", source=book["source"], url=f'{book["bookUrl"]}/0')
    assert b64decode(result["bodyBase64"]).decode() == body
    (local_note, legacy_note, image_reference, duokan_reference,
     role_reference, paired_reference, nested_reference, linked_note) = result["epubNotes"]
    assert local_note == {"target": "#n1", "label": "[1]", "text": f"[1] {local}", "localId": "n1"}
    assert linked_note == {"target": "../notes/notes.xhtml#%6e2", "label": "2", "text": f"2 {linked}"}
    assert legacy_note == {"target": "#n5", "label": "(5)", "text": f"(5) {legacy}", "localId": "n5"}
    assert image_reference == {"target": "#n8", "label": "注", "text": image_note, "localId": "n8"}
    assert duokan_reference == {"target": "#n9", "label": "注", "text": duokan_note, "localId": "n9"}
    assert role_reference == {"target": "#n11", "label": "11", "text": f"11 {role_note}",
                              "localId": "n11", "localParagraph": True}
    assert paired_reference == {"target": "#n12", "label": "[12]", "text": f"[12] {paired_note}",
                                "localId": "n12", "localParagraph": True}
    assert nested_reference == {"target": "#n13", "label": "注", "text": nested_image_note, "localId": "n13"}
    manifest = root / "book.json"
    manifest.write_text(json.dumps({"source": book["source"], "tocUrl": book["tocUrl"]}))
    rendered = subprocess.run([str(reader.resolve()), "--book", str(font.resolve()), str(manifest), *command,
                              str(root / "position.json"), str(root / "page.pgm")],
                              check=True, capture_output=True, text=True, timeout=35)
    info = re.search(r"chapter footnotes=8 page_lines=(\d+)", rendered.stdout)
    assert info and int(info[1]) == 0, rendered.stdout


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("reader", "worker", "font"):
        parser.add_argument(arg, type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-epub-notes-") as root:
        verify(args.reader, args.worker, args.font, Path(root))
    print("EPUB same-file and linked note references keep the body flow; unlisted targets and backlinks are excluded")
