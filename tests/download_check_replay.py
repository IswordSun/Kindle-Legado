"""Interrupt the native queue before and after the first verification checkpoint."""
from argparse import ArgumentParser
from hashlib import md5
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from script_context_replay import AUTHOR, BOOK, CHAPTERS, native_rule, replay
from source_replay import request


def verify(command, run, remove, server, origin):
    source, = request(command, 'import', sources=native_rule(origin))['result']['files']
    work = dict(source=source, book_url=origin + '/json/book', toc_url=origin + '/json/toc')
    args = [source, work['book_url'], work['toc_url'], BOOK, AUTHOR]
    missing = '/json/chapter-2'
    fields = dict(work, url=origin + missing)
    expected = {'body': CHAPTERS[1][1]}
    run(args, 'start', 'finish')
    assert request(command, 'content', cached_read=True, **fields)['result'] == expected
    for case, steps in [
        ('cancel in queue', [('start', 'cancel', 'start', 'finish')]),
        ('restart while waiting', [('start',), ('paused', 'start', 'finish')]),
        ('cancel during TOC', [('start', 'dispatch', 'cancel'), ('start', 'finish')]),
        ('failed TOC', [('start', 'fail-toc'), ('start', 'finish')]),
        ('suspend during TOC', [('start', 'dispatch', 'suspend', 'finish')]),
        ('partial check', [('start', 'first', 'cancel'), ('resume-first', 'finish')]),
        ('legacy cancellation', [('legacy-cancelled', 'start', 'finish')]),
        ('legacy failure', [('legacy-failed', 'start', 'finish')]),
    ]:
        remove(md5(fields['url'].encode()).hexdigest() + '.txt')
        assert request(command, "cache_info", kind="content", **fields)["result"]["state"] == "missing"
        server.calls.clear()
        for actions in steps:
            run(args, *actions)
        cached = request(command, 'content', cached_read=True, **fields)
        assert server.calls == [missing] and cached.get('result') == expected, (case, server.calls, cached)
        run(args, 'completed')
        print(case, 'repaired just the missing chapter')
    return fields, expected


def build_queue(name, queue):
    link = '-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections'
    subprocess.run([os.environ.get('CC', 'cc'), '-O1', '-Inative', '-Inative/core',
                    '-ffunction-sections', '-fdata-sections', link, f'tests/{name}.c',
                    'native/book.c', 'native/worker.c', 'native/downloads.c',
                    'native/core/protocol/json_util.c', 'native/core/reader/reader.c', '-o', queue],
                   cwd=Path(__file__).resolve().parents[1], check=True)


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    parser.add_argument('--queue', type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        queue = args.queue or root / 'queue'
        if not args.queue:
            build_queue('download_check', queue)
        state = root / 'state'
        command = [args.worker.resolve(), state]
        position = root / ('1' * 32 + '.' + '2' * 32 + '.json')
        saved = b'{"index":1,"offset":42}'
        position.write_bytes(saved)

        def run(fields, *actions):
            result = subprocess.run([queue.resolve(), *command, root, *fields, *actions],
                                    text=True, capture_output=True, timeout=60)
            assert not result.returncode, (actions, result.stdout, result.stderr)
            assert position.read_bytes() == saved

        def remove(name):
            file, = state.rglob(name)
            file.unlink()

        with replay() as (server, origin):
            fields, expected = verify(command, run, remove, server, origin)
        assert request(command, 'content', cached_read=True, **fields)['result'] == expected
        print('Offline reopening passed')


if __name__ == '__main__':
    main()
