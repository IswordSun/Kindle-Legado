"""Exercise source link resolution through HTTP redirects and an offline reopen."""
from argparse import ArgumentParser
from contextlib import contextmanager
from http.server import ThreadingHTTPServer
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import urlsplit

from source_replay import AUTHOR, BOOK, CHAPTERS, ReplayHandler, make_sources, request


SEARCH = '/start?keyword=9876'
BOOK_PATH = '/open?edition=1&token=a%26b%3Dc'
TOC_PATH = '/shelf/list?part=1&size=2'
FIRST = '/go/one?lang=zh&text=1'
SECOND = '/contents/text/two'
REDIRECTS = {
    SEARCH: '/indexes/current/results',
    BOOK_PATH: '/shelf/42/detail',
    TOC_PATH: '/contents/42/index?lang=zh',
    FIRST: '/reader/42/start',
}


def routes(authority):
    return {
        REDIRECTS[SEARCH]: {'items': [{
            'title': BOOK, 'writer': AUTHOR,
            'url': authority + BOOK_PATH.replace('&', '&amp;'),
        }]},
        REDIRECTS[BOOK_PATH]: {
            'title': BOOK, 'writer': AUTHOR,
            'toc': '../list?part=1&amp;size=2',
        },
        REDIRECTS[TOC_PATH]: {'items': [
            {'title': CHAPTERS[0][0], 'url': authority + FIRST.replace('&', '&amp;')},
            {'title': CHAPTERS[1][0], 'url': '../text/two'},
        ]},
        REDIRECTS[FIRST]: {'body': CHAPTERS[0][1]},
        SECOND: {'body': CHAPTERS[1][1]},
    }


class Pages(ReplayHandler):
    def do_GET(self):
        self.server.calls.append(self.path)
        if self.path in self.server.redirects:
            self.send_response(302)
            self.send_header('Location', self.server.redirects[self.path])
            self.end_headers()
            return
        if self.path not in self.server.routes:
            self.send_error(404)
            return
        address = urlsplit(self.path).path
        self.routes = {address: self.server.routes[self.path]}
        super().do_GET()


@contextmanager
def site():
    with ThreadingHTTPServer(('127.0.0.1', 0), Pages) as server:
        authority = f'//127.0.0.1:{server.server_port}'
        server.calls = []
        server.redirects = REDIRECTS.copy()
        server.routes = routes(authority)
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server, 'http:' + authority
        finally:
            server.shutdown()
            thread.join()


@contextmanager
def replay():
    with site() as (server, origin), site() as (other, destination):
        server.other = other
        server.redirects['/last'] = destination + '/read/last.html'
        yield server, origin


def source_rule(origin):
    spec = make_sources(origin)[1]
    spec.update(bookSourceName='跳转链接回放',
                searchUrl='//' + urlsplit(origin).netloc + '/start?keyword={{key}}')
    return spec


def verify_fields(run, server, origin):
    spec = source_rule(origin)
    spec.update(bookSourceUrl=origin + '/cover-source', searchUrl=origin + '/links')
    spec['ruleSearch']['coverUrl'] = '$.picture'
    source, = run('import', sources=spec)['files']
    authority = '//' + urlsplit(origin).netloc
    options = json.dumps({'method': 'POST', 'body': 'q=a&amp;b'}, separators=(',', ':'))
    # Do not fetch the HTTPS target. Verify the extracted URL only.
    server.routes['/links'] = {'items': [
        {'title': '一', 'writer': AUTHOR, 'url': authority + '/action?a=1&amp;b=2,' + options,
         'picture': authority + '/cover?edition=1&#38;size=4'},
        {'title': '二', 'writer': AUTHOR, 'url': 'https://example.invalid/book?a=1&b=2',
         'picture': 'cover?edition=2&#x26;size=4'},
    ]}
    one, two = run('search', source=source, key='9876', page=1)
    assert one['bookUrl'] == origin + '/action?a=1&b=2,' + options, one
    assert one['coverUrl'] == origin + '/cover?edition=1&size=4', one
    assert two['bookUrl'] == 'https://example.invalid/book?a=1&b=2', two
    assert two['coverUrl'] == origin + '/cover?edition=2&size=4', two
    print('Cover paths, numeric entities, explicit HTTPS and POST body passed')

    spec.update(bookSourceUrl=origin + '/script-source')
    spec['ruleToc']['nextTocUrl'] = '@js:JSON.parse(result).pages || []'
    server.routes['/menu'] = {
        'items': [{'title': '上', 'url': 'one'}],
        'pages': ['javascript:void(0)', authority + '/menu?n=2&amp;size=1'],
    }
    server.routes['/menu?n=2&size=1'] = {
        'items': [{'title': '下', 'url': 'two'}], 'pages': ['menu#top'],
    }
    source, = run('import', sources=spec)['files']
    start = len(server.calls)
    rows = run('toc', source=source, url=origin + '/menu', book_url=origin + '/book')
    assert [row['url'] for row in rows] == [origin + '/one', origin + '/two'], rows
    assert server.calls[start:] == ['/menu', '/menu?n=2&size=1'], server.calls[start:]
    print('Script pagination ignored placeholder links and stopped at the first page')


