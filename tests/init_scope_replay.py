"""Verify that a book's initialization selector isolates its metadata and catalog."""
from argparse import ArgumentParser
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from rule_variables_replay import VariablePages, replay
from source_replay import AUTHOR, BOOK, CHAPTERS, KEYWORD, make_routes, make_sources, request


def source_rule(origin):
    spec = make_sources(origin)[0]
    spec['bookSourceName'] = '详情范围回放'
    spec['ruleBookInfo'] = {
        'init': 'class.detail', 'name': 'h1@text', 'author': '.author@text',
        'intro': 'p@text', 'coverUrl': 'img@src', 'tocUrl': 'a.toc@href',
    }
    routes = VariablePages.routes
    routes.update(make_routes())
    routes['/html/book'] = (
        '<aside><h1>推荐书</h1><span class="author">其他作者</span><p>推荐简介</p>'
        '<a class="toc" href="wrong-toc">其他目录</a></aside>'
        f'<section class="detail">{routes["/html/book"]}'
        '<p>第一段</p><p>第二段</p></section><footer><p>页脚</p></footer>')
    return spec


def verify(command, server, origin):
    def run(op, **fields):
        reply = request(command, op, **fields)
        assert reply['ok'], (op, reply)
        return reply['result']

    html = source_rule(origin)
    data = make_sources(origin)[1]
    data['ruleBookInfo']['init'] = 'data.book'
    routes = VariablePages.routes
    routes['/json/book'] = {
        'title': '推荐书', 'writer': '其他作者', 'toc': 'wrong',
        'data': {'book': routes['/json/book']},
    }
    for kind, spec in [('html', html), ('json', data)]:
        source, = run('import', sources=spec)['files']
        hit, = run('search', source=source, key=KEYWORD, page=1)
        book = run('detail', source=source, url=hit['bookUrl'])
        assert (book['name'], book['author'], book['tocUrl']) == (BOOK, AUTHOR, f'{origin}/{kind}/toc'), book
        if kind == 'html':
            assert book['intro'] == '第一段\n第二段', book
        fields = dict(source=source, book_url=hit['bookUrl'])
        toc = run('toc', url=book['tocUrl'], **fields)
        assert [row['name'] for row in toc] == [title for title, _ in CHAPTERS], toc
        for row, (_, expected) in zip(toc, CHAPTERS):
            read = dict(fields, url=row['url'])
            content = run('content', **read)
            assert content['body'] == expected, content
        print(kind, 'selected the correct book, catalog and two chapters')
    assert not {'/html/wrong-toc', '/json/wrong'}.intersection(server.calls)
    verify_html(run, origin)
    verify_json(run, origin)
    verify_catalogs(run, origin)
    return read, content


def verify_html(run, origin):
    spec = make_sources(origin)[0]
    spec['bookSourceUrl'] = origin + '/detail'
    VariablePages.routes['/detail'] = (
        '<aside><h1>推荐书</h1><p>推广</p><a href="ad">错误目录</a></aside>'
        '<span id="subject" data-box="main">科幻</span>'
        f'<main><section class="panel"><h1>{BOOK}</h1><p>甲</p><p>乙</p>'
        f'<b>{AUTHOR}</b><a href="toc">目录</a><img src="cover.png"></section></main>'
        '<section class="panel"><h1>同类作品</h1><p>丙</p></section>'
        '<table><tbody><tr><td data-id="17">正文</td></tr></tbody></table>')
    spec['ruleBookInfo'] = {
        'name': 'h1@text', 'author': 'b@text', 'intro': 'p@text', 'tocUrl': 'a@href',
        'coverUrl': 'img@src', 'kind': '@get:{category}',
    }

    def detail(init):
        spec['ruleBookInfo']['init'] = init
        source, = run('import', sources=spec)['files']
        return run('detail', source=source, url=origin + '/detail')

    for init in ('main@tag.section', 'class.panel.0', '@css:main > section', '.missing||main',
                 'main&&main section', '@put:{category:"id.subject@text"}main',
                 '@put:{box:"id.subject@data-box"}@get:{box}', '<js>result</js>main',
                 'main@js:result'):
        book = detail(init)
        assert (book['name'], book['author'], book['intro']) == (BOOK, AUTHOR, '甲\n乙'), (init, book)
        assert book['tocUrl'] == origin + '/toc' and book['coverUrl'] == origin + '/cover.png', book
        if init.startswith('@put:{category:'):
            assert book['kind'] == '科幻', book
    assert detail('main##甲##首段')['intro'] == '首段\n乙'
    assert detail('class.panel')['intro'] == '甲\n乙\n丙'
    assert detail('class.panel.1&&class.panel.0')['intro'] == '丙\n甲\n乙'
    assert detail('@put:{category:"id.subject@text"}')['kind'] == '科幻'
    missing = detail('class.absent')
    assert not missing['name'] and not missing['intro'] and missing['tocUrl'] == origin + '/detail', missing
    spec['ruleBookInfo']['name'] = 'td@data-id'
    assert detail('tbody tr')['name'] == '17'
    for field in ('@js:java.getString("h1@text")', '@XPath://h1/text()', '//h1/text()'):
        spec['ruleBookInfo']['name'] = field
        book = detail('main')
        assert book['name'] == BOOK and book['tocUrl'] == origin + '/toc', (field, book)
    print('HTML scopes, ordered sections, overlapping matches, variables, tables and scripts passed')


