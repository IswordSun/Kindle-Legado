"""Exercise the source-file import used by the Kindle bookshelf."""

import argparse
import json
from pathlib import Path
from tempfile import TemporaryDirectory

from source_replay import make_sources, request


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-legado-source-import-") as directory:
        root = Path(directory)
        inbox = root / "inbox"
        inbox.mkdir()
        config = inbox / "sources.json"
        worker = [str(args.worker.resolve()), str(root / "state")]

        def load():
            return request(worker, "import_sources_file", inbox=str(inbox))

        def fail(code):
            reply = load()
            assert not reply["ok"] and reply["errorCode"] == code, reply

        fail("SOURCE_IMPORT_MISSING")
        for content, code in [
            (b"[{},]", "SOURCE_IMPORT_JSON"),
            (b'"https://example.test/sources.json"', "SOURCE_IMPORT_FORMAT"),
            (b" \n", "SOURCE_IMPORT_EMPTY"),
            (b"[{},null]", "SOURCE_IMPORT_EMPTY"),
            (b"\xff\xfe{", "SOURCE_IMPORT_ENCODING"),
            (b'{"name":"\x80"}', "SOURCE_IMPORT_ENCODING"),
        ]:
            config.write_bytes(content)
            fail(code)
        with config.open("wb") as stream:
            stream.truncate(16 * 1024 * 1024 + 1)
        fail("SOURCE_IMPORT_TOO_LARGE")

        first, second = make_sources("http://example.test")
        second["searchUrl"] = '{{cookie.setCookie(source.key,source.getVariable())}}\n/search,{"method":"POST","body":"q={{key}}"}'
        second["exploreUrl"] = '[{"title":"书榜","url":"/list","style":{"layout_flexBasisPercent":0.5,"layout_flexGrow":1}}]'
        first["bookSourceComment"] = "书源说明" * 145000
        payload = json.dumps([first, {}, second, first], ensure_ascii=False).encode()
        assert len(payload) > 1024 * 1024
        config.write_bytes(b"\xef\xbb\xbf" + payload)
        reply = load()
        assert reply["ok"], reply
        saved = reply["result"]
        assert (saved["added"], saved["skipped"]) == (2, 2), saved
        assert len(saved["files"]) == 2
        [rule_file] = (root / "state").rglob(saved["files"][1])
        stored = json.loads(rule_file.read_bytes())
        for field in ("searchUrl", "exploreUrl"):
            assert stored[field] == second[field], field

        for codec, bom in [("utf-16-le", b"\xff\xfe"), ("utf-16-be", b"\xfe\xff")]:
            config.write_bytes(bom + json.dumps(second, ensure_ascii=False).encode(codec))
            reply = load()
            assert reply["ok"] and reply["result"]["unchanged"] == 1, reply
            assert reply["result"]["files"] == [saved["files"][1]]

        second["exploreUrl"] = '热榜::/hot,{"headers":"{\\"Accept\\":\\"text/html\\",\\"Host\\":\\"example.test\\"}"}\n新书::/new'
        config.write_text(json.dumps(second, ensure_ascii=False), encoding="utf-8")
        assert load()["result"]["updated"] == 1
        assert json.loads(rule_file.read_bytes())["exploreUrl"] == second["exploreUrl"]
        assert load()["result"]["unchanged"] == 1

        config.write_bytes(b"[{")
        fail("SOURCE_IMPORT_JSON")
        listing = request(worker, "sources")
        assert listing["ok"] and {row["source"] for row in listing["result"]} == set(saved["files"])

        third = {**second, "bookSourceName": "保留书源", "bookSourceUrl": "http://keep.example.test"}
        added = request(worker, "import", sources=third)
        assert added["ok"] and added["result"]["added"] == 1, added
        keep, = added["result"]["files"]
        book = dict(source=saved["files"][0], bookUrl="http://example.test/book",
                    tocUrl="http://example.test/chapters", name="已加入书架", author="作者")
        result = request(worker, "add_book", book=book)
        assert result["ok"], result
        before = request(worker, "shelf")
        assert before["ok"] and len(before["result"]) == 1, before
        invalid = request(worker, "delete_sources", sources=[keep, "../invalid.legado.json"])
        assert not invalid["ok"], invalid
        removed = request(worker, "delete_sources", sources=saved["files"] + saved["files"])
        assert removed["ok"] and removed["result"] == {"removed": 2, "failed": 0}, removed
        assert request(worker, "delete_sources", sources=saved["files"])["result"] == {"removed": 0, "failed": 0}
        assert not rule_file.exists()
        listing = request(worker, "sources")
        assert listing["ok"] and [row["source"] for row in listing["result"]] == [keep], listing
        assert request(worker, "shelf") == before
        print("File import, failure recovery, batch source deletion and shelf retention passed")


if __name__ == "__main__":
    main()
