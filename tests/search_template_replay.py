"""Check search substitutions against the bytes sent to a loopback book source."""
from argparse import ArgumentParser
from contextlib import contextmanager
from http.server import ThreadingHTTPServer
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import parse_qsl, urlsplit

from source_replay import AUTHOR, BOOK, CHAPTERS, ReplayHandler, make_routes, make_sources, request


class Pages(ReplayHandler):
    routes = make_routes()
    routes['/Search/Index'] = {'items': [
        {'title': BOOK, 'writer': AUTHOR, 'url': '/json/book?searchKey=anchor'}]}
    routes['/json/book']['toc'] = 'toc?searchPage=all'
    for i, row in enumerate(routes['/json/toc']['items'], 1):
        row['url'] += f'?searchKey={i}'

    def do_GET(self):
        self.server.calls.append(self.path)
        self.server.records.append((self.command, self.path, self.rfile.read(
            int(self.headers.get('Content-Length', '0'))), self.headers.get('X-Label')))
        if urlsplit(self.path).path != '/Search/Index':
            self.path = urlsplit(self.path).path
        super().do_GET()

    do_POST = do_GET


@contextmanager
def replay():
    with ThreadingHTTPServer(('127.0.0.1', 0), Pages) as server:
        server.calls = []
        server.records = []
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server, f'http://127.0.0.1:{server.server_port}'
        finally:
            server.shutdown()
            thread.join()


def source_rule(origin):
    spec = make_sources(origin)[1]
    spec.update(bookSourceName='搜索参数回放',
                searchUrl=origin + '/Search/Index?searchType=All&searchKey={{key}}&searchPage={{page}}')
    return spec


def verify_upgrade(previous, current, server, origin):
    # Use the same persisted state in two independent worker processes.
    spec = source_rule(origin)
    spec['bookSourceUrl'] = origin + '/upgrade'
    source, = request(previous, 'import', sources=spec)['result']['files']
    fields = dict(source=source, key='9876', page=1)
    expected = '/Search/Index?searchType=All&searchKey=9876&searchPage=1'
    start = len(server.calls)
    assert request(current, 'search', **fields)['ok']
    assert server.calls[start:] == [expected], server.calls[start:]
    assert request(current, 'import', sources=spec)['result']['files'] == [source]
    assert request(current, 'search', **fields)['ok']
    assert server.calls[start:] == [expected, expected], server.calls[start:]
    print('Search after upgrading matched a clean re-import of the same source')


