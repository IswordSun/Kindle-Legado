"""Replay synthetic AES book rules, including raw signed bytes and offline reads."""
import argparse
import json
from contextlib import contextmanager
from http.server import ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread

from source_replay import AUTHOR, BOOK, CHAPTERS, KEYWORD, ReplayHandler, make_sources, request


# Fixed OpenSSL enc vectors (no salt). Keep the expected plaintext in
# source_replay, independent of the worker performing the transformation.
class AesPages(ReplayHandler):
    routes = {
        '/json/search': {'items': [{'title': 'l4g+jbPIJTbm5rQ0xhd1hg==',
                                    'writer': '6G1NcVno81k5U81Yman9wA==', 'url': 'book'}]},
        '/json/book': {'title': '97883e8db3c82536e6e6b434c6177586',
                       'writer': '6G1NcVno81k5U81Yman9wA==', 'toc': 'toc'},
        '/json/toc': {'items': [
            {'title': 'UvrCwDieB6kY2JVWlqP31psU6oNj5eITOWpNz4OMWyI=', 'url': 'chapter-1'},
            {'title': 'fUrquh6WyYdbsNF9hVkoqg4s9EH7uP7ojQ9brYJV2Fo=', 'url': 'chapter-2'}]},
        '/json/chapter-1': {'body': 'amEzZikWFpQDCwyzEafkaWK/EyvMZS7uQTiQnool0FkpHKExVRbpX7mRPLA7+QxzKQQPPEk8mShRSjoQJkTiVA=='},
        '/json/chapter-2': {'body': 'Cz7+dXeLgHtZqGJgFzpkAn+x45Bt7uvH0idsImcOUfl/oQ4EaTkVT4fhct8aV+QUgRymHt9Q8VWTEsFEFe3G8g=='},
    }

    def do_GET(self):
        self.routes = self.server.routes
        self.server.calls.append(self.path)
        super().do_GET()


@contextmanager
def replay():
    with ThreadingHTTPServer(('127.0.0.1', 0), AesPages) as server:
        server.calls = []
        server.routes = dict(AesPages.routes)
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server, f'http://127.0.0.1:{server.server_port}'
        finally:
            server.shutdown()
            thread.join()


def source_rule(origin):
    spec = make_sources(origin)[1]
    spec['bookSourceName'] = 'AES 回放'
    spec['searchUrl'] = """@js:(function(){
        var aes = java.createSymmetricCrypto('AES/CBC/PKCS5Padding','0123456789abcdef','fedcba9876543210');
        if (aes.encryptBase64(key) != 'jxdYkCQJv1HIBvUZUfsbgA==') throw Error('search bytes');
        return source.getKey()+'/search?q='+encodeURIComponent(key)+'&page=1';
    })()"""
    for name in ('ruleSearch', 'ruleBookInfo'):
        spec[name]['name'] = """$.title@js:java.createSymmetricCrypto(
            'AES/CBC/PKCS7Padding','0123456789abcdef01234567','fedcba9876543210').decryptStr(result)"""
        spec[name]['author'] = "$.writer@js:java.createSymmetricCrypto('AES','0123456789abcdef').decryptStr(result)"
    spec['ruleToc']['chapterName'] = """$.title@js:java.createSymmetricCrypto('AES/CBC/PKCS5Padding',
        java.hexDecodeToByteArray('30313233343536373839616263646566'),
        java.base64DecodeToByteArray('ZmVkY2JhOTg3NjU0MzIxMA==')).decryptStr(result)"""
    spec['ruleContent']['content'] = """$.body@js:(function(){
        var aes = java.createSymmetricCrypto('AES/CBC/PKCS5Padding',
            java.strToBytes('0123456789abcdef0123456789abcdef'),java.strToBytes('fedcba9876543210'));
        return java.bytesToStr(aes.decrypt(java.base64DecodeToByteArray(result)));
    })()"""
    return spec


