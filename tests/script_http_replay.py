"""Check response-aware JavaScript book sources against a local HTTP server."""
import argparse
from contextlib import contextmanager
from http.server import ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread
from time import sleep

from source_replay import BOOK, KEYWORD, ReplayHandler, make_sources, request


class HttpPages(ReplayHandler):
    def reply(self, code, body='', headers=()):
        payload = body.encode('utf-8')
        self.send_response(code)
        for name, value in headers:
            self.send_header(name, value)
        self.send_header('Content-Type', 'text/plain; charset=utf-8')
        self.send_header('Content-Length', str(len(payload)))
        self.end_headers()
        if self.command != 'HEAD':
            self.wfile.write(payload)

    def do_CONNECT(self):
        self.server.methods.append('CONNECT')
        self.reply(405)

    def do_GET(self):
        self.server.methods.append('GET ' + self.path)
        if self.path == '/json/probe':
            self.close_connection = True
            return
        if self.path == '/json/start':
            if self.headers.get('X-Mode') != 'lookup':
                return self.reply(400)
            return self.reply(302, headers=[('Location', '/json/landed?edition=1')])
        if self.path == '/json/landed?edition=1':
            return self.reply(200, '抵达')
        if self.path == '/json/byline':
            if self.headers.get('X-Mode') != 'author':
                return self.reply(400)
            return self.reply(200, '海岛客', [('X-Editor', 'L'), ('X-Editor', 'M')])
        if self.path == '/json/part':
            if self.server.limited:
                return self.reply(429, '稍后再试', [('Retry-After', '60')])
            if self.server.mode == 'oversized':
                return self.reply(200, 'x' * (4 * 1024 * 1024 + 1))
            if self.server.mode == 'truncated':
                self.send_response(200)
                self.send_header('Content-Length', '50')
                self.end_headers()
                self.wfile.write(b'half')
                self.close_connection = True
                return
            if self.server.mode == 'interrupted':
                self.close_connection = True
                return
            return self.reply(200, '海风吹过。')
        if self.path == '/json/chapter-1' and self.server.mode:
            return self.reply(200, '{"mode":"' + self.server.mode + '"}',
                              [('X-Mode', self.server.mode)])
        if self.path == '/json/slow':
            sleep(.4)
            self.close_connection = True
            return
        if self.path == '/json/missing':
            return self.reply(404, '缺页')
        if self.path == '/json/end':
            return self.reply(200, '船靠岸了。')
        super().do_GET()

    def do_HEAD(self):
        self.server.methods.append('HEAD ' + self.path)
        if self.path == '/json/check' and self.headers.get('X-Mode') == 'catalog':
            if self.server.mode == 'toc_interrupted':
                self.close_connection = True
                return
            return self.reply(200, headers=[('X-Shelf', 'east')])
        self.reply(400)

    def do_POST(self):
        self.server.methods.append('POST ' + self.path)
        body = self.rfile.read(int(self.headers.get('Content-Length', '0')))
        if self.path == '/json/edition' and body == b'id=7' and self.headers.get('X-Mode') == 'book':
            return self.reply(201, '海岛版', [
                ('Set-Cookie', 'edition=first; Path=/'),
                ('Set-Cookie', 'private=hidden; Path=/; HttpOnly'),
                ('X-Volume', '7')])
        self.reply(400)


@contextmanager
def replay():
    with ThreadingHTTPServer(('127.0.0.1', 0), HttpPages) as server:
        server.methods = []
        server.limited = False
        server.mode = ''
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server, f'http://127.0.0.1:{server.server_port}'
        finally:
            server.shutdown()
            thread.join()


