"""Exercise source login headers through independent worker invocations."""
from argparse import ArgumentParser
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread

from source_replay import make_sources, request


class Pages(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        keys = ('X-Reader', 'Authorization', 'Cookie')
        self.server.calls.append((self.path, *[self.headers.get_all(k, []) for k in keys]))
        if self.path in ('/go', '/outside'):
            address = '/book' if self.path == '/go' else self.server.other + '/leak'
            self.send_response(302)
            self.send_header('Location', address)
            self.end_headers()
            return
        pages = {
            '/source/search': {'items': [{'title': '岛', 'url': '/go'}]},
            '/book': {'title': '岛', 'toc': '/index'},
            '/index': {'items': [{'title': '第一章', 'url': '/read'}]},
            '/read': {'body': '船来了。'},
        }
        data = json.dumps(pages.get(self.path, {'body': '回放'}), ensure_ascii=False).encode()
        self.send_response(200)
        self.send_header('Content-Type', 'application/json; charset=utf-8')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)


@contextmanager
def replay(handler=Pages):
    with ThreadingHTTPServer(('127.0.0.1', 0), handler) as a, ThreadingHTTPServer(('127.0.0.1', 0), handler) as b:
        a.other_port = b.server_port
        a.other = f'http://127.0.0.1:{b.server_port}'
        a.calls = b.calls = []
        threads = [Thread(target=s.serve_forever, daemon=True) for s in (a, b)]
        for thread in threads:
            thread.start()
        try:
            yield a, f'http://127.0.0.1:{a.server_port}'
        finally:
            for server, thread in zip((a, b), threads):
                server.shutdown()
                thread.join()


