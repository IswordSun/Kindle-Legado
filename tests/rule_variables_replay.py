"""Exercise Legado @put and @get across result rows, details and chapter links."""
import argparse
import os
from contextlib import contextmanager
from http.server import ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread

from source_replay import AUTHOR, BOOK, CHAPTERS, KEYWORD, ReplayHandler, make_routes, make_sources, request


class VariablePages(ReplayHandler):
    routes = {
        **make_routes(),
        '/paired/search': {'items': [
            {'title': BOOK, 'writer': '甲', 'id': 'one', 'label': 'A'},
            {'title': BOOK, 'writer': '乙', 'id': 'two'},
        ]},
        '/paired/info': {'title': BOOK, 'kind': '印刷版', 'literal': '旧版,新版', 'large': 'x' * 49152},
        '/paired/large': {'items': [{'title': f'第{i}章', 'id': i} for i in range(1, 1001)]},
        '/paired/toc': {'items': [
            {'title': title, 'id': i} for i, (title, _) in enumerate(CHAPTERS, 1)
        ]},
        '/plain': ('<p data-tag="writer,main">作者：测试作者</p>'
                   '<h1>灯塔上的信</h1><a class="toc" href="html/toc">目录</a>'
                   '<em>@js:1+2##注释{{$.id}}</em>'),
    }

    def do_GET(self):
        self.server.calls.append(self.path)
        super().do_GET()


@contextmanager
def replay():
    with ThreadingHTTPServer(('127.0.0.1', 0), VariablePages) as server:
        server.calls = []
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server, f'http://127.0.0.1:{server.server_port}'
        finally:
            server.shutdown()
            thread.join()


def source_rule(origin):
    spec = make_sources(origin)[0]
    spec['bookSourceName'] = '规则变量回放'
    spec['ruleSearch'].update(name='.name@text@put:{u:"a.0@href"}', bookUrl='@get:{u}')
    spec['ruleBookInfo'] = {
        'init': """@put:{"n":"h1@text", "a":".author@text", "catalog":"a.toc@href"}""",
        'name': '@get:{n}', 'author': '@get:{a}', 'tocUrl': '@get:{catalog}',
    }
    return spec


def verify(command, server, origin):
    def run(op, **fields):
        response = request(command, op, **fields)
        assert response['ok'], (op, response)
        return response['result']

    spec = source_rule(origin)
    source, = run('import', sources=spec)['files']
    hits = run('search', source=source, key=KEYWORD, page=1)
    detail = run('detail', source=source, url=origin + '/html/book')
    hit, = hits
    assert (hit['bookUrl'], hit['name'], hit['author']) == (origin + '/html/book', BOOK, AUTHOR), hit
    assert (detail['tocUrl'], detail['name'], detail['author']) == (origin + '/html/toc', BOOK, AUTHOR), detail
    fields = dict(source=source, book_url=hit['bookUrl'])
    toc = run('toc', url=detail['tocUrl'], **fields)
    assert [c['name'] for c in toc] == [title for title, _ in CHAPTERS], toc
    for i, chapter in enumerate(toc):
        content = run('content', url=chapter['url'], next=toc[1-i]['url'], **fields)
        assert content['body'] == CHAPTERS[i][1], content
    assert len(server.calls) == 5, server.calls
    print('Search, detail, catalog and both chapters passed')
    verify_html(run, origin)
    verify_pairs(run, origin)
    return dict(fields, url=toc[-1]['url']), content


