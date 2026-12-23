"""Exercise Legado cache calls across separate Kindle worker requests."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Barrier, Thread
from time import monotonic, sleep

from source_replay import request


class Pages(BaseHTTPRequestHandler):
    def do_GET(self):
        _, source, route = self.path.split("/", 2)
        if route.startswith("parallel-"):
            self.server.parallel.wait(8)
        payload = {
            "action": route,
            "title": "书源缓存测试",
            "toc": f"/{source}/toc",
            "items": [{"url": f"/{source}/book", "title": "书源缓存测试"}],
            "chapters": [{"url": f"/{source}/chapter", "name": "缓存数据"}],
        }
        data = json.dumps(payload, ensure_ascii=False).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *_):
        pass


@contextmanager
def replay():
    with ThreadingHTTPServer(("127.0.0.1", 0), Pages) as server:
        server.parallel = Barrier(2)
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server.server_port
        finally:
            server.shutdown()
            thread.join()


def source(origin, label):
    base = f"{origin}/{label}"
    search = ("@js:(function(){"
              f"if (!cache.put('token', {json.dumps(label)}, 0)) throw Error('cache write failed');"
              f"return {json.dumps(base + '/search')};"
              "})()")
    info = """@js:(function() {
        const action = JSON.parse(result).action;
        if (action === 'token') return JSON.stringify(cache.get('token') ?? null);
        if (action === 'seed') {
            const writes = [
                cache.putMemory('token', 'session'), cache.putMemory('object', {items: [1, true, '段评']}),
                cache.put('number', 'durable'), cache.putMemory('number', 42), cache.putFile('token', 'file'),
                cache.put('indefinite', 'persisted'), cache.put('seconds', 'valid', 60),
                cache.put('expired', 'old', -1), cache.putFile('expired', 'old', -1),
            ];
            if (writes.some(ok => !ok)) throw Error('cache setup failed');
        }
        if (action === 'short') {
            cache.put('short', 'live', 3);
            cache.putFile('short', 'live', 3);
        }
        if (action === 'remove-memory') {
            cache.deleteMemory('token');
            cache.deleteMemory('object');
        }
        if (action === 'remove-all') cache.delete('token');
        if (action.startsWith('parallel-')) cache.put(action, 'saved');
        if (action === 'capacity') {
            const text = 'x'.repeat(60000);
            return JSON.stringify(Array.from({length: 5}, (_, i) => cache.putFile('bulk' + i, text)));
        }
        const memo = cache.getFromMemory('indefinite') ?? null;
        return JSON.stringify({
            token: cache.get('token') ?? null, disk: cache.get('token', true) ?? null,
            file: cache.getFile('token') ?? null, object: cache.getFromMemory('object') ?? null,
            numberMemory: cache.getMemory('number') ?? null, number: cache.get('number') ?? null,
            numberAfterGet: cache.getFromMemory('number') ?? null,
            memo, permanent: cache.get('indefinite') ?? null, seconds: cache.get('seconds') ?? null,
            expired: cache.get('expired') ?? null, expiredFile: cache.getFile('expired') ?? null,
            short: cache.get('short') ?? null, shortFile: cache.getFile('short') ?? null,
            first: cache.get('parallel-first') ?? null, second: cache.get('parallel-second') ?? null,
        });
    })()"""
    return {
        "bookSourceName": label,
        "bookSourceUrl": base,
        "bookSourceType": 0,
        "searchUrl": search,
        "ruleSearch": {"bookList": "$.items", "name": "$.title", "bookUrl": "$.url"},
        "ruleBookInfo": {"name": "$.title", "tocUrl": "$.toc", "intro": info},
        "ruleToc": {
            "chapterList": "$.chapters", "chapterUrl": "$.url",
            "chapterName": "@js:JSON.parse(result).name + ' ' + cache.get('token')",
        },
        "ruleContent": {"content": "@js:JSON.parse(result).title + '：' + cache.get('token') + ' 正文。'"},
    }


def detail(call, origin, source_file, action, label="alpha"):
    result = call("detail", source=source_file, url=f"{origin}/{label}/{action}")
    return json.loads(result["intro"])


def check(call, origin, *, capacity=False):
    alpha, beta = call("import", sources=[source(origin, label) for label in ("alpha", "beta")])["files"]
    results = call("search", source=alpha, key="缓存", page=1)
    assert len(results) == 1, results
    assert detail(call, origin, alpha, "token") == "alpha", "search value lost in detail worker"
    assert detail(call, origin, beta, "token", label="beta") is None
    chapters = call("toc", source=alpha, url=f"{origin}/alpha/toc")
    assert [chapter["name"] for chapter in chapters] == ["缓存数据 alpha"], chapters
    assert "alpha 正文" in call("content", source=alpha, url=chapters[0]["url"])["body"]

    state = detail(call, origin, alpha, "seed")
    assert (state["token"], state["disk"], state["file"]) == ("session", "alpha", "file"), state
    assert state["object"] == {"items": [1, True, "段评"]}, state
    assert (state["number"], state["numberMemory"], state["memo"]) == ("durable", 42, "persisted"), state
    assert state["numberAfterGet"] == "durable", state
    assert (state["seconds"], state["expired"], state["expiredFile"]) == ("valid", None, None), state
    saved = detail(call, origin, alpha, "read")
    assert (saved["token"], saved["object"]) == ("session", state["object"]), saved
    other = detail(call, origin, beta, "read", label="beta")
    assert (other["token"], other["object"], other["seconds"]) == (None, None, None), other
    short = detail(call, origin, alpha, "short")
    started = monotonic()
    assert (short["short"], short["shortFile"]) == ("live", "live"), short

    state = detail(call, origin, alpha, "remove-memory")
    assert (state["token"], state["disk"], state["file"], state["object"]) == ("alpha", "alpha", "file", None), state
    with ThreadPoolExecutor(max_workers=2) as pool:
        writes = [pool.submit(detail, call, origin, alpha, "parallel-" + name) for name in ("first", "second")]
        for write in writes:
            write.result()
    if capacity:
        assert detail(call, origin, alpha, "capacity") == [True, True, True, True, False]
    # A throttled emulator's real-time clock can advance more slowly than the host's.
    sleep(max(0, 3.1 - (monotonic() - started)))
    while True:
        state = detail(call, origin, alpha, "read")
        if (state["short"], state["shortFile"]) == (None, None) or monotonic() - started > 20:
            break
        sleep(0.35)
    assert (state["first"], state["second"], state["short"], state["shortFile"]) == ("saved", "saved", None, None), state
    state = detail(call, origin, alpha, "remove-all")
    assert (state["token"], state["disk"], state["file"]) == (None, None, None), state
    call("search", source=alpha, key="缓存", page=1)
    return alpha


def check_restart(call, origin, alpha):
    state = detail(call, origin, alpha, "read")
    assert (state["disk"], state["permanent"], state["first"]) == ("alpha", "persisted", "saved"), state
    assert (state["numberMemory"], state["memo"], state["short"]) == (None, None, None), state
    assert detail(call, origin, alpha, "read")["memo"] == "persisted"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-script-cache-") as tmp, replay() as port:
        root = Path(tmp)
        origin = f"http://127.0.0.1:{port}"

        def call(op, *, session=root / "memory", **fields):
            command = ["env", f"KL_SOURCE_CACHE={root / 'private'}", f"KL_SOURCE_MEMORY={session}",
                       str(args.worker.resolve()), str(root / "library")]
            result = request(command, op, **fields)
            assert result["ok"], (op, result)
            return result["result"]

        alpha = check(call, origin, capacity=True)
        assert not list((root / "library").rglob("cache-*.json"))
        for directory in (root / "private", root / "memory"):
            assert directory.stat().st_mode & 0o777 == 0o700
            assert all(path.stat().st_mode & 0o777 == 0o600 for path in directory.iterdir())
        check_restart(lambda op, **fields: call(op, session=root / "next-memory", **fields), origin, alpha)
        print("search, detail, TOC, text, source isolation, typed memory, TTL, quota, concurrent writes and restart passed")


if __name__ == "__main__":
    main()