def verify_json(run, origin):
    spec = make_sources(origin)[1]
    spec['bookSourceUrl'] = origin + '/metadata'
    VariablePages.routes['/metadata'] = {
        'title': '推荐书', 'writer': '其他作者', 'toc': 'wrong',
        'data': {'book': {'title': BOOK, 'writer': AUTHOR, 'toc': 'toc'}},
    }
    for init in ('data.book', '$.data.book', '@json:data.book', 'absent||data.book', '$.missing'):
        spec['ruleBookInfo']['init'] = init
        source, = run('import', sources=spec)['files']
        book = run('detail', source=source, url=origin + '/metadata')
        if init == '$.missing':
            assert not book['name'] and book['tocUrl'] == origin + '/metadata', book
        else:
            assert (book['name'], book['author'], book['tocUrl']) == (BOOK, AUTHOR, origin + '/toc'), book
    print('Relative and absolute JSON paths, fallback and missing object passed')


def verify_catalogs(run, origin):
    html, data = make_sources(origin)
    VariablePages.routes['/sections'] = (
        '<aside><a href="other">其他目录</a><a class="next" href="wrong-toc">下页</a></aside>'
        '<ol><li><a href="c/1">甲</a></li><li><a href="c/2">乙</a></li></ol>')
    html['ruleToc'] = {'init': 'ol', 'chapterList': 'a', 'chapterName': 'text',
                       'chapterUrl': 'href', 'nextTocUrl': '.next@href'}
    VariablePages.routes['/nested'] = {'data': {'items': [
        {'title': '甲', 'url': 'c/1'}, {'title': '乙', 'url': 'c/2'}]}}
    data['ruleToc'].update(init='data.items', chapterList='$[*]')
    for spec, path, pager in [(html, '/sections', '.next@href'),
                              (html, '/sections', '@XPath://a[@class="next"]/@href'),
                              (data, '/nested', '')]:
        spec['bookSourceUrl'] = origin + path
        spec['ruleToc']['nextTocUrl'] = pager
        source, = run('import', sources=spec)['files']
        rows = run('toc', source=source, url=origin + path)
        assert [(r['name'], r['url']) for r in rows] == [('甲', origin + '/c/1'), ('乙', origin + '/c/2')], rows
    print('Scoped HTML catalog and nested JSON array passed')


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    with TemporaryDirectory() as tmp:
        os.environ['KL_SOURCE_CACHE'] = tmp + '/private'
        os.environ['KL_SOURCE_SESSION'] = tmp + '/session'
        command = [str(parser.parse_args().worker.resolve()), tmp + '/state']
        with replay() as (server, origin):
            fields, expected = verify(command, server, origin)
        assert request(command, 'content', cached_read=True, **fields)['result'] == expected
        print('Offline chapter passed')
