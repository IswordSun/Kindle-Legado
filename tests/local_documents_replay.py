"""Exercise local HTML, DOCX and RTF conversion through the worker and Kindle renderer."""

import argparse
from base64 import b64decode
from hashlib import sha256
from io import BytesIO
import json
from pathlib import Path
from shutil import copyfile
import subprocess
from tempfile import TemporaryDirectory
from zipfile import ZIP_DEFLATED, ZipFile

from local_fb2_replay import PNG
from source_replay import request


def html():
    return f"""<!doctype html><html lang="zh-Hans"><head><meta charset="gb18030">
<title>雨中的灯</title><meta name="author" content="陆清"></head>
<body><section><h1>第一章 归家</h1>
<p>窗外<strong>落雨</strong><sup><a id="ref-1" class="fnanchor" href="#fn1">[1]</a></sup>。</p>
<figure><img id="cover" src="data:image/png;base64,{PNG}" alt="雨夜"><figcaption>雨夜</figcaption></figure>
<img src="https://example.invalid/remote.png" alt="远程插图">
<table><tr><td>东门</td><td>西门</td></tr></table>
<script>正文不得出现此段</script><p hidden>正文不得出现此段</p>
<p>此前的文字仍在第一章。
第二章 来信
她在灯下读信。</p></section>
<aside role="doc-footnote" id="fn1"><p>注释与题记。<a role="doc-backlink" href="#ref-1">返回</a></p></aside>
</body></html>""".encode("gb18030")


REL_NS = "http://schemas.openxmlformats.org/package/2006/relationships"
TYPES = "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
WORD = "http://schemas.openxmlformats.org/wordprocessingml/2006/main"


def docx():
    data = BytesIO()
    with ZipFile(data, "w", ZIP_DEFLATED) as archive:
        archive.writestr("_rels/.rels", f"""<Relationships xmlns="{REL_NS}">
          <Relationship Id="main" Type="{TYPES}/officeDocument" Target="/stories/book.xml"/>
          <Relationship Id="core" Type="{REL_NS}/metadata/core-properties" Target="docProps/core.xml"/>
          </Relationships>""")
        archive.writestr("docProps/core.xml", """<cp:coreProperties
          xmlns:cp="http://schemas.openxmlformats.org/package/2006/metadata/core-properties"
          xmlns:dc="http://purl.org/dc/elements/1.1/">
          <dc:title>灯下的信</dc:title><dc:creator>陆清</dc:creator><dc:language>zh-Hans</dc:language>
          </cp:coreProperties>""")
        archive.writestr("stories/_rels/book.xml.rels", f"""<Relationships xmlns="{REL_NS}">
          <Relationship Id="styles" Type="{TYPES}/styles" Target="styles.xml"/>
          <Relationship Id="notes" Type="{TYPES}/footnotes" Target="notes.xml"/>
          <Relationship Id="picture" Type="{TYPES}/image" Target="../media/cover.png"/>
          <Relationship Id="external" Type="{TYPES}/image" Target="https://example.invalid/remote.png" TargetMode="External"/>
          </Relationships>""")
        archive.writestr("stories/styles.xml", f"""<w:styles xmlns:w="{WORD}">
          <w:style w:type="paragraph" w:styleId="chapter"><w:name w:val="Heading 1"/><w:rPr><w:b/></w:rPr></w:style>
          <w:style w:type="paragraph" w:styleId="chapter-derived"><w:basedOn w:val="chapter"/></w:style>
          </w:styles>""")
        archive.writestr("stories/notes.xml", f"""<w:footnotes xmlns:w="{WORD}">
          <w:footnote w:id="4"><w:p><w:r><w:footnoteRef/><w:t>注释与题记。</w:t></w:r></w:p></w:footnote>
          </w:footnotes>""")
        archive.writestr("stories/book.xml", f"""<w:document xmlns:w="{WORD}" xmlns:r="{TYPES}"
          xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main"><w:body>
          <w:p><w:pPr><w:pStyle w:val="chapter-derived"/></w:pPr><w:r><w:t>第一章 归家</w:t></w:r></w:p>
          <w:p><w:r><w:t>窗外</w:t></w:r><w:r><w:rPr><w:b/></w:rPr><w:t>落雨</w:t></w:r>
          <w:r><w:footnoteReference w:id="4"/></w:r><w:del><w:r><w:t>正文不得出现此段</w:t></w:r></w:del></w:p>
          <w:p><w:r><w:drawing><a:blip r:embed="picture"/><a:blip r:link="external"/></w:drawing></w:r></w:p>
          <w:tbl><w:tr><w:tc><w:p><w:r><w:t>东门</w:t></w:r></w:p></w:tc>
          <w:tc><w:p><w:r><w:t>西门</w:t></w:r></w:p></w:tc></w:tr></w:tbl>
          <w:p><w:pPr><w:outlineLvl w:val="0"/></w:pPr><w:r><w:t>第二章 来信</w:t></w:r></w:p>
          <w:p><w:r><w:t>她在灯下读信。</w:t></w:r></w:p></w:body></w:document>""")
        archive.writestr("media/cover.png", b64decode(PNG))
    return data.getvalue()


