"""Offline directory fixtures for native/offline directory and the cache-only worker."""
from argparse import ArgumentParser
from hashlib import md5
import json
from pathlib import Path
from tempfile import TemporaryDirectory

from catalog_updates_replay import run, seed_volumes
from partial_response_replay import site
from source_replay import make_sources, request


def volumes(command, server, origin, damage, reader=None):
    book = seed_volumes(command, server, origin)
    key = dict(source=book['source'], book_url=book['bookUrl'], toc_url=book['tocUrl'])
    url = lambda n: origin + f'/html/chapter-{n}'
    args = dict(source=key['source'], book_url=key['book_url'], url=key['toc_url'], include_updates=True)
    assert len(run(command, 'toc', refresh=True, **args)) == 12

    def unread():
        return [i + 1 for i, row in enumerate(run(command, 'toc', **args)) if row.get('newChapter')]

    for n in (1, 3, 4, 9, 11):
        run(command, 'content', **key, url=url(n), cache_only=True)
    # A second work uses exactly the same chapter link.
    other = dict(key, book_url=origin + '/html/other', toc_url=origin + '/html/other-toc')
    run(command, 'add_book', book=dict(source=key['source'], name='别册', author='青禾',
                                      bookUrl=other['book_url'], tocUrl=other['toc_url']))
    run(command, 'content', **other, url=url(2), cache_only=True)
    damage(md5(url(4).encode()).hexdigest() + '.txt')
    server.calls.clear()
    assert run(command, 'check_cached', **key, urls=[url(n) for n in range(1, 13)])['ready'] == '101000001010'
    urls = [url(n) for n in range(1, 13)]
    assert run(command, 'list_cached', **key, urls=urls, limit=3)['ready'] == '101000001'
    assert run(command, 'list_cached', **key, urls=urls[9:], limit=3)['ready'] == '010'
    # A long run of corrupt files must not bypass the body-read budget.
    assert run(command, 'list_cached', **key, urls=[url(4)] * 101, limit=2)['ready'] == '0' * 100
    assert unread() == [3, 5, 7, 9, 12]
    assert run(command, 'content', **key, url=url(5), offline_open=True) == {'missing': True}
    for option in ('cached_read', 'cache_only', 'refresh'):
        assert not request(command, 'content', **key, url=url(3), offline_open=True, **{option: True})['ok']
    assert run(command, 'content', **key, url=url(3), cached_read=True, mark_read=True)['body']
    assert unread() == [3, 5, 7, 9, 12]
    if reader:
        reader(book, 'volumes')
    else:
        assert run(command, 'content', **key, url=url(9), offline_open=True)['body']
    assert unread() == [3, 5, 7, 12]
    assert not server.calls, server.calls
    print('Only the explicitly opened cached chapter was acknowledged. No source requests.')


def seed_long(command, server, origin):
    """Open the first saved chapter near the end of a 10,000 chapter book."""
    source, = run(command, 'import', sources=make_sources(origin)[1])['files']
    book = run(command, 'add_book', book=dict(name='万里行舟', author='青禾', source=source,
                                             bookUrl=origin + '/river', tocUrl=origin + '/contents'))
    items = [dict(title=f'第{n}章', url=f'/river/{n}') for n in range(1, 10001)]
    server.routes['/contents'] = json.dumps(dict(items=items), ensure_ascii=False)
    catalog = run(command, 'toc', source=source, url=book['tocUrl'], book_url=book['bookUrl'])
    assert len(catalog) == len(items)
    for item in items[-3:]:
        server.routes[item['url']] = json.dumps(dict(body=item['title'] + '。沿岸有一座灯塔。'))
        run(command, 'content', source=source, url=origin + item['url'],
            book_url=book['bookUrl'], toc_url=book['tocUrl'], cache_only=True)
    position = dict(version=1, source=source, toc=book['tocUrl'], chapter=catalog[-3]['url'],
                    document='', offset=0, px=42)
    return book, position


def sparse(command, server, origin):
    book, _ = seed_long(command, server, origin)
    key = dict(source=book['source'], book_url=book['bookUrl'], toc_url=book['tocUrl'])
    server.calls.clear()
    urls = [origin + f'/river/{n}' for n in range(1, 10001)]
    flags = ''
    requests = 0
    while len(flags) < len(urls):
        start = len(flags)
        batch = urls[start:start + (2048 if start else 100)]
        flags += run(command, 'list_cached', **key, urls=batch, limit=15)['ready']
        assert start < len(flags) <= start + len(batch)
        requests += 1
    assert flags == '0' * 9997 + '111' and requests == 6
    for invalid in ([], [''], ['a' * 4096], ['a\0b'], urls[:2049]):
        assert not request(command, 'list_cached', **key, urls=invalid, limit=1)['ok']
    for limit in (0, 101):
        assert not request(command, 'list_cached', **key, urls=urls[:1], limit=limit)['ok']
    assert not request(command, 'check_cached', **key, urls=urls[:101])['ok']
    assert not server.calls, server.calls
    print('Sparse offline scan verified chapters 9998–10000 in six requests, without source access.')


def pages(command, server, origin, reader=None):
    source, = run(command, 'import', sources=make_sources(origin)[0])['files']
    book = run(command, 'add_book', book=dict(name='潮汐', author='青禾', source=source,
                                             bookUrl=origin + '/long', tocUrl=origin + '/list'))
    server.routes['/list'] = ''.join(
        f'<div class="chapter"><a class="title" href="/c-{n}">第{n}章  海边来信</a></div>'
        for n in range(1, 242))
    args = dict(source=source, url=book['tocUrl'], book_url=book['bookUrl'])
    catalog = run(command, 'toc', **args)
    assert len(catalog) == 241
    saved = [*range(1, 25), 101, 212, 241]
    for n in saved:
        server.routes[f'/c-{n}'] = f'<article>第{n}章的灯塔。</article>'
        run(command, 'content', source=source, url=origin + f'/c-{n}', book_url=book['bookUrl'],
            toc_url=book['tocUrl'], cache_only=True)
    # The native test refreshes the table of contents during a second scan.
    server.routes['/list'] = ('<div class="chapter"><a class="title" href="/extra">序章</a></div>'
                              + server.routes['/list'])
    server.calls.clear()
    if reader:
        reader(book, 'pages')
    else:
        def ready_indices(rows):
            urls = [row['url'] for row in rows]
            flags = ''.join(run(command, 'check_cached', source=source, toc_url=book['tocUrl'],
                                book_url=book['bookUrl'], urls=urls[i:i + 100])['ready']
                            for i in range(0, len(rows), 100))
            return [i for i, flag in enumerate(flags, 1) if flag == '1']

        assert ready_indices(catalog) == saved
        refreshed = run(command, 'toc', **args, refresh=True)
        assert len(refreshed) == 242 and ready_indices(refreshed) == [n + 1 for n in saved]
    assert server.calls == ['/list'], server.calls
    print('27 of 241 cached. Only the explicit catalog refresh contacted the source.')


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    with TemporaryDirectory() as tmp, site() as (server, origin):
        state = Path(tmp) / 'state'

        def damage(name):
            path, = state.rglob(name)
            path.write_text('损坏的正文')

        worker = parser.parse_args().worker.resolve()
        volumes([worker, state], server, origin, damage)
        pages([worker, Path(tmp) / 'pages'], server, origin)
        sparse([worker, Path(tmp) / 'long'], server, origin)
