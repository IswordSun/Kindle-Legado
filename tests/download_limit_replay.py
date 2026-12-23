"""Check same-source download backoff across restart without stalling an independent source."""
from argparse import ArgumentParser
from contextlib import contextmanager
from http.server import ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread
from time import monotonic
import subprocess

from download_check_replay import build_queue
from source_replay import ReplayHandler, make_sources, request


class Pages(ReplayHandler):
    routes = {}

    def do_GET(self):
        self.server.calls.append((self.path, monotonic()))
        if self.path == self.server.throttle:
            self.server.throttle = None
            self.send_response(429)
            self.send_header("Retry-After", str(self.server.delay))
            self.end_headers()
        else:
            super().do_GET()


for i in range(3):
    Pages.routes[f"/{i}/toc"] = "".join(
        f'<div class="chapter"><a class="title" href="part-{n}">章{n}</a></div>' for n in (1, 2))
    Pages.routes[f"/{i}/part-1"] = "<article>第一章。</article>"
    Pages.routes[f"/{i}/part-2"] = '<article>第二章开头。</article><a class="next" href="last">下页</a>'
    Pages.routes[f"/{i}/last"] = "<article>第二章结尾。</article>"


@contextmanager
def replay():
    with ThreadingHTTPServer(("127.0.0.1", 0), Pages) as server:
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server, f"http://127.0.0.1:{server.server_port}"
        finally:
            server.shutdown()
            thread.join()


def verify(command, run, server, origin, phase, delay=6):
    server.calls = []
    server.delay = delay
    path = "/0/last" if phase == "chapter" else "/0/toc"
    server.throttle = path
    spec = make_sources(origin)[0]
    spec["ruleContent"]["nextContentUrl"] = "@css:a.next@href"
    rules = [dict(spec, bookSourceName=name, bookSourceUrl=origin + "/" + phase + name)
             for name in ("limited", "independent")]
    limited, independent = request(command, "import", sources=rules)["result"]["files"]
    run(limited, independent, origin, phase)
    paths = [url for url, _ in server.calls]
    first, retry = [stamp for url, stamp in server.calls if url == path]
    assert retry - first >= delay, server.calls
    sibling = next(stamp for url, stamp in server.calls if url == "/1/toc")
    assert sibling - first >= delay and (sibling < retry) == (phase == "toc"), server.calls
    assert paths.index("/2/last") < paths.index("/1/toc"), paths
    assert paths.count("/0/part-1") == 1, paths
    assert paths.count("/0/part-2") == (2 if phase == "chapter" else 1), paths
    print(phase, "source delayed, independent book completed, resumed in order", paths)
    toc = origin + "/0/toc"
    return dict(source=limited, book_url=toc, toc_url=toc, url=origin + "/0/part-2", cached_read=True)


def offline(command, fields):
    assert request(command, "content", **fields)["result"]["body"] == "第二章开头。\n第二章结尾。"


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument("--queue", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as temp:
        root = Path(temp)
        queue = args.queue.resolve() if args.queue else root / "queue"
        if not args.queue:
            build_queue("download_limit", queue)
        for phase in ("chapter", "toc"):
            progress = root / phase
            progress.mkdir()
            command = [args.worker.resolve(), progress / "state"]

            def run(*fields):
                subprocess.run([queue, *command, progress, *fields], timeout=60, check=True)

            with replay() as (server, origin):
                fields = verify(command, run, server, origin, phase)
            offline(command, fields)
            print("Offline reopening passed")


if __name__ == "__main__":
    main()