def verify(command, server, origin, session=None):
    def run(op, **args):
        reply = request(command, op, **args)
        assert reply['ok'], (op, reply, server.calls)
        return reply['result']

    def calls(*expected):
        assert server.calls == list(expected), server.calls
        server.calls.clear()

    def logged(path, field='a'):
        return path, [field], ['Bearer sample'], ['reader=demo']

    def anonymous(path):
        return path, [], [], []

    spec = make_sources(origin)[1]
    spec.update(bookSourceUrl=origin + '/source', header='{"X-Reader":"base"}', searchUrl='''@js:
        source.putLoginHeader(JSON.stringify({"X-Reader":"a","Authorization":"Bearer sample","Cookie":"reader=demo"}));
        var fields = source.getLoginHeaderMap();
        if (!fields.containsKey('Cookie') || fields.get('X-Reader') !== 'a' ||
            JSON.parse(source.getLoginHeader()).Authorization !== 'Bearer sample') throw Error('login fields');
        source.key + '/search'
    ''')
    source, = run('import', sources=spec)['files']
    book, = run('search', source=source, key='岛', page=1)
    info = run('detail', source=source, url=book['bookUrl'])
    chapter, = run('toc', source=source, url=info['tocUrl'])
    fields = dict(source=source, url=chapter['url'])
    text = run('content', **fields)
    assert text['body'] == '船来了。', text
    calls(*map(logged, ['/source/search', '/go', '/book', '/index', '/read']))
    print('Login from search through same-origin redirect, TOC and chapter passed')
    if session is not None:
        stored, = session.glob('login-*.json')
        assert not (stored.stat().st_mode & 0o077 or session.stat().st_mode & 0o077)
        fresh = ['env', f'KL_SOURCE_SESSION={session.parent / "fresh"}', *command]
        assert request(fresh, 'content', source=source, url=origin + '/fresh')['ok']
        calls(('/fresh', ['base'], [], []))
        print('Private storage and fresh app session passed')

    def probe(path, script='result', source_url='/source', address=None):
        variant = dict(spec, header='', bookSourceUrl=origin + source_url,
                       ruleContent={'content': '$.body@js:' + script})
        key, = run('import', sources=variant)['files']
        return run('content', source=key, url=address or origin + path, refresh=True)['body']

    assert probe('/different', 'source.getLoginHeader() == null ? result : "wrong"', '/second') == '回放'
    assert probe('/external', address=server.other + '/external') == '回放'
    rewritten = origin + '/placeholder,' + json.dumps({'js': f'"{server.other}/rewritten"'})
    assert probe('/rewritten', address=rewritten) == '回放'
    calls(anonymous('/different'), anonymous('/external'), anonymous('/rewritten'))
    assert probe('/options', address=origin + '/options,{"headers":{"x-reader":"once"}}') == '回放'
    calls(logged('/options', 'once'))
    print('Same server with different sources, other ports and request overrides passed')

    assert probe('/script', f'''
        java.ajax("{origin}/ajax");
        java.get("{origin}/api", {{"X-Reader":"script"}});
        java.ajax("{server.other}/other");
        java.connect("{origin}/outside");
        result
    ''') == '回放'
    calls(logged('/script'), logged('/ajax'), logged('/api', 'script'), anonymous('/other'), logged('/outside'))
    blocked = request(command, 'content', source=source, url=origin + '/outside', refresh=True)
    assert not blocked['ok'], blocked
    calls(logged('/outside'))
    print('Script requests and cross-origin redirect protection passed')

    assert probe('/change', r'''
        var before = source.getLoginHeader();
        if (source.putLoginHeader({"X-Reader":"a\r\nb"}) || source.putLoginHeader({"Host":"bad"}) ||
            source.putLoginHeader("x".repeat(17000)) || source.getLoginHeader() !== before)
            throw Error('invalid update');
        source.putLoginInfoMap({nickname:'reader'});
        source.removeLoginHeader();
        if (JSON.parse(source.getLoginInfo()).nickname !== 'reader' ||
            source.getLoginInfoMap().get('nickname') !== 'reader' || source.getLoginHeaderMap() != null)
            throw Error('login form changed');
        source.putLoginHeader({"X-Reader":"b"});
        source.removeLoginInfo();
        if (source.getLoginInfo() != null || source.getLoginHeaderMap().get("X-Reader") !== 'b')
            throw Error('header changed');
        result
    ''') == '回放'
    assert probe('/rotate', '''
        source.putLoginHeader("opaque");
        source.getLoginHeader() === "opaque" && source.getLoginHeaderMap() == null ? result : "wrong"
    ''') == '回放'
    assert probe('/clear', 'source.removeLoginHeader(); result') == '回放'
    assert probe('/after', 'source.getLoginHeader() == null ? result : "wrong"') == '回放'
    calls(logged('/change'), ('/rotate', ['b'], [], []), anonymous('/clear'), anonymous('/after'))
    if session is not None:
        assert not list(session.glob('login-*.json'))
    print('Invalid updates, rotation, opaque strings, independent form fields and logout passed')
    return fields, text


def verify_title_image(command):
    from source_chapter_art_replay import ART_B64, art_server, art_source

    with art_server() as site, art_server() as cdn:
        server, origin = site
        other, remote = cdn
        spec = art_source(origin)
        spec['header'] = '@js:source.putLoginHeader({"X-Title-Fixture":"login"}); "{}"'
        source, = request(command, 'import', sources=spec)['result']['files']
        for target in (origin, remote):
            server.routes['/art/title'] = f'<h2>{target}/art/heading.png</h2><article>正文。</article>'
            result = request(command, 'content', source=source, url=origin + '/art/title', refresh=True)
            assert result['result']['chapterTitleImageBase64'] == ART_B64
        assert [row[2] for row in server.requests] == ['login'], server.requests
        assert [row[2] for row in other.requests] == [None], other.requests
        print('Same-origin and CDN title images passed')


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    with TemporaryDirectory() as tmp:
        os.environ['KL_SOURCE_CACHE'] = tmp + '/private'
        os.environ['KL_SOURCE_SESSION'] = tmp + '/session'
        command = [str(parser.parse_args().worker.resolve()), tmp + '/state']
        with replay() as (server, origin):
            fields, expected = verify(command, server, origin, Path(tmp) / 'session')
        assert request(command, 'content', cached_read=True, **fields)['result'] == expected
        print('Offline chapter after logout passed')
        verify_title_image(command)