# Keep the Android comparison source independent of Kindle-only error handling.
CHECKS = """@js:(function() {
    var k = '0123456789abcdef', iv = 'fedcba9876543210', mode = 'AES/CBC/PKCS5Padding';
    var b = java.hexDecodeToByteArray('000102030405060708090a0b0c0d0e0f');
    var c = java.createSymmetricCrypto('aes/cbc/NoPadding', k, iv);
    var e = java.createSymmetricCrypto('AES/ECB/NoPadding', k+k);
    var z = java.createSymmetricCrypto('AES/CBC/ZeroPadding', k, iv);
    var f = java.createSymmetricCrypto('AES', null);
    var signed = java.base64DecodeToByteArray('+wHAJJn4e0bCp7lqHKUwOw==');
    var flags = java.base64Encode(signed, 11);
    var broken = 0;
    function fails(fn) { try {fn();} catch (_) { broken++; } }
    fails(function() {java.createSymmetricCrypto(mode, 'bad', iv);});
    fails(function() {java.createSymmetricCrypto(mode, k, 'bad');});
    fails(function() {java.createSymmetricCrypto('unsupported', k);});
    fails(function() {c.encrypt('partial block');});
    fails(function() {java.createSymmetricCrypto(mode, k, iv).decryptStr('AA==');});
    fails(function() {java.hexDecodeToByteArray('格式错误');});
    return JSON.stringify([
        c.encryptHex(b), e.encryptHex(b), java.hexEncodeToString(c.decrypt(signed)), signed[0], flags,
        java.base64Encode(java.base64DecodeToByteArray(flags), 2), z.encryptBase64('abcd'),
        z.decryptStr('tmEZ1eOozYSzf0KkGZDaCw=='), f.decryptStr(f.encrypt('测试')),
        java.bytesToStr(java.strToBytes('雾从海面升起。', 'GBK'), 'GBK'),
        java.strToBytes('ÿ', 'ISO8859_1')[0], java.hexDecodeToString('格式错误'),
        java.aesBase64DecodeToString('jxdYkCQJv1HIBvUZUfsbgA==',k,mode,iv),
        java.aesEncodeToBase64String('灯塔', k, mode, iv),
        java.base64Encode(java.strToBytes('')), java.bytesToStr(b.subarray(0, 0)), broken
    ]);
})()"""


def verify(command, server, origin):
    def run(op, **fields):
        response = request(command, op, **fields)
        assert response['ok'], (op, response, server.calls)
        return response['result']

    spec = source_rule(origin)
    source, = run('import', sources=spec)['files']
    hit, = run('search', source=source, key=KEYWORD, page=1)
    assert (hit['name'], hit['author']) == (BOOK, AUTHOR), hit
    book = run('detail', source=source, url=hit['bookUrl'])
    assert (book['name'], book['author']) == (BOOK, AUTHOR), book
    toc = run('toc', source=source, url=book['tocUrl'])
    assert [c['name'] for c in toc] == [title for title, _ in CHAPTERS], toc
    for index, chapter in enumerate(toc):
        fields = dict(source=source, url=chapter['url'], next=toc[1-index]['url'])
        expected = {'body': CHAPTERS[index][1]}
        actual = run('content', **fields)
        assert actual == expected, actual
    assert len(server.calls) == 5, server.calls
    print('AES search, detail, catalog and both chapters passed with 128/192/256-bit keys')
    server.routes['/json/chapter-2'] = {'body': 'not-a-complete-block'}
    failed = request(command, 'content', refresh=True, **fields)
    assert failed.get('errorCode') == 'SOURCE_SCRIPT_FAILED', failed
    assert run('content', cached_read=True, **fields) == expected
    print('Corrupt ciphertext preserved the previous chapter:', failed.get('errorCode'))

    server.routes['/json/chapter-1'] = {'body': 'AA=='}
    diagnosis = run('test_source', source=source, key=KEYWORD)
    assert (diagnosis['passed'], diagnosis['failure']) == (3, 'SOURCE_SCRIPT_FAILED'), diagnosis
    print('Four-stage source test identified a script failure at the chapter stage')

    spec['ruleBookInfo']['intro'] = CHECKS
    assert run('import', sources=spec)['files'] == [source]
    detail = run('detail', source=source, url=hit['bookUrl'])
    actual = json.loads(detail['intro'])
    assert actual == [
        'fb01c02499f87b46c2a7b96a1ca5303b', '535ddcf596cf3664013c874d8589bb21',
        '000102030405060708090a0b0c0d0e0f', -5, '-wHAJJn4e0bCp7lqHKUwOw',
        '+wHAJJn4e0bCp7lqHKUwOw==', 'tmEZ1eOozYSzf0KkGZDaCw==', 'abcd', '测试',
        '雾从海面升起。', -1, '', KEYWORD, 'jxdYkCQJv1HIBvUZUfsbgA==', '', '', 6
    ], actual
    print('CBC/ECB, padding, binary buffers, alternate encodings and invalid-input checks passed')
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
