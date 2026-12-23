"""A parseable range or fallback URL must not replace a complete offline book."""
from argparse import ArgumentParser
from contextlib import contextmanager
from http.server import ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import urlsplit

from catalog_updates_replay import run, seed_volumes
from source_replay import KEYWORD, ReplayHandler, make_sources, request


INCOMPLETE = 'SOURCE_PAGE_INCOMPLETE'
ARTICLE = '<article>原文结尾。</article>'
ROW = '<div class="chapter"><a class="title" href="second">第二章</a></div>'


class Pages(ReplayHandler):
    def do_GET(self):
        server = self.server
        path = urlsplit(self.path).path
        server.calls.append(path)
        server.ranges.append(self.headers.get('Range'))
        mode = server.faults.get(path)
        if isinstance(mode, list):
            mode = mode.pop(0) if mode else None
        if mode == 'disconnect':
            self.close_connection = True
            return
        if mode == 'limit':
            self.send_response(429)
            self.send_header('Retry-After', '6')
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        if path not in server.routes:
            self.send_error(404)
            return
        text = server.routes[path]
        if mode == 'prefix':
            text = ROW if 'toc' in path else '<article>残句。</article>'
        data = text.encode()
        last = len(data) - 1
        status = 206 if mode and mode != 'partial200' else 200
        self.send_response(status)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        if mode and mode != 'absent':
            field = {
                'whole': f'bytes 0-{last}/{len(data)}',
                'unknown': f'bytes 0-{last}/*',
                'suffix': f'bytes 1-{len(data)}/{len(data)+1}',
                'mismatch': 'bytes 0-99/100',
                'malformed': 'bad',
            }.get(mode, f'bytes 0-{last}/{len(data)+100}')
            self.send_header('Content-Range', field)
            if mode == 'duplicate':
                self.send_header('Content-Range', f'bytes 0-{last}/{len(data)}')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)


@contextmanager
def site():
    with ThreadingHTTPServer(('127.0.0.1', 0), Pages) as http:
        http.calls, http.ranges, http.routes, http.faults = [], [], {}, {}
        thread = Thread(target=http.serve_forever, daemon=True)
        thread.start()
        try:
            yield http, f'http://127.0.0.1:{http.server_port}'
        finally:
            http.shutdown()
            thread.join()


