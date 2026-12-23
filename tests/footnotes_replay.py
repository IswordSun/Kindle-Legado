"""Check annotated chapter pagination, offline reuse and same-body refresh."""

import argparse
from base64 import b64decode
import json
from http.server import ThreadingHTTPServer
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from threading import Thread

from source_replay import ReplayHandler, make_sources, request


class FootnotePages(ReplayHandler):
    routes = {
        "/html/toc": '<div class="chapter"><a class="title" href="notes">同页脚注</a></div>',
        "/html/notes": (
            '<article><p>甲段真实可见的文字<sup class="reference" id="r1">'
            '<a href="#cite_note-1">[1]</a></sup>继续阅读。</p>'
            '<p>正文中的普通数字 <a href="#section">3</a> 保持原样。</p><p id="section">小节</p>'
            '<ol><li id="cite_note-1"><span class="mw-cite-backlink"><a href="#r1">↑</a></span>'
            '<span class="reference-text">第一条注释说明。</span></li></ol></article>'
            '<a rel="next" href="notes-next">下一页</a>'
        ),
        "/html/notes-next": (
            '<article><p>乙段沿用相同编号<a role="doc-noteref" href="#note-body">1</a>继续阅读。</p></article>'
            '<aside id="note-body" role="doc-footnote">第二条注释说明。</aside>'
        ),
    }

    def do_GET(self):
        self.routes = self.server.routes
        super().do_GET()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reader", type=Path)
    parser.add_argument("worker", type=Path)
    parser.add_argument("font", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-footnotes-") as temp:
        root = Path(temp)
        state = root / "state"
        command = [str(args.worker.resolve()), str(state)]

        def call(op, **fields):
            reply = request(command, op, **fields)
            assert reply["ok"], (op, reply)
            return reply["result"]

        def render(name):
            image = root / f"{name}.pgm"
            result = subprocess.run([
                str(args.reader.resolve()), "--book", str(args.font.resolve()), str(manifest),
                *command, str(root / "position.json"), str(image),
            ], check=True, text=True, capture_output=True, timeout=35)
            return result.stdout, image.read_bytes()

        with ThreadingHTTPServer(("127.0.0.1", 0), FootnotePages) as server:
            server.routes = FootnotePages.routes
            thread = Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                origin = f"http://127.0.0.1:{server.server_port}"
                spec = make_sources(origin)[0]
                spec["ruleContent"].update(content="@css:article@text", nextContentUrl="@css:a[rel=next]@href")
                source, = call("import", sources=spec)["files"]
                url = origin + "/html/notes"
                query = dict(source=source, url=url, next=url)
                # Rejected candidates still need a work limit. Ordinary links
                # preceding a real note must not consume that limit.
                def after_links(prefix):
                    server.routes = {**FootnotePages.routes, "/html/notes": (
                        '<article>' + prefix +
                        '<p>保留正文<a role="doc-noteref" href="#ok">8</a>继续阅读</p></article>'
                        '<aside id="ok" role="doc-footnote">有效脚注</aside>'
                        '<aside id="empty" role="doc-footnote"></aside>'
                    )}
                    return call("content", refresh=True, **query)

                noise = '<p>段落<a role="doc-noteref" href="#empty">7</a></p>'
                exhausted = after_links(noise * 1024)
                assert "保留正文" in exhausted["body"] and not exhausted.get("footnotes", {}).get("references")
                valid = after_links('<a href="#other">目录</a>' * 1500 + noise * 1023)
                assert valid["footnotes"]["references"][0]["text"] == "[8] 有效脚注"
                server.routes = FootnotePages.routes
                chapter = call("content", refresh=True, **query)
                body = chapter["body"].encode()
                references = chapter["footnotes"]["references"]
                spans = [body[r["start"]:r["end"]].decode() for r in references]
                assert spans == ["[1]", "1"], references
                assert [r["text"] for r in references] == ["[1] 第一条注释说明。", "[1] 第二条注释说明。"]
                hidden, = chapter["footnotes"]["hidden"]
                assert "↑" in body[hidden["start"]:hidden["end"]].decode()
                assert "正文中的普通数字3保持原样" in "".join(chapter["body"].split())
                manifest = root / "book.json"
                manifest.write_text(json.dumps(dict(source=source, tocUrl=origin + "/html/toc")))
                online, pixels = render("online")
                assert "chapter footnotes=2 page_lines=0" in online

                spec["ruleContent"]["content"] = (
                    '@css:article@html@js:result.replace("甲段", "新版段落").replace("乙段", "下一段")'
                )
                assert call("import", sources=spec)["files"] == [source]
                scripted = call("content", refresh=True, **query)
                assert scripted["body"].startswith("新版段落真实可见的文字[1]"), scripted
                rewritten = scripted["body"].encode()
                refs = scripted["footnotes"]["references"]
                assert [rewritten[r["start"]:r["end"]].decode() for r in refs] == spans, scripted
                assert [r["text"] for r in refs] == [r["text"] for r in references]
                assert refs[0]["start"] == references[0]["start"] + len("新版".encode())
                assert "chapter footnotes=2 page_lines=0" in render("scripted")[0]

                spec["ruleContent"]["content"] = "@css:article@text"
                assert call("import", sources=spec)["files"] == [source]
                assert call("content", refresh=True, **query) == chapter

                def refresh_with(rule):
                    spec["ruleContent"]["replaceRegex"] = rule
                    assert call("import", sources=spec)["files"] == [source]
                    return call("content", refresh=True, **query)

                for rule, prefix, continuation in (
                    ("##^甲段##引子##继续阅读。##接着读。", "引子", "接着读。"),
                    (r"##(?<=甲)段##引子##(?<verb>继续)(?=阅读)##${verb}来", "甲引子", "继续来阅读。"),
                    ("##(?s)甲段(.*)##$1###", "", "继续阅读。"),
                ):
                    cleaned = refresh_with(rule)
                    assert cleaned["body"].startswith(f"{prefix}真实可见的文字[1]{continuation}")
                    adjusted = cleaned["footnotes"]["references"]
                    encoded = cleaned["body"].encode()
                    assert [encoded[r["start"]:r["end"]].decode() for r in adjusted] == spans
                    assert [r["text"] for r in adjusted] == [r["text"] for r in references]
                    [definition] = cleaned["footnotes"]["hidden"]
                    assert "↑" in encoded[definition["start"]:definition["end"]].decode()
                    assert call("content", **query) == cleaned

                removed = refresh_with(r"##\[1\]##（一）")
                [remaining] = removed["footnotes"]["references"]
                assert remaining["text"] == references[1]["text"]
                assert not removed["footnotes"]["hidden"]
                assert "第一条注释说明。" in removed["body"]

                del spec["ruleContent"]["replaceRegex"]
                assert call("import", sources=spec)["files"] == [source]
                assert call("content", refresh=True, **query) == chapter
                server.routes = {key: value.replace("甲段", "新版")
                                 for key, value in FootnotePages.routes.items()
                                 if key != "/html/notes-next"}
                assert not request(command, "content", refresh=True, **query)["ok"]
                assert call("content", **query) == chapter
                server.routes = {path: html.replace('class="reference"', 'class="plain"')
                                 .replace('role="doc-noteref"', 'role="link"')
                                 for path, html in FootnotePages.routes.items()}
                assert call("content", refresh=True, **query) == {"body": chapter["body"]}
                server.routes = FootnotePages.routes
                assert call("content", refresh=True, **query) == chapter

                # A limit reached after processing a footnote must keep all offsets intact.
                tail = FootnotePages.routes["/html/notes-next"]
                server.routes = {**FootnotePages.routes, "/html/notes-next": tail.replace(
                    "</article>", "<p>" + "甲" * 16_500 + "</p></article>", 1)}
                original = call("content", refresh=True, **query)
                assert original["body"].count("甲") > 16_384
                assert refresh_with("##(?=甲)##新") == original
                del spec["ruleContent"]["replaceRegex"]
                assert call("import", sources=spec)["files"] == [source]
                server.routes = FootnotePages.routes
                assert call("content", refresh=True, **query) == chapter

                # A larger JSON representation must still transport the same footnotes and offsets.
                suffix = "\x01" * 720_001 + "缓存末尾"
                annotated_page = FootnotePages.routes["/html/notes-next"]
                server.routes = {**FootnotePages.routes, "/html/notes-next": annotated_page.replace(
                    "</article>", f"<p>{suffix}</p></article>", 1)}
                wide = call("content", refresh=True, accept_body_base64=True, **query)
                assert wide["footnotes"] == chapter["footnotes"]
                decoded = b64decode(wide["bodyBase64"], validate=True)
                assert decoded.startswith(body) and decoded.endswith(suffix.encode())
                shown, _ = render("wide-with-footnotes")
                assert "chapter footnotes=2 page_lines=0" in shown
                server.routes = FootnotePages.routes
                assert call("content", refresh=True, **query) == chapter
            finally:
                server.shutdown()
                thread.join()

        assert call("content", **query) == chapter
        assert render("offline")[1] == pixels
        sidecar, = state.rglob("*.notes")
        sidecar.unlink()
        assert call("content", **query) == {"body": chapter["body"]}
        fallback, fallback_pixels = render("legacy")
        assert "chapter footnotes=" not in fallback and fallback_pixels != pixels
    print("Numeric references, paginated byte spans, popup-only notes and offline/legacy rendering passed")


if __name__ == "__main__":
    main()
