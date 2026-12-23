"""Refresh expiring catalogs without changing the book or losing its offline copy."""
from argparse import ArgumentParser
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from link_resolution_replay import site as replay
from source_replay import AUTHOR, BOOK, make_routes, make_sources, request


def verify(command, server, origin):
    def run(op, **args):
        reply = request(command, op, **args)
        assert reply['ok'], (op, reply, server.calls)
        return reply['result']

    def source_for(name, script, next_page='$.next'):
        spec = make_sources(origin)[1]
        spec['bookSourceUrl'] = origin + '/' + name
        spec['ruleToc'].update(preUpdateJs=script, nextTocUrl=next_page)
        source, = run('import', sources=spec)['files']
        return source

    def calls(*expected):
        assert server.calls == list(expected), server.calls
        server.calls.clear()

    server.routes.update(make_routes())
    source = source_for('renew', 'java.refreshTocUrl()', '''@js:
        var page = JSON.parse(result);
        if (page.expected && !book.tocUrl.endsWith(page.expected)) throw Error("wrong catalog");
        page.next || [];
    ''')
    detail = run('detail', source=source, url=origin + '/json/book')
    fields = dict(source=source, book_url=detail['bookUrl'], url=detail['tocUrl'],
                  book_name=BOOK, book_author=AUTHOR)
    original = run('toc', **fields)
    assert len(original) == 2
    saved = run('add_book', book=dict(detail, source=source))
    ref = dict(id=saved['id'], binding=saved['bindingId'])
    assert run('toc', **fields) == original
    calls('/json/book', '/json/toc')

    # Invalidate the original address. Only the book detail knows the new one.
    first = server.routes.pop('/json/toc')
    server.routes['/json/book']['toc'] = 'list?token=1'
    server.routes['/json/list?token=1'] = dict(first, expected='list?token=1', next='list?token=1&page=2')
    server.routes['/json/list?token=1&page=2'] = {
        'items': [{'title': '第三章', 'url': 'chapter-3'}],
    }
    result = run('refresh_shelf_catalog', **ref, batch=True)
    assert (result['total'], result['added'], result['unread']) == (3, 1, 1), result
    rows = run('toc', **fields)
    assert rows[:2] == original and rows[2]['url'] == origin + '/json/chapter-3'
    calls('/json/book', '/json/list?token=1', '/json/list?token=1&page=2')
    print('First open, batch refresh, pagination, new-chapter marker and offline key passed')

    server.routes['/json/book']['toc'] = 'list?token=2'
    new = server.routes['/json/list?token=2'] = dict(first, next='missing')
    fail = request(command, 'toc', refresh=True, **fields)
    assert fail.get('errorCode') == 'SOURCE_HTTP_FAILED', fail
    assert run('toc', **fields) == rows
    calls('/json/book', '/json/list?token=2', '/json/missing')
    new['next'] = 'list?token=1&page=2'
    assert run('toc', refresh=True, **fields) == rows
    calls('/json/book', '/json/list?token=2', '/json/list?token=1&page=2')
    del server.routes['/json/book']
    fail = request(command, 'refresh_shelf_catalog', **ref)
    assert fail.get('errorCode') == 'SOURCE_HTTP_FAILED', fail
    assert run('toc', **fields) == rows
    book, = run('shelf')
    assert (book['id'], book['bindingId'], book['tocUrl']) == (ref['id'], ref['binding'], fields['url'])
    assert book['unreadChapters'] == 1, book
    calls('/json/book')
    print('Reader refresh, rotated URL, failed detail and partial catalog rollback passed')

    # A branch that never runs must not trigger a detail request. The return
    # value is deliberately unrelated to the chapter list.
    server.routes['/json/direct'] = first
    direct = source_for('direct', '''<js>
        if (book.name && book.author && book.tocUrl.endsWith("/toc")) {
            book.setTocUrl("direct");
        } else {
            java.refreshTocUrl();
        }
        "ignore this string";
    </js>''')
    result = run('toc', **dict(fields, source=direct), refresh=True)
    assert [row['url'] for row in result] == [row['url'] for row in original]
    calls('/json/direct')
    assigned = source_for('assigned', '''@js:
        java.put("session", "active");
        book.tocUrl = "direct";
    ''', '''@js:
        if (java.get("session") !== "active" || !book.tocUrl.endsWith("/direct")) throw Error("context lost");
        [];
    ''')
    assert len(run('toc', **dict(fields, source=assigned), refresh=True)) == 2
    calls('/json/direct')
    broken = source_for('broken', 'throw new Error("expired")')
    broken_fields = dict(fields, source=broken, url=origin + '/json/direct')
    assert len(run('toc', **broken_fields)) == 2
    fail = request(command, 'toc', **broken_fields, refresh=True)
    assert fail.get('errorCode') == 'SOURCE_PARSE_FAILED', fail
    calls('/json/direct')
    print('Conditional replacement and script errors without extra requests passed')
    return fields, rows


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    with TemporaryDirectory() as tmp:
        os.environ['KL_SOURCE_CACHE'] = tmp + '/private'
        os.environ['KL_SOURCE_SESSION'] = tmp + '/session'
        command = [str(parser.parse_args().worker.resolve()), tmp + '/state']
        with replay() as (server, origin):
            fields, expected = verify(command, server, origin)
        assert request(command, 'toc', **fields)['result'] == expected
        print('Offline reopen after server shutdown passed')
