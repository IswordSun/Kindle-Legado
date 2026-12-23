"""Keep new-chapter markers in sync across reader and shelf refreshes."""

from argparse import ArgumentParser
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from threading import Event

from link_resolution_replay import site
from source_replay import AUTHOR, BOOK, make_routes, make_sources, request


def run(command, op, **fields):
    response = request(command, op, **fields)
    assert response['ok'], (op, response)
    return response['result']


def updated(rows):
    return [row['url'].rsplit('/', 1)[-1] for row in rows if row.get('newChapter')]


def seed_volumes(command, server, origin):
    """Leave the old catalog cached and five new chapters ready for the native reader."""
    from volume_toc_replay import source_rule

    source, = run(command, 'import', sources=source_rule(origin))['files']
    book = run(command, 'add_book', book=dict(name=BOOK, author=AUTHOR, source=source,
                                            bookUrl=origin + '/html/book', tocUrl=origin + '/html/toc'))
    volumes = ['第一卷 海上的灯塔', '第二卷 潮汐之间', '第三卷 归航']
    titles = ['海风', '来信', '灯塔守望者', '远航', '静水湾', '灯火', '北方的信使', '雾中来客',
              '旧时光', '晨曦', '最后一班船', '归途']
    old, current = [], []
    numbers = [*'一二三四五六七八九十', '十一', '十二']
    for i, title in enumerate(titles):
        if i % 4 == 0:
            heading = (f'<div class="entry"><span class="title">{volumes[i // 4]}</span>'
                       '<i class="volume">true</i></div>')
            old.append(heading)
            current.append(heading)
        name = f'第{numbers[i]}章'
        row = f'<div class="entry"><a class="title" href="chapter-{i + 1}">{name} {title}</a></div>'
        current.append(row)
        if i + 1 not in (3, 5, 7, 9, 12):
            old.append(row)
        server.routes[f'/html/chapter-{i + 1}'] = f'<article>{name}的正文。</article>'
    server.routes['/html/toc'] = ''.join(old)
    assert len(run(command, 'toc', source=source, url=book['tocUrl'], book_url=book['bookUrl'])) == 7
    server.routes['/html/toc'] = ''.join(current)
    return book


def verify(command, server, origin, race=False):
    def call(op, **fields):
        return run(command, op, **fields)

    server.routes.update(make_routes())
    spec = make_sources(origin)[1]
    spec['ruleToc']['nextTocUrl'] = '$.next'
    source, = call('import', sources=spec)['files']
    toc = origin + '/json/toc'
    args = dict(source=source, url=toc, book_url=origin + '/json/book')
    first = call('toc', **args)
    book = call('add_book', book=dict(name=BOOK, author=AUTHOR, source=source,
                                      bookUrl=args['book_url'], tocUrl=toc))
    ref = dict(id=book['id'], binding=book['bindingId'])

    def count():
        return next(row for row in call('shelf') if row['id'] == ref['id']).get('unreadChapters', 0)

    def reader(refresh=False):
        return call('toc', **args, refresh=refresh, include_updates=True)

    def chapter(name, **flags):
        return call('content', source=source, url=origin + '/json/' + name, toc_url=toc,
                    book_url=args['book_url'], **flags)

    def new(key):
        server.routes['/json/' + key] = dict(body='新章正文 ' + key)
        return dict(url=key, title='海外来信')

    items = server.routes['/json/toc']['items']
    items.insert(1, new('insert'))
    items.append(new('end'))
    assert len(first) == 2 and count() == 0
    # The first refresh comes from the open book, before any shelf refresh.
    call('toc', **args, refresh=True)
    assert count() == 2, ('new chapters missing after reader refresh', count())
    rows = reader()
    assert updated(rows) == ['insert', 'end']
    assert server.calls == ['/json/toc'] * 2, server.calls
    normal = call('toc', **args)
    assert not updated(normal) and 'catalogHash' not in normal[0]
    wire = subprocess.run(command, input=json.dumps(dict(op='toc', **args)).encode(),
                          check=True, capture_output=True, timeout=30).stdout
    fingerprint = 14695981039346656037
    for byte in wire:
        fingerprint = ((fingerprint ^ byte) * 1099511628211) & ((1 << 64) - 1)
    assert rows[0]['catalogHash'] == f'{fingerprint:016x}'
    assert chapter('insert', cache_only=True)['cached']
    assert chapter('insert', cached_read=True, mark_read=True)['body']
    assert count() == 2
    assert chapter('insert', mark_read=True)['body']
    assert count() == 1 and updated(reader()) == ['end']
    assert reader()[0]['catalogHash'] == rows[0]['catalogHash']
    window = call('toc', **args, offline_window=dict(anchor='', count=100))
    assert any(r.get('offlineReady') for r in window)
    assert window[0]['catalogHash'] == rows[0]['catalogHash']
    assert call('refresh_shelf_catalog', **ref, batch=True)['added'] == 0
    assert count() == 1
    print('First reader refresh, download, cached scan, read and stable download fingerprint passed')

    # Same URLs, different order. Only the genuinely new URL is added.
    items.reverse()
    items.insert(0, new('foreword'))
    assert call('refresh_shelf_catalog', **ref)['added'] == 1
    assert updated(reader()) == ['foreword', 'end']
    assert reader()[0]['catalogHash'] != rows[0]['catalogHash']
    server.routes['/json/toc']['next'] = '/missing'
    assert not request(command, 'toc', **args, refresh=True, include_updates=True)['ok']
    assert count() == 2 and updated(reader()) == ['foreword', 'end']
    del server.routes['/json/toc']['next']
    del server.routes['/json/foreword']
    assert not request(command, 'content', source=source, url=origin + '/json/foreword',
                       book_url=args['book_url'], mark_read=True)['ok']
    assert count() == 2
    print('Reordering, mixed refresh paths, partial catalog and failed chapter preserved the right markers')

    # Same source and chapter links but a different work or a preview catalog.
    server.routes['/json/preview'] = dict(items=[items[1]])
    for fields in (dict(book_url=origin + '/json/preview-book'), dict(url=origin + '/json/preview')):
        alternate = call('toc', **dict(args, **fields), refresh=True, include_updates=True)
        assert not updated(alternate) and count() == 2
    items.pop(0)
    assert updated(reader(True)) == ['end'] and count() == 1
    call('set_shelf_refresh', **ref, skip=True)
    items.append(new('sequel'))
    assert call('refresh_shelf_catalog', **ref, batch=True)['status'] == 'skipped'
    assert updated(reader(True)) == ['end', 'sequel']
    print('Separate catalog, separate book, removed chapter and manual refresh with batch disabled passed')

    if race:
        waiting, release = Event(), Event()

        class Delayed(server.RequestHandlerClass):
            def do_GET(self):
                if self.path == '/json/toc':
                    waiting.set()
                    release.wait(10)
                super().do_GET()

        server.RequestHandlerClass = Delayed
        items.append(new('extra'))
        with ThreadPoolExecutor(max_workers=1) as pool:
            pending = pool.submit(reader, True)
            try:
                assert waiting.wait(5)
                assert chapter('end', mark_read=True)['body']
                assert not pending.done() and count() == 1
            finally:
                release.set()
            assert updated(pending.result()) == ['sequel', 'extra']
        items.pop()
        assert updated(reader(True)) == ['sequel'] and count() == 1
        print('Reading while the catalog was downloading did not block or restore an old marker')
    else:
        assert chapter('end', mark_read=True)['body']
    assert chapter('sequel', cache_only=True)['cached'] and count() == 1
    return args


