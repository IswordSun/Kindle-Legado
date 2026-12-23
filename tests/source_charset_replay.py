"""Check request bytes separately from the charset of each response."""
import argparse
from contextlib import contextmanager
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import quote, quote_plus

from source_replay import AUTHOR, BOOK, CHAPTERS, KEYWORD, ReplayHandler, make_sources, request


NAME = '混合编码回放'
QUERY = 'q=' + quote(KEYWORD, encoding='gbk')
FORM = 'application/x-www-form-urlencoded; charset=utf-8'


def html(text, meta=''):
    return f'<!doctype html><html><head>{meta}</head><body>{text}</body></html>'


class CharsetPages(ReplayHandler):
    def reply(self, content, mime, charset='utf-8'):
        if isinstance(content, (list, dict)):
            content = json.dumps(content, ensure_ascii=False)
        data = content if isinstance(content, bytes) else content.encode(charset)
        self.send_response(200)
        self.send_header('Content-Type', mime)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        self.server.calls.append(self.path)
        if self.path in self.server.overrides:
            return self.reply(*self.server.overrides[self.path])
        if self.path == '/json/search?' + QUERY:
            return self.reply(self.routes['/json/search'], 'application/json; charset="UTF-8"')
        if self.path == '/json/book':
            meta = ('<!-- charset=us-ascii --><script>var token="charset=big5"</script>'
                    '<META HTTP-EQUIV="Content-Type" CONTENT="text/html; charset=gb2312">')
            body = f'<h1>{BOOK}</h1><p>{AUTHOR}</p><a href="toc">目录</a>'
            return self.reply(html(body, meta), 'text/html', 'gbk')
        if self.path == '/json/toc':
            return self.reply(self.routes['/json/toc'], 'application/json; charset=GB2312', 'gbk')
        if self.path in ('/json/chapter-1', '/json/chapter-2'):
            index = int(self.path[-1]) - 1
            body = '<article>' + '<br>'.join(CHAPTERS[index][1].splitlines()) + '</article>'
            if index == 0:
                return self.reply(html(body, '<meta charset="gbk">'), 'text/html; charset=utf-8')
            return self.reply(html(body, '<meta charset="gb18030">'), 'text/html', 'gb18030')
        if self.path.startswith('/json/relative?'):
            return self.reply(self.routes['/json/search'], 'application/json')
        if self.path == '/json/extra':
            return self.reply(*self.server.extra)
        if self.path == '/json/check?' + QUERY:
            return self.reply('海风', 'text/plain; charset=utf-8')
        if self.path.startswith('/json/encoded?'):
            return self.reply('已编码', 'text/plain; charset=utf-8')
        if self.path == '/json/bytes':
            return self.reply(b'\xff\x00\x81\x01', 'application/octet-stream')
        self.send_error(400, 'unexpected query')

    def do_POST(self):
        body = self.rfile.read(int(self.headers['Content-Length']))
        self.server.calls.append((self.path, self.headers.get('Content-Type'), body))
        return self.reply('已收到', 'text/plain; charset=utf-8')


@contextmanager
def replay():
    with ThreadingHTTPServer(('127.0.0.1', 0), CharsetPages) as server:
        server.calls = []
        server.overrides = {}
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server, f'http://127.0.0.1:{server.server_port}'
        finally:
            server.shutdown()
            thread.join()


def source_rule(origin):
    spec = make_sources(origin)[1]
    spec['bookSourceName'] = NAME
    spec['searchUrl'] = origin + '/json/search?q={{key}},{"charset":"gbk","retry":0}'
    spec['ruleBookInfo'] = {'name': '@css:h1@text', 'author': '@css:p@text', 'tocUrl': '@css:a@href'}
    spec['ruleContent']['content'] = '@css:article@textNodes'
    return spec


