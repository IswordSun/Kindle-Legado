"""Check request-building helpers against exact local routes and an offline reopen."""
from argparse import ArgumentParser
import base64
import hashlib
import hmac
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
from urllib.parse import quote

from link_resolution_replay import site as replay
from source_replay import BOOK, KEYWORD, make_sources, request


def source_rule(origin, text):
    spec = make_sources(origin)[1]
    spec['searchUrl'] = """@js:(function() {
        var id = java.randomUUID();
        if (!/^[a-f0-9]{8}-[a-f0-9]{4}-4[a-f0-9]{3}-[89ab][a-f0-9]{3}-[a-f0-9]{12}$/.test(id)
                || id === java.randomUUID()) throw Error('request ID');
        return source.key + '/find?q=' + java.digestHex(key, 'SHA-1');
    })()"""
    spec['ruleSearch']['bookUrl'] = '$.url@js:java.toURL(source.key + result).searchParams.get("mediaurl")'
    spec['ruleBookInfo']['tocUrl'] = """$.toc@js:
        java.toURL(result, baseUrl).pathname + '?tag=' + java.HMacHex('目录', 'HmacMD5', '回放')"""
    spec['ruleToc']['chapterUrl'] = """$.url@js:
        java.toURL(baseUrl).origin + result + '?tag=' +
            encodeURIComponent(java.HMacBase64(result, 'HmacSHA256', '回放'))"""
    checksum = hashlib.sha256(text.encode()).hexdigest()
    spec['ruleContent']['content'] = f"""$.body@js:
        if (java.digestHex(result, 'SHA-256') !== '{checksum}') throw Error('body digest');
        result"""
    return spec


def verify(command, server, origin):
    def run(op, **fields):
        response = request(command, op, **fields)
        assert response['ok'], (op, response, server.calls)
        return response['result']

    text = '海边的灯塔。'
    spec = source_rule(origin, text)
    find = '/json/find?q=' + hashlib.sha1(KEYWORD.encode()).hexdigest()
    detail = '/shelf/book?edition=a%2Bb&part=1'
    toc = '/list?tag=' + hmac.new('回放'.encode(), '目录'.encode(), 'md5').hexdigest()
    tag = hmac.digest('回放'.encode(), b'/read', 'sha256')
    chapter = '/read?tag=' + quote(base64.b64encode(tag), safe='')
    server.routes = {
        find: {'items': [{'title': BOOK, 'url': '?mediaurl=/wrong&mediaurl=' + quote(detail, safe='')}]},
        detail: {'title': BOOK, 'toc': '../list'},
        toc: {'items': [{'title': '第一章', 'url': '/read'}]},
        chapter: {'body': text},
    }
    source, = run('import', sources=spec)['files']
    hit, = run('search', source=source, key=KEYWORD, page=1)
    book = run('detail', source=source, url=hit['bookUrl'])
    item, = run('toc', source=source, url=book['tocUrl'])
    fields = dict(source=source, url=item['url'])
    expected = {'body': text}
    assert run('content', **fields) == expected
    assert server.calls == [find, detail, toc, chapter], server.calls
    print('UUID, nested link and exact search, detail, TOC and chapter requests passed')

    server.routes[chapter] = {'body': '损坏'}
    failed = request(command, 'content', refresh=True, **fields)
    assert failed.get('errorCode') == 'SOURCE_SCRIPT_FAILED', failed
    assert run('content', cached_read=True, **fields) == expected
    print('Digest mismatch preserved the previous chapter')

    spec['ruleBookInfo']['intro'] = """@js:(function() {
        var u = java.toURL('../page?k=甲+乙%2B%3D&empty=&skip&__proto__=ok#end', baseUrl);
        var p = u.searchParams;
        return JSON.stringify([u.host, u.origin, u.pathname, p.get('k'), p.get('empty'),
            p.containsKey('skip'), p.get('__proto__'), p.get('absent') === null,
            java.toURL(u.origin).searchParams === null, java.HMacBase64('文', 'HMAC-SHA1', '键'),
            java.digestBase64Str('', 'sha512')]);
    })()"""
    run('import', sources=spec)
    actual = json.loads(run('detail', source=source, url=origin + detail)['intro'])
    assert actual == [
        '127.0.0.1', origin, '/page', '甲 乙+=', '', False, 'ok', True, True,
        base64.b64encode(hmac.digest('键'.encode(), '文'.encode(), 'sha1')).decode(),
        base64.b64encode(hashlib.sha512(b'').digest()).decode(),
    ], actual
    print('Relative paths, decoded values, map keys, nulls, HMAC-SHA1 and SHA-512 passed')

    # Exercise both lazy loaders in one script, including a saved function reference.
    algorithms = ['md5', 'sha1', 'sha224', 'sha256', 'sha384', 'sha512']
    spec['ruleBookInfo']['intro'] = """@js:(function() {
        var hex = java.digestHex, data = java.base64Decode(java.base64Encode('灯🌊'));
        var key = '长'.repeat(50);
        return JSON.stringify(['md5','sha1','sha224','sha256','sha384','sha512'].map(function(name) {
            return [hex(data, name), java.HMacHex(data, 'Hmac' + name, key)];
        }));
    })()"""
    run('import', sources=spec)
    actual = json.loads(run('detail', source=source, url=origin + detail)['intro'])
    data, key = '灯🌊'.encode(), ('长' * 50).encode()
    assert actual == [[hashlib.new(name, data).hexdigest(), hmac.new(key, data, name).hexdigest()]
                      for name in algorithms], actual
    print('All six digest and HMAC families passed with UTF-8 data and long keys')

    for expression in ('java.toURL("missing-base")', 'java.digestHex("x", "unknown")',
                       'java.HMacHex("x", "unknown", "test")'):
        spec['searchUrl'] = '@js:' + expression + '; source.key + "/unexpected"'
        run('import', sources=spec)
        count = len(server.calls)
        error = request(command, 'search', source=source, key=KEYWORD, page=1)
        assert error.get('errorCode') == 'SOURCE_SCRIPT_FAILED', error
        assert len(server.calls) == count, server.calls
    print('Invalid URL and unknown algorithms stopped before network access')
    return fields, expected


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        os.environ['KL_SOURCE_CACHE'] = tmp + '/private'
        os.environ['KL_SOURCE_SESSION'] = tmp + '/session'
        command = [str(args.worker.resolve()), tmp]
        with replay() as (server, origin):
            fields, expected = verify(command, server, origin)
        assert request(command, 'content', cached_read=True, **fields)['result'] == expected
        print('Offline reopening passed')