def offline(command, args):
    assert updated(run(command, 'toc', **args, include_updates=True)) == ['sequel']
    assert run(command, 'content', source=args['source'], book_url=args['book_url'], toc_url=args['url'],
               url=args['url'].rsplit('/', 1)[0] + '/sequel', mark_read=True)['body']
    assert 'unreadChapters' not in run(command, 'shelf')[0]
    assert run(command, 'toc', **args, include_updates=True) == run(command, 'toc', **args)
    print('Offline reopen and final acknowledgement passed')


def verify_long(command, server, origin):
    source, = run(command, 'import', sources=make_sources(origin)[1])['files']
    args = dict(source=source, url=origin + '/serial', book_url=origin + '/work')
    book = run(command, 'add_book', book=dict(name=BOOK, source=source, author=AUTHOR,
                                            bookUrl=args['book_url'], tocUrl=args['url']))
    items = [dict(title='海上来信', url='/00000')]
    server.routes['/serial'] = dict(items=items)
    first, = run(command, 'toc', **args)
    items.extend(dict(title='海上来信', url=f'/{i:05d}') for i in range(1, 16384))
    rows = run(command, 'toc', **args, refresh=True, include_updates=True)
    assert len(rows) == 16384 and len(updated(rows)) == 16383
    assert rows[-1]['newChapter'] and 'newChapter' not in rows[0]
    assert run(command, 'shelf')[0]['unreadChapters'] == 16383
    print('Maximum chapter count and 16383 unread chapters passed')

    # Fill most of the response budget with the catalog alone. Hints must
    # never turn a supported book into a response-too-large error.
    padding = 249 - len(json.dumps(first, ensure_ascii=False, separators=(',', ':')).encode())
    assert padding > 0
    for i, item in enumerate(items):
        item['url'] = '/' + 'x' * padding + f'{i:05d}'
    rows = run(command, 'toc', **args, refresh=True, include_updates=True)
    assert len(rows) == len(updated(rows)) == 16384 and rows[-1]['url'].endswith('16383')
    assert 'price' not in rows[0] and 'price' in run(command, 'toc', **args)[0]
    assert updated(run(command, 'toc', **args, offline_updates=True)) == updated(rows)
    assert run(command, 'shelf')[0]['unreadChapters'] == len(rows)
    summary = run(command, 'refresh_shelf_catalog', id=book['id'], binding=book['bindingId'])
    assert summary['unread'] == 16384 and not summary['added']
    print('Near-limit catalog remained readable, markers retained on shelf, visible in reader:', len(updated(rows)))


if __name__ == '__main__':
    parser = ArgumentParser()
    parser.add_argument('worker', type=Path)
    parser.add_argument('--long', action='store_true')
    options = parser.parse_args()
    with TemporaryDirectory() as tmp:
        cmd = [str(options.worker.resolve()), tmp + '/state']
        with site() as (server, origin):
            args = verify(cmd, server, origin, race=True)
        offline(cmd, args)
        if options.long:
            with site() as (server, origin):
                verify_long([cmd[0], tmp + '/long'], server, origin)
