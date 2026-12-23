"""Exercise tests/offline_resume_ui.c with separate caches and one saved place.

Run against partial_response_replay.site(). The callbacks invoke a worker for
each data directory, run the native test in that directory and copy just the
position from the first one. Disconnect the site's tunnel for offline steps.
Pass the retry callback to run_reader so the same reader observes reconnection.
"""
import subprocess
from threading import Timer

from catalog_updates_replay import run
from partial_response_replay import ROW
from source_replay import make_sources


def run_reader(argv, reconnect=None, timeout=150):
    """Run FONT WORKER STATE BOOK POSITION WIDTH HEIGHT PPI MODE in a private directory."""
    with subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True) as process:
        timer = Timer(timeout, process.kill)
        timer.start()
        output = []
        try:
            for line in process.stdout:
                output.append(line)
                if line.strip() == 'retry-ready':
                    assert reconnect
                    reconnect()
                    reconnect = None
                    process.stdin.write('1\n')
                    process.stdin.flush()
            assert process.wait() == 0 and not reconnect, ''.join(output)
        finally:
            timer.cancel()
            if process.poll() is None:
                process.kill()
        return ''.join(output)


def exercise(server, origin, command, reader, reconnect, disconnect):
    server.routes.update({
        '/html/toc': ROW.replace('second', 'first').replace('第二章', '第一章') +
                     ROW.replace('第二章', '第二章 潮汐与归途'),
        '/html/first': '<article>' + '第一章 海边的灯塔。<br>' * 240 + '</article>',
        '/html/second': '<article>' + '第二章 潮汐与归途。<br>' * 240 + '</article>',
    })
    books = {}
    for device in ('original', 'other', 'empty', 'limited'):
        cmd = command(device)
        source, = run(cmd, 'import', sources=make_sources(origin)[0])['files']
        book = run(cmd, 'add_book', book=dict(name='海风', author='青禾', source=source,
                                              bookUrl=origin + '/html/book', tocUrl=origin + '/html/toc'))
        books[device] = book
        if device in ('other', 'limited'):
            assert len(run(cmd, 'toc', source=source, url=book['tocUrl'], book_url=book['bookUrl'])) == 2
            run(cmd, 'content', source=source, url=origin + '/html/first', next=origin + '/html/second',
                book_url=book['bookUrl'], toc_url=book['tocUrl'], cache_only=True)
    anchor = reader('original', books['original'], 'prime')
    disconnect()
    reader('empty', books['empty'], 'no-toc')
    reader('other', books['other'], 'offline')
    reader('other', books['other'], 'back')
    reconnect()
    server.calls.clear()
    server.faults['/html/second'] = ['limit']
    reader('limited', books['limited'], 'limit')
    assert server.calls == ['/html/second'] * 2, server.calls
    server.calls.clear()
    disconnect()
    assert reader('other', books['other'], 'retry', reconnect) == anchor
    assert server.calls == ['/html/second'], server.calls
    disconnect()
    assert reader('other', books['other'], 'cached') == anchor