def verify_moved(command, run, server, origin):
    # The final chapter has no next-chapter URL. Its first page redirects to
    # a different origin. Follow its continuations, reject unrelated chapters.
    spec = source_rule(origin)
    spec.update(bookSourceUrl=origin + '/moved-source')
    spec['ruleContent']['nextContentUrl'] = '$.next'
    source, = run('import', sources=spec)['files']
    fields = dict(source=source, book_url=origin + '/story', url=origin + '/last')
    remote = server.other
    start = len(server.calls)
    remote.routes.update({
        '/read/last.html': {'body': '第一段。', 'next': 'last_2.html'},
        '/read/last_2.html': {'body': '第二段。', 'next': 'last_3.html'},
        '/read/last_3.html': {'body': '第三段。', 'next': 'different.html'},
    })
    result = run('content', **fields)
    assert result['body'].splitlines() == ['第一段。', '第二段。', '第三段。'], (
        result, remote.calls)
    assert server.calls[start:] == ['/last']
    assert remote.calls == ['/read/last.html', '/read/last_2.html', '/read/last_3.html']
    print('Complete final chapter after origin and directory change passed')
    del remote.routes['/read/last_2.html']
    remote.routes['/read/last.html']['body'] = '未完成的新版。'
    failed = request(command, 'content', refresh=True, **fields)
    assert not failed['ok'] and failed['errorCode'] == 'SOURCE_HTTP_FAILED', failed
    assert remote.calls[-1] == '/read/last_2.html', remote.calls
    assert run('content', cached_read=True, **fields) == result
    fresh = dict(fields, url=origin + '/fresh')
    server.redirects['/fresh'] = server.redirects['/last']
    failed = request(command, 'content', cache_only=True, **fresh)
    assert not failed['ok'] and failed['errorCode'] == 'SOURCE_HTTP_FAILED', failed
    assert run('content', cached_read=True, **fresh) == {'missing': True}
    print('Interrupted continuation kept the old chapter and did not cache a partial chapter')
    return fields, result


def verify(command, server, origin):
    def run(op, **fields):
        reply = request(command, op, **fields)
        assert reply['ok'], (op, reply, server.calls)
        return reply['result']

    source, = run('import', sources=source_rule(origin))['files']
    hit, = run('search', source=source, key='9876', page=1)
    assert (hit['name'], hit['author'], hit['bookUrl']) == (BOOK, AUTHOR, origin + BOOK_PATH), hit
    book = run('detail', source=source, url=hit['bookUrl'])
    assert book['bookUrl'] == hit['bookUrl'] and book['tocUrl'] == origin + TOC_PATH, book
    fields = dict(source=source, book_url=hit['bookUrl'])
    rows = run('toc', url=book['tocUrl'], **fields)
    assert [row['name'] for row in rows] == [name for name, _ in CHAPTERS], rows
    assert [row['url'] for row in rows] == [origin + FIRST, origin + SECOND], rows
    for row, (_, expected) in zip(rows, CHAPTERS):
        read = dict(fields, url=row['url'])
        result = run('content', **read)
        assert result['body'] == expected, result
    assert server.calls == [p for pair in REDIRECTS.items() for p in pair] + [SECOND], server.calls
    print('Redirects, relative URLs, entities and both chapters passed')
    verify_fields(run, server, origin)
    return verify_moved(command, run, server, origin)


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    with TemporaryDirectory() as tmp:
        os.environ['KL_SOURCE_CACHE'] = tmp + '/private'
        os.environ['KL_SOURCE_SESSION'] = tmp + '/session'
        command = [str(parser.parse_args().worker.resolve()), tmp + '/state']
        with replay() as (server, origin):
            fields, expected = verify(command, server, origin)
        assert request(command, 'content', cached_read=True, **fields)['result'] == expected
        print('Offline chapter passed')
