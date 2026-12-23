"""Exercise the native book entry against the actual source worker."""

import argparse
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from threading import Thread

from source_replay import CHAPTERS, ReplayHandler, make_sources, request


FINAL_PARAGRAPH = "灯塔熄灯前，最后一艘船入港。"


class BookReplay(ReplayHandler):
    routes = {
        **ReplayHandler.routes,
        "/html/chapter-2": ReplayHandler.routes["/html/chapter-2"] + '<a rel="next" href="final-sheet">下一页</a>',
        "/html/final-sheet": f'<article>{FINAL_PARAGRAPH}</article><a rel="next" href="chapter-1#top">回到第一章</a>',
    }

    def do_GET(self):
        self.server.requests.append(self.path)
        if self.path == "/html/final-sheet" and self.server.fail_final_page:
            self.send_error(503)
            return
        super().do_GET()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reader", type=Path)
    parser.add_argument("worker", type=Path)
    parser.add_argument("font", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-book-") as directory:
        root = Path(directory)
        state, manifest, position = root / "worker", root / "book.json", root / "position.json"
        worker = [str(args.worker.resolve()), str(state)]

        def render(image, *, check=True, bookmark=position):
            return subprocess.run([
                str(args.reader.resolve()), "--book", str(args.font.resolve()), str(manifest),
                worker[0], worker[1], str(bookmark), str(image),
            ], check=check, capture_output=True, text=True, timeout=35)

        def preview(name, chapter, offset):
            image = root / f"{name}.pgm"
            run = render(image)
            assert f"chapter={chapter} page=1 offset={offset}" in run.stdout, run.stdout
            data = image.read_bytes()
            assert data.startswith(b"P5\n1072 1448\n255\n")
            return data

        with ThreadingHTTPServer(("127.0.0.1", 0), BookReplay) as server:
            server.fail_final_page = False
            server.requests = []
            thread = Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                origin = f"http://127.0.0.1:{server.server_port}"
                source = make_sources(origin)[0]
                source["ruleContent"]["nextContentUrl"] = "@css:a[rel=next]@href"
                added = request(worker, "import", sources=source)
                assert added["ok"] and added["result"]["imported"] == 1, added
                manifest.write_text(json.dumps({
                    "source": added["result"]["files"][0],
                    "tocUrl": origin + "/html/toc",
                }))
                first = preview("first", 1, 0)
                saved = json.loads(position.read_text())
                assert saved["chapter"] == origin + "/html/chapter-1"
                chapter = {"source": added["result"]["files"][0], "url": origin + "/html/chapter-2"}
                checkpoint = position.with_suffix(".json.download")
                toc_request = {"op": "toc", "source": saved["source"], "url": saved["toc"]}
                toc = subprocess.run(worker, input=json.dumps(toc_request).encode(),
                                     capture_output=True, check=True, timeout=30).stdout
                fingerprint = 14695981039346656037
                for byte in toc:
                    fingerprint = ((fingerprint ^ byte) * 1099511628211) & ((1 << 64) - 1)
                download = dict(version=1, source=saved["source"], toc=saved["toc"], first=saved["chapter"],
                                catalog=f"{fingerprint:016x}", next=2)
                # Old progress can claim that a chapter whose cache was lost is complete.
                missing = request(worker, "cache_info", kind="content", **chapter)
                assert missing["result"]["state"] == "missing", missing
                prior_requests = list(server.requests)
                cached_request = dict(chapter, toc_url=saved["toc"], cached_read=True)
                assert request(worker, "content", **cached_request) == {"ok": True, "result": {"missing": True}}
                assert server.requests == prior_requests
                checkpoint.write_text(json.dumps(download))
                resumed = render(root / "legacy-download.pgm")
                assert "download=restored done=0 total=2" in resumed.stdout, resumed.stdout
                assert json.loads(checkpoint.read_text()) == download
                checkpoint.write_text(json.dumps(dict(download, cacheSynced=True, next=1)))
                resumed = render(root / "synced-download.pgm")
                assert "download=restored done=1 total=2" in resumed.stdout, resumed.stdout
                checkpoint.write_text(json.dumps(dict(download, version=2, cacheSynced=True, next=1)))
                resumed = render(root / "scoped-download.pgm")
                assert "download=restored done=1 total=2" in resumed.stdout, resumed.stdout
                # A catalog can be published before its replacement download checkpoint is saved.
                previous = json.dumps(dict(download, cacheSynced=True, first=chapter["url"], next=1))
                checkpoint.write_text(previous)
                resumed = render(root / "changed-catalog.pgm")
                assert "download=restored done=0 total=2" in resumed.stdout, resumed.stdout
                assert checkpoint.read_text() == previous
                checkpoint.unlink()
                # A legacy bookmark has no text to locate after a document change.
                saved.pop("context", None)
                saved.update(chapter=chapter["url"], offset=3, px=48)
                position.write_text(json.dumps(saved))
                preview("legacy-fallback", 2, 0)
                assert json.loads(position.read_text()) == saved
                # Explicitly select the chapter start for the cache repair scenario.
                position.write_text(json.dumps(dict(saved, offset=0)))
                second = preview("second", 2, 0)
                complete_body = CHAPTERS[1][1] + "\n" + FINAL_PARAGRAPH
                complete = {"ok": True, "result": {"body": complete_body}}
                assert request(worker, "content", **chapter) == complete
                prior_requests = list(server.requests)
                assert request(worker, "content", **cached_request) == complete
                assert server.requests == prior_requests
                # Reproduce the old reader's final-chapter request without its catalog boundary.
                [last_cache] = [path for path in state.rglob("*.txt") if path.read_text() == complete_body]
                last_cache.unlink()
                truncated = {"ok": True, "result": {"body": CHAPTERS[1][1]}}
                assert request(worker, "content", **chapter) == truncated
                preview("old-cache", 2, 0)
                before = position.read_bytes()
                # A failure after the first page must leave both the old cache and the bookmark intact.
                refresh = {**chapter, "next": origin + "/html/chapter-1", "refresh": True}
                server.fail_final_page = True
                failed = request(worker, "content", **refresh)
                assert failed.get("errorCode") == "SOURCE_HTTP_FAILED", failed
                assert request(worker, "content", **chapter) == truncated
                assert position.read_bytes() == before
                server.fail_final_page = False
                assert request(worker, "content", **refresh) == complete
                assert preview("repaired", 2, 0) == second
                saved = json.loads(position.read_text())
                assert saved["offset"] == 0 and saved["px"] == 48
                assert second != first
                # A valid byte boundary in this unchanged chapter must survive reflow.
                saved["offset"] = 3
                position.write_text(json.dumps(saved))
                previous = position.read_bytes()
                cache = last_cache.read_bytes()
                renamed = dict(source, bookSourceName="Renamed Lighthouse", lastUpdateTime=1234567)
                updated = request(worker, "import", sources=renamed)
                assert updated["ok"] and updated["result"]["updated"] == 1, updated
                assert updated["result"]["files"] == [chapter["source"]]
                assert position.read_bytes() == previous and last_cache.read_bytes() == cache
            finally:
                server.shutdown()
                thread.join()
        offline = preview("offline", 2, 3)
        assert json.loads(position.read_text())["chapter"] == origin + "/html/chapter-2"
        assert offline == second
        failure = request(worker, "content", **refresh)
        assert failure.get("errorCode") == "NETWORK_FAILED", failure
        assert request(worker, "content", **chapter) == complete
        saved = json.loads(position.read_text())
        assert saved["context"] and complete_body.encode()[3:].startswith(saved["context"].encode())
        # A directory at the bookmark path prevents an atomic save even when the test runs as root.
        blocked = root / "blocked-position"
        blocked.mkdir()
        still_readable = root / "without-bookmark-write.pgm"
        reading = render(still_readable, bookmark=blocked)
        assert "bookmark=unsaved" in reading.stdout and "chapter=1 page=1 offset=0" in reading.stdout
        assert still_readable.read_bytes().startswith(b"P5\n1072 1448\n255\n")
        assert blocked.is_dir() and not list(blocked.iterdir())
        assert not list(root.glob(f"{blocked.name}.tmp.*"))
        # The following cases write legacy cache contents directly.
        last_cache.with_suffix(".provenance").unlink()
        added_prefix = "新版在章首插入了一段。\n"
        last_cache.write_text(added_prefix + complete_body)
        shifted = len(added_prefix.encode()) + 3
        preview("shifted-context", 2, shifted)
        assert json.loads(position.read_text())["offset"] == shifted
        # The same passage in two places is insufficient to recover a position.
        last_cache.write_text(added_prefix + complete_body + "\n" + complete_body)
        shifted_position = position.read_bytes()
        preview("ambiguous-context", 2, 0)
        assert position.read_bytes() == shifted_position
        last_cache.write_text(added_prefix + complete_body)
        preview("recovered-context", 2, shifted)

        lead = "港口 夜里。\n"
        paragraph = "她拆开没有署名的 信，船只在黎明前靠岸。"
        last_cache.write_text(lead + paragraph)
        position.write_text(json.dumps(dict(saved, offset=0, context="")))
        preview("before-nbsp", 2, 0)
        saved = json.loads(position.read_text())
        old_anchor = len(lead.encode())
        saved["offset"] = old_anchor
        position.write_text(json.dumps(saved))
        preview("before-nbsp-bookmark", 2, old_anchor)
        old_position = position.read_bytes()

        refreshed_lead = lead.replace(" ", "\u00a0")
        refreshed = paragraph.replace(" ", "\u00a0")
        last_cache.write_text(refreshed_lead + refreshed)
        refreshed_anchor = len(refreshed_lead.encode())
        preview("nbsp-refresh", 2, refreshed_anchor)
        assert json.loads(position.read_text())["context"].startswith(refreshed)

        last_cache.write_text(lead + paragraph)
        preview("nbsp-rollback", 2, old_anchor)
        last_cache.write_text(refreshed_lead + refreshed + "\n" + refreshed)
        position.write_bytes(old_position)
        preview("ambiguous-nbsp", 2, 0)
        assert position.read_bytes() == old_position

        spaced = "她拆开 \u00a0没有署名的\t信，船只在黎明前靠岸。"
        compact = "她拆开没有署名的信，船只在黎明前靠岸。"
        last_cache.write_text(lead + spaced)
        position.write_text(json.dumps(dict(saved, offset=0, context="")))
        preview("before-inline-spaces", 2, 0)
        saved = json.loads(position.read_text())
        saved["offset"] = old_anchor
        position.write_text(json.dumps(saved))
        preview("inline-space-bookmark", 2, old_anchor)
        spaced_position = position.read_bytes()

        refreshed_lead += "\t\u00a0"
        refreshed_anchor = len(refreshed_lead.encode())
        last_cache.write_text(refreshed_lead + compact)
        preview("remove-inline-spaces", 2, refreshed_anchor)
        assert json.loads(position.read_text())["context"] == compact
        last_cache.write_text(lead + spaced)
        preview("restore-inline-spaces", 2, old_anchor)

        last_cache.write_text(refreshed_lead + compact + "\n" + compact.replace("船只", "船 只"))
        position.write_bytes(spaced_position)
        preview("ambiguous-inline-spaces", 2, 0)
        assert position.read_bytes() == spaced_position
        # Even a verbatim occurrence competes with a re-paragraphed copy.
        reflowed = compact.replace("没有", "\n　没有")
        last_cache.write_text(refreshed_lead + spaced + "\n" + reflowed)
        preview("ambiguous-paragraph-boundary", 2, 0)
        assert position.read_bytes() == spaced_position
        last_cache.write_text(refreshed_lead + reflowed)
        preview("changed-paragraph-boundary", 2, refreshed_anchor)

        saved = json.loads(position.read_text())
        assert saved["context"] == reflowed
        # Recover cosmetic legacy settings without resetting the chapter.
        position.write_text(json.dumps(dict(saved, px=999, finishedChapter=saved["chapter"])))
        preview("legacy-font", 2, refreshed_anchor)
        recovered = json.loads(position.read_text())
        assert recovered["finishedChapter"] == saved["chapter"]
        assert recovered["chapter"] == saved["chapter"] and recovered["px"] != 999
        for damaged in ('{"version":', json.dumps(dict(saved, toc=origin + "/other"))):
            position.write_text(damaged)
            image = root / "unresolved.pgm"
            failed = render(image, check=False)
            assert failed.returncode and not image.exists(), failed.stdout
            assert position.read_text() == damaged
        saved["chapter"] = origin + "/html/removed-chapter"
        original = json.dumps(saved)
        position.write_text(original)
        image = root / "removed.pgm"
        failed = render(image, check=False)
        assert failed.returncode and not image.exists(), failed.stdout
        assert position.read_text() == original

        # The saved text is within the chapter limit, but JSON escaping needs a compact reply.
        large = complete_body + "\n" + "\x01" * 720_001
        last_cache.write_text(large)
        saved.update(chapter=chapter["url"], offset=0, context="")
        position.write_text(json.dumps(saved))
        preview("encoded-offline-chapter", 2, 0)
        fingerprint = 14695981039346656037
        for byte in large.encode():
            fingerprint = ((fingerprint ^ byte) * 1099511628211) & ((1 << 64) - 1)
        assert json.loads(position.read_text())["document"] == f"{fingerprint:016x}"
        # A saved download checkpoint can outlive a chapter's cached body.
        checkpoint.write_text(json.dumps(dict(download, cacheSynced=True)))
        previous = position.read_bytes()
        last_cache.unlink()
        failed = render(root / "missing-downloaded-chapter.pgm", check=False)
        assert failed.returncode and "code=NETWORK_FAILED" in failed.stdout, failed.stdout
        assert json.loads(checkpoint.read_text()) == dict(download, cacheSynced=True, next=1, total=2)
        assert position.read_bytes() == previous
        print("Chapter refresh, offline continuation, bookmark write failure and context restoration passed")


if __name__ == "__main__":
    main()