def verify(command, server, origin):
    def check(op, code=INCOMPLETE, **args):
        result = request(command, op, **args)
        assert not result['ok'] and result.get('errorCode') == code, (op, result)

    spec = make_sources(origin)[0]
    spec['ruleToc']['nextTocUrl'] = spec['ruleContent']['nextContentUrl'] = '@css:.next@href'
    source, = run(command, 'import', sources=spec)['files']
    server.routes.update({
        '/html/search': '<div class="result"><a class="name" href="book">灯塔</a></div>',
        '/html/toc': ROW.replace('second', 'first').replace('第二章', '第一章') +
                     '<a class="next" href="toc-2">下一页</a>',
        '/html/toc-2': ROW + ROW.replace('second', 'third').replace('第二章', '第三章'),
        '/html/first': '<article>原文开头。</article><a class="next" href="first_2">下一页</a>',
        '/html/first_2': ARTICLE,
        '/html/lookup': origin + '/html/second',
        '/html/fallback': '<article>临时提示</article>',
        '/html/second': ARTICLE,
        '/html/part': '完整段落',
    })
    server.faults['/html/search'] = 'partial'
    search = dict(source=source, key=KEYWORD, page=1)
    check('search', **search)
    diagnosis = run(command, 'test_source', source=source, key=KEYWORD)
    assert (diagnosis['passed'], diagnosis['failure']) == (0, INCOMPLETE), diagnosis
    summary = run(command, 'search_sources', **search)
    assert summary['incompleteResponses'] == summary['failed'] == 1, summary
    server.faults.clear()

    toc = dict(source=source, url=origin + '/html/toc')
    first = dict(source=source, url=origin + '/html/first', next=origin + '/html/second')
    server.faults['/html/first_2'] = 'prefix'
    check('content', cache_only=True, **first)
    assert run(command, 'content', cached_read=True, **first) == {'missing': True}
    server.faults.clear()
    rows = run(command, 'toc', **toc)
    body = run(command, 'content', **first)
    assert len(rows) == 3 and body['body'].split() == ['原文开头。', '原文结尾。'], (rows, body)
    for op, fields, path, expected in [
        ('toc', toc, '/html/toc-2', rows), ('content', first, '/html/first_2', body),
    ]:
        server.faults[path] = 'prefix'
        check(op, refresh=True, **fields)
        count = len(server.calls)
        assert run(command, op, **fields) == expected and len(server.calls) == count
        server.faults.clear()
    print('Incomplete search, first download and later-page refresh preserved offline state')

    second = dict(source=source, url=origin + '/html/second')
    for mode in ('absent', 'unknown', 'suffix', 'mismatch', 'duplicate', 'malformed', 'partial200'):
        server.faults['/html/second'] = mode
        check('content', refresh=True, **second)
    server.faults['/html/second'] = 'whole'
    final = run(command, 'content', refresh=True, **second)
    assert final == {'body': '原文结尾。'}, final
    server.faults['/html/second'] = 'partial'
    wanted = f'bytes=0-{len(ARTICLE.encode()) - 1}'
    address = second['url'] + ',{"headers":{"rAnGe":"' + wanted + '"}}'
    assert run(command, 'content', source=source, url=address, refresh=True) == final
    assert server.ranges[-1] == wanted
    server.faults.clear()
    print('Only full payloads or explicitly requested ranges accepted')

    dynamic = dict(source=source, url="@js:java.ajax('"+origin+"/html/lookup')||'"+origin+"/html/fallback'")
    assert run(command, 'content', **dynamic) == final
    server.faults['/html/lookup'] = 'disconnect'
    check('content', code='NETWORK_FAILED', refresh=True, **dynamic)
    assert '/html/fallback' not in server.calls
    server.faults.clear()
    spec['bookSourceUrl'] = origin + '/js-range'
    spec['bookSourceName'] = '正文回复范围'
    spec['ruleContent']['content'] = """@js:(function() {
        const part = baseUrl.replace('/second','/part');
        const text = java.ajax(part);
        const extra = java.connect(part, {Range:'bytes=0-11'});
        return (text || '临时提示') + ' ' + extra.body();
    })()"""
    script, = run(command, 'import', sources=spec)['files']
    js = dict(second, source=script)
    scripted = run(command, 'content', **js)
    assert scripted['body'].split() == ['完整段落'] * 2, scripted
    server.faults['/html/part'] = 'partial'
    check('content', refresh=True, **js)
    assert server.ranges[-2:] == [None, 'bytes=0-11']
    assert run(command, 'content', cached_read=True, **js) == scripted
    spec['ruleContent']['content'] = "@js:java.connect(baseUrl.replace('/second','/part'), {Range:'bytes=0-11'}).body()"
    run(command, 'import', sources=spec)
    assert run(command, 'content', refresh=True, **js)['body'] == '完整段落'
    assert server.ranges[-1] == 'bytes=0-11'
    print('Interrupted URL lookup, script fallback and intentional script range passed')

    server.faults.clear()
    server.routes['/html/first_2'] = '<article>更新后的结尾。</article>'
    fresh = run(command, 'content', refresh=True, **first)
    assert fresh['body'].split() == ['原文开头。', '更新后的结尾。'], fresh
    return toc, rows, [(first, fresh), (second, final), (dynamic, final), (js, {'body': '完整段落'})]


def offline(command, toc, rows, chapters):
    assert run(command, 'toc', **toc) == rows
    for fields, expected in chapters:
        assert run(command, 'content', cached_read=True, **fields) == expected
    print('Offline catalog and four chapter reads passed after retry')


def seed_partial_ui(command, server, origin):
    book = seed_volumes(command, server, origin)
    server.routes['/html/chapter-1'] = '<article>' + '海边的灯塔。<br>' * 240 + '原文结尾。</article>'
    # Complete the first load, then return parseable fragments on refresh.
    server.faults['/html/toc'] = [None, 'partial']
    server.faults['/html/chapter-1'] = [None, 'prefix']
    return book


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as state:
        cmd = [str(args.worker.resolve()), state]
        with site() as (server, origin):
            saved = verify(cmd, server, origin)
        offline(cmd, *saved)
