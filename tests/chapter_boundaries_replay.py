"""A chapter pager may also contain previous, next and non-adjacent catalog links."""
import argparse
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from link_resolution_replay import site
from source_replay import KEYWORD, make_sources, request


def verify(command, server, origin):
    def run(op, **fields):
        response = request(command, op, **fields)
        assert response['ok'], (op, response, server.calls[-8:])
        return response['result']

    spec = make_sources(origin)[1]
    spec['ruleContent']['nextContentUrl'] = '$.next[*]'
    source, = run('import', sources=spec)['files']
    catalog = '/catalog'
    a, b, c, d = [f'/read?id={i}' for i in range(1, 5)]
    second = b + '&part=2'
    third = '/another-page'
    items = [{'title': f'第{i}章', 'url': path} for i, path in enumerate((a, b, c, d), 1)]
    server.routes.update({
        catalog: {'items': items},
        a: {'body': '第一章内容。'},
        b: {'body': '雪停了。', 'next': [a + '#top', second, c, d]},
        second: {'body': '天晴了。', 'next': [a, third]},
        third: {'body': '船靠岸了。', 'next': [b, d]},
        c: {'body': '第三章内容。'},
        d: {'body': '末章。', 'next': [c, a]},
    })
    book = dict(source=source, book_url=origin + '/book')
    toc = dict(book, url=origin + catalog)
    read = dict(book, toc_url=toc['url'], url=origin + b, next=origin + c)
    assert len(run('toc', **toc)) == 4
    server.calls.clear()
    run('content', cache_only=True, **read)
    chapter = run('content', cached_read=True, **read)
    assert chapter['body'] == '雪停了。\n天晴了。\n船靠岸了。', (chapter, server.calls)
    assert server.calls == [b, second, third], server.calls
    server.calls.clear()
    last = run('content', **dict(read, url=origin + d, next=origin + a))
    assert last['body'] == '末章。' and server.calls == [d], (last, server.calls)
    print('Previous, next, non-adjacent, final and fragment links passed')

    # Use the same content requests made by the background download queue.
    batch = dict(toc, book_url=origin + '/batch')
    assert len(run('toc', **batch)) == 4
    server.routes[a]['next'] = [d, b]
    server.routes[c]['next'] = [b, a, d]
    server.calls.clear()
    for current, following in ((a, b), (b, c), (c, d), (d, a)):
        fields = dict(read, book_url=batch['book_url'], url=origin + current, next=origin + following)
        run('content', cache_only=True, **fields)
    assert server.calls == [a, b, second, third, c, d], server.calls
    print('All four queued chapters downloaded without duplicate chapter requests')

    server.redirects['/alias'] = a
    server.routes[b]['next'] = ['/alias', second, third]
    server.calls.clear()
    assert run('content', refresh=True, **read)['body'] == chapter['body'], server.calls
    assert server.calls == [b, '/alias', a, second, third], server.calls
    for links in (['/alias', second], [second, '/alias']):
        server.routes[b]['next'] = links
        server.calls.clear()
        assert run('content', refresh=True, **read)['body'] == chapter['body'], server.calls
        assert server.calls[-1] == third and len(server.calls) == 5, server.calls
    print('Redirect to another chapter ignored, real pages retained')

    server.routes[b]['next'] = [second, d]
    server.routes[second]['next'] = []
    server.routes[catalog]['items'] = items[:3]
    other = dict(toc, book_url=origin + '/other')
    assert len(run('toc', **other)) == 3
    server.calls.clear()

    def refresh(fields):
        return run('content', refresh=True, **fields)['body']

    assert refresh(dict(read, book_url=other['book_url'])) == '雪停了。\n天晴了。\n末章。'
    assert refresh(read) == '雪停了。\n天晴了。'
    assert server.calls == [b, second, d, b, second], server.calls
    assert len(run('toc', refresh=True, **toc)) == 3
    assert refresh(read) == '雪停了。\n天晴了。\n末章。'
    server.routes[catalog]['items'] = items[::-1]
    assert len(run('toc', refresh=True, **toc)) == 4
    assert refresh(read) == '雪停了。\n天晴了。'
    server.routes.pop(catalog)
    assert not request(command, 'toc', refresh=True, **toc)['ok']
    assert refresh(read) == '雪停了。\n天晴了。'
    server.routes.pop(second)
    assert not request(command, 'content', refresh=True, **read)['ok']
    assert run('content', cached_read=True, **read)['body'] == '雪停了。\n天晴了。'
    print('Book isolation, catalog changes and interrupted refresh passed')

    # If this book has moved, an old catalog without the current chapter
    # should not turn a legitimate continuation into a chapter boundary.
    server.routes['/moved'] = {'body': '新址。', 'next': [a]}
    server.routes[a].pop('next')
    assert refresh(dict(read, url=origin + '/moved')) == '新址。\n第一章内容。'

    # Testing a source has its own live catalog and must not publish any cache.
    spec.update(bookSourceUrl=origin + '/live', searchUrl=origin + '/lookup')
    live, = run('import', sources=spec)['files']
    server.routes['/lookup'] = {'items': [{'title': KEYWORD, 'url': '/work'}]}
    server.routes['/work'] = {'title': KEYWORD, 'toc': catalog}
    server.routes[catalog] = {'items': items}
    server.routes[a]['next'] = [d, b]
    server.calls.clear()
    assert run('test_source', source=live, key=KEYWORD)['passed'] == 4
    assert server.calls == ['/lookup', '/work', catalog, a], server.calls
    print('Live source check used its own unsaved catalog')
    return read