def rtf():
    def escaped(value, encoding="gb18030"):
        return "".join(f"\\'{byte:02x}" for byte in value.encode(encoding))

    image = b64decode(PNG).hex()
    return (
        r"{\rtf1\ansi\ansicpg936\uc1{\stylesheet{\s1 Heading 1;}}"
        rf"{{\info{{\title {escaped('夜雨来信')}}}{{\author {escaped('陆清')}}}}}"
        rf"\pard\s1 {escaped('第一章 归家')}\par\pard {escaped('窗外')}{{\b {escaped('落雨')}}}"
        rf"{{\super\chftn}}{{\footnote\pard\plain\chftn {escaped('注释与题记。')}}}"
        r"\u-10179?\u-8704?\par"
        rf"{{\*\shppict{{\pict\pngblip\picw12\pich18 {image}}}}}\par"
        rf"\trowd\intbl {escaped('东门')}\cell {escaped('西门')}\cell\row"
        r"{\*\ignore 正文不得出现此段}"
        rf"\pard\s1 {escaped('第二章 来信')}\par\pard {escaped('她在灯下读信。')}\par}}"
    ).encode("gb18030")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("worker", "reader", "font"):
        parser.add_argument(name, type=lambda path: Path(path).resolve())
    parser.add_argument("--sample", type=Path, nargs="*", default=[])
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-documents-") as directory:
        root = Path(directory)
        inbox = root / "inbox/books"
        inbox.mkdir(parents=True)
        state = root / "state"
        command = [str(args.worker), str(state)]

        def call(op, **fields):
            reply = request(command, op, **fields)
            assert reply["ok"], reply
            return reply["result"]

        files = [
            ("雨.HTM", "html", "雨中的灯", html()),
            ("灯.DOCX", "docx", "灯下的信", docx()),
            ("信.RTF", "rtf", "夜雨来信", rtf()),
        ]
        for name, _, _, data in files:
            (inbox / name).write_bytes(data)
        (inbox / "重复.HTML").write_bytes(files[0][3])
        (inbox / "旧格式.doc").write_bytes(b"unsupported format")
        (inbox / "损坏.docx").write_bytes(b"not a ZIP file")
        (inbox / "损坏.rtf").write_bytes(br"{\rtf1\ansi {unclosed")
        (inbox / "损坏.html").write_bytes(b"<script>text only in script</script>")
        assert call("import_local_books", inbox=str(inbox.parent)) == {"added": 3, "unchanged": 1, "failed": 3}
        for path in inbox.iterdir():
            path.unlink()
        for sample in args.sample:
            copyfile(sample, inbox / sample.name)
        if args.sample:
            assert call("import_local_books", inbox=str(inbox.parent))["added"] == len(args.sample)
        for path in inbox.iterdir():
            path.unlink()
        shelf = {book["name"]: book for book in call("shelf")}
        for _, extension, title, data in files:
            book = shelf[title]
            assert book["author"] == "陆清", book
            if extension == "html":
                assert book["coverFile"], book
            fingerprint = sha256(data).hexdigest()
            local = state / "books" / fingerprint
            assert (local / f"original.{extension}").read_bytes() == data
            toc = call("toc", source=book["source"], url=book["tocUrl"])
            primary = toc["chapters"][:toc.get("linearChapterCount", len(toc["chapters"]))]
            assert [node["name"] for node in primary] == ["第一章 归家", "第二章 来信"], toc
            first, second = primary
            result = call("content", source=book["source"], url=first["url"])
            markup = b64decode(result["bodyBase64"]).decode()
            assert "正文不得出现此段" not in markup and "example.invalid" not in markup, markup
            assert "<strong>落雨</strong>" in markup and "东门" in markup and "西门" in markup, markup
            if extension == "rtf":
                assert "😀" in markup and "?" not in markup, markup
            elif extension == "html":
                assert "<figcaption>雨夜</figcaption>" in markup, markup
            assert len(result["images"]) == 1 and Path(result["images"][0]["file"]).read_bytes() == b64decode(PNG), result
            assert len(result["epubNotes"]) == 1 and "注释与题记。" in result["epubNotes"][0]["text"], result
            assert not result.get("epubLinks"), result
            second_result = call("content", source=book["source"], url=second["url"])
            assert "她在灯下读信。" in b64decode(second_result["bodyBase64"]).decode()

            manifest = root / "book.json"
            position = root / "position.json"
            image = root / "preview.pgm"
            manifest.write_text(json.dumps({"source": book["source"], "tocUrl": book["tocUrl"]}))
            position.write_text(json.dumps({"version": 1, "source": book["source"], "toc": book["tocUrl"],
                                           "chapter": second["url"], "offset": 0, "px": 48,
                                           "document": "0000000000000000"}))
            preview = subprocess.run([str(args.reader), "--book", str(args.font), str(manifest), *command, str(position),
                                      str(image)], check=True, capture_output=True, text=True, timeout=30)
            assert "chapter=2 page=1" in preview.stdout and image.read_bytes().startswith(b"P5\n"), preview.stdout

        for sample in args.sample:
            fingerprint = sha256(sample.read_bytes()).hexdigest()
            book = next(book for book in shelf.values() if book["bookUrl"] == "local://" + fingerprint)
            toc = call("toc", source=book["source"], url=book["tocUrl"])
            print(sample.name, len(toc["chapters"]), "chapters")
            first = call("content", source=book["source"], url=toc["chapters"][0]["url"])
            assert len(b64decode(first["bodyBase64"])) > 200, first
    print("HTML, DOCX and RTF metadata, chapters, images, tables, notes, original bytes and native resume passed")


if __name__ == "__main__":
    main()