def verify_templates(run, server, origin):
    # These characters are data, including anything that looks like rule syntax.
    term = '灯塔 C++ & #?= "引号" \\%2F {page} {{key}} searchKey searchPage <a,b>'

    def search(template, key=term, page=2, *, legacy=False, **fields):
        spec = source_rule(origin)
        spec.update(fields, bookSourceUrl=origin + f'/template-{len(server.records)}')
        spec.pop('searchUrl')
        spec['ruleSearchUrl' if legacy else 'searchUrl'] = origin + '/Search/Index' + template
        filename, = run('import', sources=spec)['files']
        start = len(server.records)
        hit, = run('search', source=filename, key=key, page=page)
        assert hit['name'] == BOOK
        call, = server.records[start:]
        return call

    def query(template, *args, encoding='utf-8', **kwargs):
        method, path, raw, label = search(template, *args, **kwargs)
        assert (method, raw, label) == ('GET', b'', None)
        return parse_qsl(urlsplit(path).query, encoding=encoding, keep_blank_values=True)

    for page in (1, 2, 3):
        pairs = query('?searchKey={{ key }}&searchPage={{page}}&searchKeyword=keep'
                      '&route=<index,more-{{page}}>&other={{page - 1}}', page=page)
        assert pairs == [('searchKey', term), ('searchPage', str(page)), ('searchKeyword', 'keep'),
                         ('route', 'index' if page == 1 else f'more-{page}'),
                         ('other', str(page - 1))], pairs

    method, path, _, label = search(
        '?searchKey=searchKey&searchPage=searchPage@Header:{"X-Label":"legacy"}', legacy=True)
    assert (method, label) == ('GET', 'legacy')
    assert parse_qsl(urlsplit(path).query) == [('searchKey', term), ('searchPage', '2')]
    assert query('?{{key}}={{key}}&{{page}}={{page}}') == [
        ('searchKey', term), ('searchPage', '2')]
    assert query('?q={key}&p={page}') == [('q', term), ('p', '2')]
    assert query('?q={{key}}&token=a%2Fb,{"charset":"GBK"}', encoding='gbk') == [
        ('q', term), ('token', 'a/b')]
    assert query('?q={{key.toUpperCase()}}&p={{page + 1}}', 'abc') == [('q', 'ABC'), ('p', '3')]
    assert query('?q=one,{{key}}&p={{page}}') == [('q', 'one,' + term), ('p', '2')]
    print('GET, legacy, GBK, JavaScript and pagination passed')

    def post(body, *, key=term, **options):
        method, _, raw, label = search(',' + json.dumps(dict(method='POST', body=body, **options)), key)
        assert (method, label) == ('POST', None)
        return raw.decode()

    form = 'searchKey={{key}}&searchPage={{page}}&fixed=a%2Fb'
    pairs = [('searchKey', term), ('searchPage', '2'), ('fixed', 'a/b')]
    assert parse_qsl(post(form)) == pairs
    assert parse_qsl(post(form, headers={'Content-Type': 'application/x-www-form-urlencoded'})) == pairs
    assert parse_qsl(post('q={{key}}', key='%2F')) == [('q', '%2F')]
    assert parse_qsl(post('q={{key}}', charset='gbk'), encoding='gbk') == [('q', term)]
    assert json.loads(post({'searchKey': '{{key}}', 'searchPage': '{{page}}'})) == {
        'searchKey': term, 'searchPage': '2'}
    assert json.loads(post(' {"searchKey":"{{key}}","searchPage":{{page}}} ',
                           headers={'Content-Type': 'application/json'})) == {
        'searchKey': term, 'searchPage': 2}
    method, _, raw, label = search(
        ',{"method":"POST","body":{"keyword":{{key}},"page_index":{{page}},"page_size":20},'
        '"headers":{"X-Label":"searchKey={{page}}"}}')
    assert (method, label) == ('POST', 'searchKey=2')
    assert json.loads(raw) == {'keyword': term, 'page_index': 2, 'page_size': 20}, raw
    print('Form, explicit media type, quoted and bare JSON fields passed')


def verify(command, server, origin):
    def run(op, **fields):
        reply = request(command, op, **fields)
        assert reply['ok'], (op, reply)
        return reply['result']

    source, = run('import', sources=source_rule(origin))['files']
    hit, = run('search', source=source, key='9876', page=1)
    book = run('detail', source=source, url=hit['bookUrl'])
    fields = dict(source=source, book_url=hit['bookUrl'])
    rows = run('toc', url=book['tocUrl'], **fields)
    assert (hit['name'], hit['author']) == (BOOK, AUTHOR), hit
    assert [row['name'] for row in rows] == [name for name, _ in CHAPTERS], rows
    for row, (_, expected) in zip(rows, CHAPTERS):
        read = dict(fields, url=row['url'])
        result = run('content', **read)
        assert result['body'] == expected, result
    assert server.calls == [
        '/Search/Index?searchType=All&searchKey=9876&searchPage=1',
        '/json/book?searchKey=anchor', '/json/toc?searchPage=all',
        '/json/chapter-1?searchKey=1', '/json/chapter-2?searchKey=2',
    ], server.calls
    print('Search, book, catalog and both chapter request parameters passed')
    verify_templates(run, server, origin)
    return read, result


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    parser.add_argument('--previous-worker', type=Path, help='Also check a source imported by this version')
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        os.environ['KL_SOURCE_CACHE'] = tmp + '/private'
        os.environ['KL_SOURCE_SESSION'] = tmp + '/session'
        command = [str(args.worker.resolve()), tmp + '/state']
        with replay() as (server, origin):
            fields, expected = verify(command, server, origin)
            if args.previous_worker:
                previous = [str(args.previous_worker.resolve()), command[1]]
                verify_upgrade(previous, command, server, origin)
        assert request(command, 'content', cached_read=True, **fields)['result'] == expected
        print('Offline chapter passed')
