"""Replay page login refresh, session isolation and failures on local servers."""
from argparse import ArgumentParser
from http.server import BaseHTTPRequestHandler
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from login_headers_replay import replay as two_origins
from source_replay import make_sources, request


class Pages(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        payload = self.rfile.read(int(self.headers.get('Content-Length', '0')))
        names = ('X-Session', 'X-Once', 'Authorization', 'Cookie', 'Content-Type', 'User-Agent')
        record = {k: self.headers.get_all(k, []) for k in names}
        record.update(path=self.path, method=self.command, payload=payload)
        self.server.calls.append(record)
        data = '{"body":"海上日出。"}'.encode()
        if self.path == '/helper':
            self.send_response(200)
            self.send_header('Set-Cookie', 'helper=script; Path=/; HttpOnly')
        elif self.path == '/next':
            self.send_response(200)
        elif len(self.server.calls) == 1:
            self.send_response(401)
            data = '{"body":"请登录。"}'.encode()
            self.send_header('Set-Cookie', 'page=first; Path=/; HttpOnly')
        elif self.path == '/limited':
            self.send_response(429)
            self.send_header('Retry-After', '60')
        elif self.path == '/redirect':
            self.send_response(302)
            self.send_header('Location', self.server.other + '/other')
        elif self.path == '/cached' and self.server.denied:
            self.send_response(401)
            data = '{"body":"登录失效。"}'.encode()
        else:
            self.send_response(200)
            self.send_header('Set-Cookie', 'page=second; Path=/; HttpOnly')
        self.send_header('Content-Type', 'application/json; charset=utf-8')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    do_POST = do_GET


def replay():
    return two_origins(Pages)


CHECK = """
    if (result.code() === 401) {
        if (result.cookie("page") !== null || cookie.getKey(baseUrl, "page"))
            throw Error("protected cookie");
        if (baseUrl.endsWith("/logout")) source.removeLoginHeader();
        else source.putLoginHeader({
            "x-session":"active", "x-once":"session", "user-agent":"reader", "Authorization":"Bearer demo"
        });
        if (baseUrl.endsWith("/cookies")) java.connect(source.key + "/helper");
        result = java.getStrResponse();
    }
    result
"""


def verify(command, server, origin):
    spec = make_sources(origin)[1]
    spec.update(bookSourceUrl=origin, loginCheckJs=CHECK,
                header=json.dumps({'X-Session': 'guest', 'X-Once': 'base', 'User-Agent': 'default'}))
    source, = request(command, 'import', sources=spec)['result']['files']
    expected = {'body': '海上日出。'}

    def load(path, options=None, error=None, address=origin):
        server.calls.clear()
        url = address + path
        if options:
            url += ',' + json.dumps(options, ensure_ascii=False)
        fields = dict(source=source, url=url)
        reply = request(command, 'content', refresh=True, **fields)
        if error:
            assert reply.get('errorCode') == error, (path, reply, server.calls)
        else:
            assert reply.get('result') == expected, (path, reply, server.calls)
        return fields

    options = {'method': 'POST', 'body': 'name=中文', 'charset': 'gbk', 'headers': {'X-ONCE': 'once'}}
    load('/login', options)
    first, retry = server.calls
    assert first['Authorization'] == [] and retry['Authorization'] == ['Bearer demo'], server.calls
    assert [r['X-Session'] for r in server.calls] == [['guest'], ['active']], server.calls
    assert [r['User-Agent'] for r in server.calls] == [['default'], ['reader']], server.calls
    for r in (first, retry):
        assert r['X-Once'] == ['once'] and r['method'] == 'POST', r
        assert r['payload'] == b'name=%D6%D0%CE%C4', r
        assert r['Content-Type'] == ['application/x-www-form-urlencoded; charset=utf-8'], r
    print('New login replaced defaults and preserved request overrides and encoded POST')

    load('/logout', {'method': 'POST', 'body': '{"key":1}', 'headers': {'cOntEnt-tYpE': 'application/json'}})
    assert [r['Authorization'] for r in server.calls] == [['Bearer demo'], []], server.calls
    assert [r['X-Session'] for r in server.calls] == [['active'], ['guest']], server.calls
    assert [r['X-Once'] for r in server.calls] == [['session'], ['base']], server.calls
    assert [r['User-Agent'] for r in server.calls] == [['reader'], ['default']], server.calls
    assert all(r['Content-Type'] == ['application/json'] and r['payload'] == b'{"key":1}' for r in server.calls)
    print('Logout restored source defaults without replaying stale values')

    for reuse in (True, False):
        spec.update(enabledCookieJar=reuse)
        assert request(command, 'import', sources=spec)['ok']
        load('/cookies')
        assert [r['path'] for r in server.calls] == ['/cookies', '/helper', '/cookies'], server.calls
        assert server.calls[1]['Cookie'] == [] and server.calls[2]['Cookie'] == ['page=first'], server.calls
        load('/next')
        assert server.calls[0]['Cookie'] == (['page=second'] if reuse else []), server.calls
    print('Page retry kept HttpOnly cookies isolated from script requests with and without reuse')

    load('/next', address=server.other)
    assert server.calls[0]['X-Session'] == ['guest'] and server.calls[0]['Authorization'] == [], server.calls
    load('/redirect', error='SOURCE_HTTP_FAILED')
    assert [r['path'] for r in server.calls] == ['/redirect', '/redirect'], server.calls
    print('Cross-origin redirect stopped before forwarding refreshed headers')

    server.denied = False
    fields = load('/cached')
    server.denied = True
    load('/cached', error='SOURCE_LOGIN_REQUIRED')
    assert len(server.calls) == 2, server.calls
    assert request(command, 'content', cached_read=True, **fields)['result'] == expected
    load('/limited', error='RATE_LIMITED')
    assert len(server.calls) == 2, server.calls
    load('/limited', error='RATE_LIMITED')
    assert not server.calls, server.calls
    print('Repeated login rejection stopped and Retry-After persisted across processes')
    return fields, expected


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    with TemporaryDirectory() as tmp:
        os.environ['KL_SOURCE_SESSION'] = tmp + '/session'
        os.environ['KL_SOURCE_CACHE'] = tmp + '/private'
        command = [str(parser.parse_args().worker.resolve()), tmp + '/state']
        with replay() as (server, origin):
            fields, expected = verify(command, server, origin)
        assert request(command, 'content', cached_read=True, **fields)['result'] == expected
        print('Offline reopening passed')