def verify_mislabeled(command, server, origin):
    def run(op, **fields):
        reply = request(command, op, **fields)
        assert reply['ok'], (op, reply, server.calls[-2:])
        return reply['result']

    # Big5 bytes may also pass a GB18030 check. Prefer the document's
    # declaration over a generic guess.
    title = '燈塔上的風'
    body = f'<h1>{title}</h1><p>作者</p><a href="toc">目錄</a>'
    routes = CharsetPages.routes
    server.overrides = {
        '/json/search?' + QUERY: (routes['/json/search'], 'application/json; charset=utf-8', 'gbk'),
        '/json/book': (html(body, '<meta charset="big5">'), 'text/html; charset=utf-8', 'big5'),
        '/json/toc': (routes['/json/toc'], 'application/json; charset=gb2312', 'utf-8'),
        '/json/extra': (title, 'text/plain; charset=utf-8', 'big5'),
    }
    for i, (_, text) in enumerate(CHAPTERS, 1):
        article = '<article>' + '<br>'.join(text.splitlines()) + '</article>'
        if i == 1:
            # A long ASCII prefix must not hide the error later in the body.
            page = html('<!--' + 'x' * 9000 + '-->' + article, '<meta charset="gbk">')
            response = (page, 'text/html; charset=utf-8', 'gbk')
        else:
            response = (html(article, '<meta charset="gbk">'), 'text/html', 'utf-8')
        server.overrides[f'/json/chapter-{i}'] = response

    spec = source_rule(origin)
    spec['ruleBookInfo']['intro'] = """@js:(function() {
        const path = source.key+'/extra,'+JSON.stringify({charset:'big5'});
        return java.ajax(path)+'|'+java.connect(path).body();
    })()"""
    source, = run('import', sources=spec)['files']
    hit, = run('search', source=source, key=KEYWORD, page=1)
    assert (hit['name'], hit['author']) == (BOOK, AUTHOR), hit
    book = run('detail', source=source, url=hit['bookUrl'])
    assert (book['name'], book['author'], book['intro']) == (title, '作者', title+'|'+title), book
    toc = run('toc', source=source, url=book['tocUrl'])
    assert [item['name'] for item in toc] == [name for name, _ in CHAPTERS], toc
    offline = []
    for i, chapter in enumerate(toc):
        fields = dict(source=source, url=chapter['url'], next=toc[1-i]['url'])
        if i == 0:
            # Existing cached text is replaced on the user's explicit refresh.
            path = '/json/chapter-1'
            response = server.overrides[path]
            server.overrides[path] = (html('<article>旧缓存</article>'), 'text/html; charset=utf-8')
            assert run('content', **fields) == {'body': '旧缓存'}
            server.overrides[path] = response
            result = run('content', refresh=True, **fields)
        else:
            result = run('content', **fields)
        assert result == {'body': CHAPTERS[i][1]}, result
        offline.append((fields, result))
    assert server.calls == [
        '/json/search?' + QUERY, '/json/book', '/json/extra', '/json/extra',
        '/json/toc', '/json/chapter-1', '/json/chapter-1', '/json/chapter-2',
    ], server.calls
    print('Mislabeled search, Big5 detail, script responses, catalog and both chapters passed')
    return offline