def verify(command, server, origin):
    def run(op, **kw):
        reply = request(command, op, **kw)
        assert reply['ok'], (op, reply, server.methods)
        return reply['result']

    spec = make_sources(origin)[1]
    spec['searchUrl'] = """@js:(function() {
        const r = java.connect(source.key+'/start', '{"X-Mode":"lookup"}');
        const target = r.raw().request().url().toString();
        const probe = java.connect(source.key+'/probe');
        if (probe.code() !== 0 || probe.isSuccessful() || probe.body() !== '') return '';
        if (java.connect('data:text/plain;base64,b2s=').body() !== 'ok') return '';
        if (!r.isSuccessful() || target !== r.url() || r.body() !== '抵达') return '';
        return target.split('/landed')[0]+'/search?q='+encodeURIComponent(key)+'&page=1';
    })()"""
    spec['ruleSearch']['author'] = """@js:(function() {
        const r = java.get(source.key+'/byline', {'X-Mode':'author'});
        return [r.body(),r.statusCode(),r.headers().get('x-editor'),
            r.headers().values('X-Editor').join(''),r.header('missing')].join('|');
    })()"""
    spec['ruleBookInfo']['intro'] = """@js:(function() {
        const r = java.post(source.key+'/edition', 'id=7', '{"X-Mode":"book"}');
        java.put('scope','详情');
        return [r.body(), r.header('x-volume'), r.code(), r.statusMessage(), r.cookie('edition'),
            r.cookies().get('private'), r.headers().values('set-cookie').length, java.get('scope')].join('|');
    })()"""
    # Existing rules can return the whole HTTP result as a plain text field.
    spec['ruleBookInfo']['author'] = "@js:java.get(source.key+'/byline', {'X-Mode':'author'})"
    spec['ruleToc']['chapterName'] = """$.title@js:(function() {
        const r = java.head(source.key+'/check', {'X-Mode':'catalog'});
        const p = java.connect(source.key+'/edition,' + JSON.stringify({
            method:'POST',body:'id=7',headers:{'X-Mode':'book'}}));
        return r.header('X-SHELF')==='east' && r.body()==='' && p.code()===201
            ? result+' '+p.body() : '失败';
    })()"""
    spec['ruleContent']['content'] = r"""@js:(function(){
        try {
            const mode = JSON.parse(result).mode;
            if (mode === 'timeout') {
                java.connect(source.key+'/slow',null,40);
                return '超时后的备用文本';
            }
            if (mode === 'browser') {
                java.connect(source.key+'/browser,' + JSON.stringify({['web'+'View']: true}));
                return '浏览器备用文本';
            }
            const parts = java.ajaxAll(['part','missing','end'].map(p=>source.key+'/'+p));
            if (parts.length!==3 || parts[1].code()!==404 || parts[1].isSuccessful()
                || parts[1].message()!=='Not Found' || parts[2].callTime()<0) return '失败';
            return parts.filter(p=>p.isSuccessful()).map(p=>p.body()).join('\n');
        } catch (e) {return '备用文本';}
    })()"""
    source, = run('import', sources=spec)['files']
    hit, = run('search', source=source, key=KEYWORD, page=1)
    assert hit['name'] == BOOK and hit['author'] == '海岛客|200|M|LM|', hit
    assert server.methods[:2] == ['GET /json/start', 'GET /json/landed?edition=1'], server.methods
    info = run('detail', source=source, url=hit['bookUrl'])
    assert info['intro'] == '海岛版|7|201|Created|first||1|详情', info
    assert info['author'] == '海岛客', info
    toc = run('toc', source=source, url=info['tocUrl'])
    assert len(toc) == 2 and all(row['name'].endswith(' 海岛版') for row in toc), toc
    print('Final URL, GET, HEAD, POST, request headers, response fields and protected cookies passed')
    server.mode = 'toc_interrupted'
    failed = request(command, 'toc', source=source, url=info['tocUrl'], refresh=True)
    assert failed.get('errorCode') == 'NETWORK_FAILED', failed
    count = len(server.methods)
    assert run('toc', source=source, url=info['tocUrl']) == toc
    assert len(server.methods) == count
    server.mode = ''
    print('Interrupted HEAD preserved the complete cached catalog')
    fields = dict(source=source, url=toc[0]['url'], next=toc[1]['url'])
    expected = run('content', **fields)
    assert expected == {'body': '海风吹过。\n船靠岸了。'}, expected
    for mode, code in [('browser', 'WEBVIEW_REQUIRED'), ('timeout', 'NETWORK_FAILED'),
                       ('interrupted', 'NETWORK_FAILED'), ('truncated', 'NETWORK_FAILED'),
                       ('oversized', 'SOURCE_PAGE_TOO_LARGE')]:
        server.mode = mode
        failed = request(command, 'content', refresh=True, **fields)
        assert failed.get('errorCode') == code, (mode, failed)
        assert run('content', cached_read=True, **fields) == expected
    assert 'GET /json/browser' not in server.methods
    server.mode = ''
    print('WebView, timeout, interrupted or oversized responses preserved the complete chapter')
    server.limited = True
    count = len(server.methods)
    blocked = request(command, 'content', refresh=True, **fields)
    assert blocked.get('errorCode') == 'RATE_LIMITED', blocked
    assert server.methods[count:] == ['GET /json/chapter-1', 'GET /json/part'], server.methods[count:]
    assert run('content', cached_read=True, **fields) == expected
    print('Ordered ajaxAll, 404 status, 429 early stop and cached chapter preservation passed')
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
        print('Offline reopening passed')
