"""Exercise cookie.* and java.getCookie across real worker requests."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from http.cookies import SimpleCookie
import json
from pathlib import Path
from tempfile import TemporaryDirectory

from source_replay import make_sources, request
from source_session_replay import Pages, replay, sources


class ReadingPages(Pages):
    def do_GET(self):
        if not self.path.startswith('/journey/'):
            return super().do_GET()
        step = self.path.split('/')[-1]
        needed, response = {
            'search': ({'step': 'search'}, {'items': [{'title': '海岛', 'url': 'book'}]}),
            'book': ({'step': 'book', 'edition': 'east'}, {'title': '海岛', 'toc': 'toc'}),
            'toc': ({'step': 'toc', 'edition': 'east'}, {'items': [{'title': '海风', 'url': 'read'}]}),
            'read': ({'step': 'read'}, {'body': '船到岸了。'}),
        }[step]
        cookies = SimpleCookie()
        cookies.load(self.headers.get('Cookie', ''))
        if {name: entry.value for name, entry in cookies.items()} != needed:
            self.send_error(412, 'Unexpected session state for ' + step)
            return
        data = json.dumps(response, ensure_ascii=False).encode()
        self.send_response(200)
        if step == 'search':
            self.send_header('Set-Cookie', 'edition=east; Path=/journey')
        self.send_header('Content-Type', 'application/json; charset=utf-8')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def verify_reading(call, origin):
    spec = make_sources(origin)[1]
    spec.update(bookSourceUrl=origin + '/journey', bookSourceName='连续搜读',
                searchUrl="@js:cookie.setCookie(source.key,'step=search'); source.key + '/search'")
    spec['ruleSearch']['name'] = (
        "$.title@js:if (java.getCookie(source.key,'edition') === 'east') "
        "cookie.replaceCookie(source.key, 'step=book'); result")
    spec['ruleBookInfo']['name'] = "$.title@js:cookie.setCookie(source.key,'step','toc'); result"
    spec['ruleToc']['chapterName'] = "$.title@js:cookie.setCookie(source.key,'step=read'); result"
    spec['ruleContent']['content'] = "$.body@js:cookie.removeCookie(source.key); result"
    source, = call('import', sources=spec)['files']
    book, = call('search', source=source, key='海岛', page=1)
    info = call('detail', source=source, url=book['bookUrl'])
    chapter, = call('toc', source=source, url=info['tocUrl'])
    fields = dict(source=source, url=chapter['url'])
    text = call('content', **fields)
    assert text['body'] == '船到岸了。', text
    assert call('content', cached_read=True, restart=True, **fields) == text
    print('Server verified each step from search to reading, then offline reopening passed')


def verify(call, origin):
    alpha, beta = sources(origin)
    other = dict(alpha, bookSourceName='same site', bookSourceUrl=origin + '/other')
    for spec in (alpha, beta, other):
        spec['ruleBookInfo'] = {
            'name': '$.title',
            'intro': """@js:(function(){
                const site = source.getKey(), action = baseUrl.split('/').pop();
                const secureUrl = site.replace('http:', 'https:');
                const page = JSON.parse(result).cookies;
                if (action === 'seed') cookie.setCookie(site, 'edition=two; token=abc==; layout=list');
                if (action === 'merge') cookie.replaceCookie(site, 'edition=three; sort=name');
                if (action === 'left' || action === 'right') cookie.replaceCookie(site, action+'=ok');
                if (action === 'named') cookie.setCookie(site, 'edition', 'four');
                if (action === 'erase') java.removeCookie(site, 'token');
                if (action === 'reset') cookie.setCookie(site, 'single=1');
                if (action === 'clear') cookie.removeCookie(site);
                if (action === 'invalid') cookie.setCookie(site, 'first=1; invalid=x\\r\\ny');
                if (action === 'protected') cookie.replaceCookie(site,'session=shadow');
                if (action === 'secure') cookie.replaceCookie(secureUrl,'tls=private');
                if (action === 'downgrade') cookie.replaceCookie(site,'tls=public');
                if (action === 'oversize') cookie.setCookie(site, 'large='+'x'.repeat(4097));
                const bridge = JSON.parse(java.ajax(site + '/bridge/read')).cookies;
                return JSON.stringify({page,bridge,header:cookie.getCookie(site),
                    named:cookie.getKey(site, 'token'), java:java.getCookie(site, 'edition'),
                    missing:cookie.getKey(site, 'none'), hidden:java.getCookie(site, 'session'),
                    book:cookie.getKey(site + '/book', 'only_books'),
                    sibling:cookie.getKey(site + '/sibling', 'only_books'),
                    server:java.getCookie(site,'bridge'),
                    secure:cookie.getKey(secureUrl, 'tls'),
                    foreign:cookie.getCookie('https://other.invalid/')});
            })()"""
        }
    a, b, c = call('import', sources=[alpha, beta, other])['files']

    def run(key, path, **opts):
        route = {a: 'alpha', b: 'beta', c: 'other'}[key]
        res = call('detail', source=key, url=f'{origin}/{route}/{path}', **opts)
        info = json.loads(res['intro'])
        assert not any(info[k] for k in ('foreign', 'missing', 'hidden', 'sibling')), info
        return info

    initial = {'edition': 'two', 'token': 'abc==', 'layout': 'list'}
    seeded = run(a, 'seed')
    assert seeded['named'] == 'abc==' and seeded['java'] == 'two', seeded
    assert seeded['bridge'] == initial and not seeded['page'], seeded
    saved = run(a, 'book')
    assert saved['page'] == saved['bridge'] == initial, saved
    assert dict(pair.split('=', 1) for pair in saved['header'].split('; ')) == initial, saved
    assert run(c, 'book')['page'] == {} and run(c, 'book')['header'] == ''
    assert run(a, 'book', restart=True)['header'] == ''
    assert run(b, 'seed')['bridge'] == initial
    disabled = run(b, 'book')
    assert not disabled['header'] and not disabled['page'] and not disabled['bridge'], disabled
    print('Cookie pairs, embedded equals, fresh workers, opt-out and source isolation passed')

    merged = {**initial, 'edition': 'three', 'sort': 'name'}
    assert run(a, 'merge')['bridge'] == merged
    assert run(a, 'named')['java'] == 'four'
    del merged['token']
    merged['edition'] = 'four'
    erased = run(a, 'erase')
    assert erased['bridge'] == merged and not erased['named'], erased
    assert run(a, 'invalid')['bridge'] == merged
    assert run(a, 'oversize')['bridge'] == merged
    with ThreadPoolExecutor(max_workers=2) as pool:
        list(pool.map(lambda action: run(a, action), ('left', 'right')))
    both = run(a, 'book')
    assert both['page'] == both['bridge'] == dict(merged, left='ok', right='ok'), both
    assert run(a, 'reset')['bridge'] == {'single': '1'}
    assert run(a, 'clear')['bridge'] == {}
    assert run(a, 'book')['page'] == {}
    print('Overwrite, merge, named update, removal and rejected malformed pairs passed')

    assert call('search', source=a, key='会话', page=1)
    after = run(a, 'book')
    assert after['book'] == 'alpha' and after['server'] == 'alpha', after
    assert after['page'] == {'session': 'alpha', 'only_books': 'alpha'}, after
    assert after['bridge'] == {'bridge': 'alpha'}, after
    assert 'session=' not in after['header'], after
    assert run(a, 'protected')['hidden'] == ''
    assert run(a, 'clear')['bridge'] == {}
    final = run(a, 'book')
    assert final['page']['session'] == 'alpha', final
    print('Server cookies, request paths, HttpOnly protection and transport isolation passed')
    for action in ('secure', 'downgrade', 'clear', 'book'):
        info = run(c, action)
        assert info['secure'] == 'private' and not info['header'], info
        assert not info['page'] and not info['bridge'], info
    print('HTTPS-only values stayed out of HTTP scripts and requests')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as tmp, replay(ReadingPages) as port:
        root = Path(tmp)

        def call(op, restart=False, **fields):
            session = root / ('restart' if restart else 'session')
            cmd = ['env', f'KL_SOURCE_SESSION={session}', str(args.worker.resolve()), str(root / 'library')]
            reply = request(cmd, op, **fields)
            assert reply['ok'], (op, reply)
            return reply['result']

        verify(call, f'http://127.0.0.1:{port}')
        verify_reading(call, f'http://127.0.0.1:{port}')