def verify(command, server, origin):
    def run(op, **fields):
        reply = request(command, op, **fields)
        assert reply['ok'], (op, reply, server.calls[-2:])
        return reply['result']

    spec = source_rule(origin)
    source, = run('import', sources=spec)['files']
    hit, = run('search', source=source, key=KEYWORD, page=1)
    assert server.calls == ['/json/search?' + QUERY], server.calls
    assert (hit['name'], hit['author']) == (BOOK, AUTHOR), hit
    book = run('detail', source=source, url=hit['bookUrl'])
    assert (book['name'], book['author']) == (BOOK, AUTHOR), book
    toc = run('toc', source=source, url=book['tocUrl'])
    assert [item['name'] for item in toc] == [title for title, _ in CHAPTERS], toc
    for i, chapter in enumerate(toc):
        fields = dict(source=source, url=chapter['url'], next=toc[1-i]['url'])
        expected = {'body': CHAPTERS[i][1]}
        actual = run('content', **fields)
        assert actual == expected, actual
    print('GBK query, UTF-8 search results, GB2312 detail and catalog, both chapters passed')

    spec['searchUrl'] = '/json/relative?q={{key}}&raw=%C2%A9&x=✨,{"charset":"GBK","retry":0}'
    source, = run('import', sources=spec)['files']
    extra, = run('search', source=source, key=KEYWORD, page=1)
    assert extra['name'] == BOOK, extra
    assert server.calls[-1] == '/json/relative?' + QUERY + '&raw=%C2%A9&x=%3F', server.calls
    print('Unlabeled UTF-8, relative link, existing escapes and GBK substitution passed')

    spec['ruleBookInfo']['intro'] = """@js:(function() {
        const spec = (path, options) => source.key+path+','+JSON.stringify(options);
        const form = {method:'POST', charset:'GBK', body:'q=灯塔&title=试 读&token=a+b'};
        return [
            java.ajax(spec('/check?q=灯塔', {charset:'gbk'})),
            java.connect(spec('/submit', form)).body(),
            java.encodeURI('灯塔 试+&%', 'GB2312'),
            java.encodeURI('a +*~'),
            java.ajax(spec('/bytes', {type:'binary'})),
            java.ajax(spec('/encoded?q=' + java.encodeURI('漏', 'GBK') + '&name=灯塔', {charset:'GBK'}))
        ].join('|');
    })()"""
    source, = run('import', sources=spec)['files']
    info = run('detail', source=source, url=hit['bookUrl'])
    encoded = quote_plus('灯塔 试+&%', encoding='gbk')
    assert info['intro'] == f'海风|已收到|{encoded}|a+%2B*%7E|ff008101|已编码', (info, server.calls)
    form = QUERY + '&title=' + quote_plus('试 读', encoding='gbk') + '&token=a%2Bb'
    assert server.calls[-4:] == [
        '/json/check?' + QUERY, ('/json/submit', FORM, form.encode()), '/json/bytes',
        # GBK C2 A9 is also a valid UTF-8 byte pair for a different character.
        '/json/encoded?q=%C2%A9&name=' + quote(KEYWORD, encoding='gbk')
    ], server.calls
    print('Script GET, form bytes, Java URI encoding and binary response passed')

    spec['ruleBookInfo']['intro'] = """@js:(function() {
        function post(path, opts, headers) {
            const config = Object.assign({method:'POST', charset:'gbk'}, opts);
            return java.connect(source.key+path+','+JSON.stringify(config), headers).body();
        }
        return [
            post('/raw', {body:'试 读+'}, {'content-type':'text/plain'}),
            post('/inline', {body:'试 读+', headers:{'Content-Type':'text/plain'}}),
            post('/object', {body:{q:'灯塔'}}),
            post('/binary', {bodyBase64:'/wCBAQ=='})
        ].join('|');
    })()"""
    source, = run('import', sources=spec)['files']
    info = run('detail', source=source, url=hit['bookUrl'])
    assert info['intro'] == '|'.join(['已收到'] * 4), (info, server.calls)
    assert server.calls[-4:] == [
        ('/json/raw', 'text/plain', '试 读+'.encode()),
        ('/json/inline', 'text/plain', '试 读+'.encode()),
        ('/json/object', 'application/json; charset=UTF-8', '{"q":"灯塔"}'.encode()),
        ('/json/binary', None, b'\xff\x00\x81\x01')
    ], server.calls
    print('Explicit content types, JSON and raw bytes passed')

    # Unlabeled JSON is not HTML, even if a field contains a literal meta tag.
    payload = {'info': '<meta charset=gbk>', 'title': BOOK, 'writer': AUTHOR}
    spec['ruleBookInfo'] = {'name': '$.title', 'author': '$.writer'}
    source, = run('import', sources=spec)['files']
    cases = [
        (payload, 'application/json'),
        (payload, 'application/json; charset=gbk', 'utf-16'),
        (payload, 'application/json; charset=gbk', 'utf-8-sig'),
        (payload, 'application/json', 'gb18030'),
        (payload, 'application/json; charset=unknown-label', 'utf-8'),
    ]
    for response in cases:
        server.extra = response
        book = run('detail', source=source, url=origin + '/json/extra')
        assert (book['name'], book['author']) == (BOOK, AUTHOR), (response, book)

    spec['ruleBookInfo'] = {'name': '@css:h1@text'}
    source, = run('import', sources=spec)['files']
    name = '燈塔與海風'
    body = f'<h1>{name}</h1>'
    meta = '<!--<meta charset="gbk">--><script>let fake="<meta charset=gbk>"</script>'
    for response in [
        (html(body, meta + '<meta charset="Big5">'), 'text/html; charset=bad-label', 'big5'),
        ('<?xml version="1.0" encoding="big5"?>' + html(body), 'application/xhtml+xml', 'big5'),
        ('<?xml version="1.0" encoding="big5"?>' + html(body), 'application/xhtml+xml; charset=utf-8', 'big5'),
        (html(body), 'text/html; Charset = "Big5"', 'big5'),
    ]:
        server.extra = response
        book = run('detail', source=source, url=origin + '/json/extra')
        assert book['name'] == name, (response, book)
    # Both decoders can consume this input. The valid HTTP header still wins.
    server.extra = (html('<h1>海风</h1>', '<meta charset="gbk">'), 'text/html; charset=utf-8')
    assert run('detail', source=source, url=origin + '/json/extra')['name'] == '海风'
    # No lossless alternative. Keep the readable part in the original charset.
    server.extra = (b'<h1>' + '海风'.encode('gbk') + b'\x81</h1>', 'text/html; charset=gbk')
    assert run('detail', source=source, url=origin + '/json/extra')['name'] == '海风�'
    server.extra = (html('<h1>𠀀与海风</h1>'), 'text/html', 'gb18030')
    book = run('detail', source=source, url=origin + '/json/extra')
    assert book['name'] == '𠀀与海风', book
    # A legacy request charset is a fallback only for unlabeled non-UTF-8 bytes.
    spec['ruleBookInfo']['intro'] = """@js:java.ajax(source.key+'/extra,'+JSON.stringify({charset:'big5'}))"""
    source, = run('import', sources=spec)['files']
    server.extra = (name, 'text/plain', 'big5')
    book = run('detail', source=source, url=hit['bookUrl'])
    assert book['intro'] == name, book
    print('BOM, HTML/XML declarations, Big5, unlabeled JSON and fallback decoding passed')
    return fields, expected


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        command = [str(args.worker.resolve()), tmp]
        with replay() as (server, origin):
            fields, expected = verify(command, server, origin)
        assert request(command, 'content', cached_read=True, **fields)['result'] == expected
        command = [str(args.worker.resolve()), str(Path(tmp) / 'mislabeled')]
        with replay() as (server, origin):
            offline = verify_mislabeled(command, server, origin)
        for fields, expected in offline:
            assert request(command, 'content', cached_read=True, **fields)['result'] == expected
        print('Offline reopening passed')