def offline(command, fields, origin):
    def body(book):
        return request(command, 'content', cached_read=True, **book)['result']['body']

    assert body(fields) == '雪停了。\n天晴了。'
    expected = ['第一章内容。', '雪停了。\n天晴了。\n船靠岸了。', '第三章内容。', '末章。']
    for i, text in enumerate(expected, 1):
        book = dict(fields, book_url=origin + '/batch', url=origin + f'/read?id={i}',
                    next=origin + f'/read?id={i % 4 + 1}')
        assert body(book) == text, i
    print('Offline reopen of refreshed book and all four queued chapters passed')


def long_catalog(command, server, origin, source, session=None, count=10_000):
    # The device starts a new worker process for each queued download.
    toc = dict(source=source, book_url=origin + '/long', url=origin + '/long/toc')
    current = '/r/500'
    following = '/r/501'
    continuation = '/p/500'
    items = [{'title': str(i), 'url': f'/r/{i}'} for i in range(count)]
    server.routes.update({
        '/long/toc': {'items': items},
        current: {'body': '上半篇。', 'next': ['/r/2', continuation, f'/r/{count-1}']},
        continuation: {'body': '下半篇。'},
    })
    fields = dict(toc, url=origin + current, toc_url=toc['url'], next=origin + following)

    def update():
        result = request(command, 'toc', refresh=True, **toc)
        assert result['ok'] and len(result['result']) == count, result.get('error')

    def read(split=True):
        server.calls.clear()
        result = request(command, 'content', refresh=True, **fields)
        assert result['ok'], (result, server.calls)
        assert server.calls == ([current, continuation] if split else [current]), server.calls
        assert result['result']['body'] == ('上半篇。\n下半篇。' if split else '上半篇。')

    update()
    read()
    if session is not None:
        index, = session.glob('chapter-pages-*.json')
        snapshot = index.read_bytes()
        assert len(snapshot) == 64 + count * 16
        os.utime(index, (100, 100))
        read()
        assert index.stat().st_mtime == 100, 'second read rebuilt the index'
        for invalid in (snapshot[:20], snapshot[:-1] + bytes([snapshot[-1] ^ 1])):
            index.write_bytes(invalid)
            read()
            assert index.read_bytes() == snapshot
        print('Warm reuse, truncation and damaged index recovery passed')
    # Same-size replacement makes the old continuation a chapter in its own right.
    items[777]['url'] = continuation
    update()
    read(split=False)
    print(f'{count} chapters and same-size catalog refresh passed')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    with TemporaryDirectory() as tmp:
        os.environ.update(KL_SOURCE_CACHE=tmp + '/private', KL_SOURCE_SESSION=tmp + '/session')
        command = [str(parser.parse_args().worker.resolve()), tmp + '/state']
        with site() as (server, origin):
            fields = verify(command, server, origin)
            long_catalog(command, server, origin, fields['source'], Path(tmp) / 'session')
            del os.environ['KL_SOURCE_SESSION']
            long_catalog(command, server, origin, fields['source'], count=1000)
        offline(command, fields, origin)