def verify_html(run, origin):
    spec = source_rule(origin)
    spec['ruleBookInfo'].update(
        init=r"""@put:{n:'h1@text',a:"[data-tag=\"writer,main\"]@text",catalog:"a.toc@href",
                 literal:"em@text
"}""",
        author='@get:{a}##^作者：##', intro='@get:{n}◎@get:{a}◎@get:{literal}',
    )
    source, = run('import', sources=spec)['files']
    book = run('detail', source=source, url=origin + '/plain')
    assert (book['name'], book['author']) == (BOOK, AUTHOR), book
    assert book['intro'] == f'{BOOK}◎作者：{AUTHOR}◎' + '@js:1+2##注释{{$.id}}', book
    spec['ruleSearch'].update(bookList="@XPath://div[@class='result']", name='a/text()@put:{url:"a/@href"}',
                              author='span/text()', bookUrl='@get:{url}')
    spec['ruleBookInfo'] = {'init': '@put:{t:"//a/@href"}', 'name': '@XPath://h1/text()',
                            'author': '@XPath://span/text()', 'tocUrl': '@get:{t}'}
    source, = run('import', sources=spec)['files']
    hit, = run('search', source=source, key=KEYWORD, page=1)
    assert (hit['name'], hit['bookUrl']) == (BOOK, origin + '/html/book'), hit
    book = run('detail', source=source, url=hit['bookUrl'])
    assert book['tocUrl'] == origin + '/html/toc', book
    print('Quoted selectors, mixed keys, regex on stored text and XPath passed')


def verify_pairs(run, origin):
    spec = make_sources(origin)[1]
    spec.update(bookSourceUrl=origin + '/paired', searchUrl=origin + '/paired/search?q={{key}}&page={{page}}')
    spec['ruleSearch'].update(name='$.title@put:{bid:$.id,writer:$.writer,label:$.label}',
                              bookUrl='/paired/info?work=@get:{bid}', intro='@get:{label}')
    spec['ruleBookInfo'].update(init='@put:{"tag":"$.kind"}$', name='$.title', author='@get:{writer}',
                                tocUrl='/paired/toc?book=@get:{bid}', intro='@get:{tag}◎@get:{writer}')
    spec['ruleToc'].update(chapterName='$.title@put:{seq:$.id}',
                           chapterUrl='/json/chapter-@get:{seq}?book=@get:{bid}&id={{$.id}}')
    source, = run('import', sources=spec)['files']
    hits = run('search', source=source, key=KEYWORD, page=1)
    assert [hit['intro'] for hit in hits] == ['A', None], hits
    for hit, token, author in zip(reversed(hits), ('two', 'one'), ('乙', '甲')):
        assert hit['bookUrl'] == origin + '/paired/info?work=' + token, hit
        book = run('detail', source=source, url=hit['bookUrl'])
        assert (book['author'], book['intro']) == (author, f'印刷版◎{author}'), book
        assert book['tocUrl'] == origin + '/paired/toc?book=' + token, book
    for hit, token in zip(hits, ('one', 'two')):
        toc = run('toc', url=origin + '/paired/toc?book=' + token, source=source, book_url=hit['bookUrl'])
        assert [c['url'] for c in toc] == [f'{origin}/json/chapter-{i}?book={token}&id={i}' for i in (1, 2)], toc
    print('Two JSON rows, reversed detail requests and catalog variables passed')
    spec['ruleBookInfo']['init'] = '@put:{"tag":"$.kind","metadata":"$.large"}'
    source, = run('import', sources=spec)['files']
    url = hits[0]['bookUrl']
    toc = run('toc', source=source, book_url=url, url=origin + '/paired/toc?updated=1', refresh=True)
    assert toc[0]['url'] == origin + '/json/chapter-1?book=&id=1', toc[0]
    book = run('detail', source=source, url=url)
    assert book['tocUrl'] == origin + '/paired/toc?book=', book
    run('search', source=source, key=KEYWORD, page=1)
    book = run('detail', source=source, url=url)
    assert book['tocUrl'] == origin + '/paired/toc?book=one', book
    toc = run('toc', source=source, book_url=url, url=origin + '/paired/large', refresh=True)
    assert len(toc) == 1000, len(toc)
    for i, chapter in enumerate(toc, 1):
        assert chapter['url'] == f'{origin}/json/chapter-{i}?book=one&id={i}', chapter
    print('Edited source, new search and 1000 per-row chapter IDs passed')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        os.environ['KL_SOURCE_CACHE'] = tmp + '/private'
        os.environ['KL_SOURCE_SESSION'] = tmp + '/session'
        command = [str(args.worker.resolve()), tmp + '/state']
        with replay() as (server, origin):
            fields, expected = verify(command, server, origin)
        assert request(command, 'content', cached_read=True, **fields)['result'] == expected
        print('Offline chapter passed')
