"""Replay relative JSON paths through search, detail, catalog, content and scripts."""
from argparse import ArgumentParser
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from rule_variables_replay import VariablePages, replay
from source_replay import AUTHOR, BOOK, CHAPTERS, KEYWORD, make_sources, request


def source_rule(origin):
    spec = make_sources(origin)[1]
    spec['bookSourceName'] = '相对路径回放'
    spec['ruleSearch'].update(bookList='data.books', name='title', author='author.name',
                              bookUrl='links.book')
    spec['ruleBookInfo'].update(name='data.title', author='data.author.name', tocUrl='data.url')
    spec['ruleToc'].update(chapterList='data.chapter_lists[*]', chapterName='chapter.name',
                           chapterUrl='links.chapter')
    spec['ruleContent']['content'] = 'data.content'
    routes = VariablePages.routes
    routes['/json/search'] = {'data': {'books': [
        {'title': BOOK, 'author': {'name': AUTHOR}, 'links': {'book': 'book'}}]}}
    routes['/json/book'] = {'title': '其他作品', 'data': {
        'title': BOOK, 'author': {'name': AUTHOR}, 'url': 'toc'}}
    routes['/json/toc'] = {'data': {'chapter_lists': [
        {'chapter': {'name': title}, 'links': {'chapter': f'chapter-{i}'}}
        for i, (title, _) in enumerate(CHAPTERS, 1)]}}
    for i, (_, body) in enumerate(CHAPTERS, 1):
        routes[f'/json/chapter-{i}'] = {'content': '无关内容', 'data': {'content': body}}
    return spec


def verify(command, server, origin):
    def run(op, **fields):
        reply = request(command, op, **fields)
        assert reply['ok'], (op, reply)
        return reply['result']

    source, = run('import', sources=source_rule(origin))['files']
    hits = run('search', source=source, key=KEYWORD, page=1)
    assert len(hits) == 1, hits
    hit, = hits
    assert (hit['name'], hit['author'], hit['bookUrl']) == (BOOK, AUTHOR, origin + '/json/book'), hit
    book = run('detail', source=source, url=hit['bookUrl'])
    assert (book['name'], book['author'], book['tocUrl']) == (BOOK, AUTHOR, origin + '/json/toc'), book
    fields = dict(source=source, book_url=hit['bookUrl'])
    rows = run('toc', url=book['tocUrl'], **fields)
    assert [(r['name'], r['url']) for r in rows] == [
        (title, f'{origin}/json/chapter-{i}') for i, (title, _) in enumerate(CHAPTERS, 1)], rows
    for row, (_, expected) in zip(rows, CHAPTERS):
        read = dict(fields, url=row['url'])
        content = run('content', **read)
        assert content['body'] == expected, content
    print('Relative JSON search, detail, chapter titles, links and bodies passed')
    verify_fields(run, origin)
    verify_pages(run, server, origin)
    return read, content


def verify_fields(run, origin):
    spec = make_sources(origin)[1]
    base = origin + '/fields'
    spec.update(bookSourceUrl=base, searchUrl=base + '/search?q={{key}}&page={{page}}')
    spec['ruleSearch'].update(bookList='missing||@json:[0].books[*]',
                              name='meta.title', author='missing||@JSON:author.name',
                              bookUrl='book/{$.id}?format=json&lang=zh')
    VariablePages.routes['/fields/search'] = [{'books': [
        {'meta.title': BOOK, 'meta': {'title': '错误书名'}, 'author': {'name': AUTHOR}, 'id': 12},
        {'meta': {'title': '第二本'}, 'author': {'name': '乙'}, 'id': 13},
    ]}]
    literal = '灯塔##原文@js:1+2'
    spec['ruleBookInfo'].update(
        init='@json:data.book', name='{{meta.title}}', intro='.meta.summary',
        author='writers[?(@.kind=="primary")].name',
        tocUrl='/fields/toc/{{@json:meta.id}}?a=1&b=2')
    VariablePages.routes['/fields/book/12'] = {'data': {'book': {
        'meta': {'title': literal, 'summary': '简介', 'id': 42},
        'writers': [{'kind': 'secondary', 'name': '乙'}, {'kind': 'primary', 'name': AUTHOR}],
    }}}
    spec['ruleContent']['content'] = """@js:
        [java.getElement('@JSON:[0].rows')[1].text,
         java.getElements('[0].rows')[0].text,
         java.getStringList('[0].rows[*].text').join('/'),
         java.getString('missing||[0].rows[1].text')].join('|')"""
    VariablePages.routes['/fields/body'] = [{'rows': [{'text': '甲'}, {'text': '乙'}]}]
    source, = run('import', sources=spec)['files']
    hits = run('search', source=source, key=KEYWORD, page=1)
    assert [(h['name'], h['author'], h['bookUrl']) for h in hits] == [
        (BOOK, AUTHOR, base + '/book/12?format=json&lang=zh'),
        ('第二本', '乙', base + '/book/13?format=json&lang=zh')], hits
    book = run('detail', source=source, url=hits[0]['bookUrl'])
    assert (book['name'], book['author'], book['intro'], book['tocUrl']) == (
        literal, AUTHOR, '简介', base + '/toc/42?a=1&b=2'), book
    chapter = run('content', source=source, url=base + '/body', book_url=hits[0]['bookUrl'])
    assert chapter['body'] == '乙|甲|甲/乙|乙', chapter
    print('Root arrays, literal dotted keys, templates, filters and script selectors passed')


def verify_pages(run, server, origin):
    spec = make_sources(origin)[1]
    base = origin + '/pages'
    spec.update(bookSourceUrl=base)
    spec['ruleToc'].update(chapterList='data[*].directory[*]', chapterName='meta.name',
                           chapterUrl='links.chapter', nextTocUrl='links.next')
    spec['ruleContent'].update(content='data[0].intro&&@json:data[0].text',
                               nextContentUrl='missing||links.next')
    for i, (title, _) in enumerate(CHAPTERS, 1):
        VariablePages.routes[f'/pages/toc-{i}'] = {
            'data': [{'directory': [
                {'meta': {'name': title}, 'links': {'chapter': f'body-{i}'}}]}],
            'links': {'next': 'toc-2'} if i == 1 else {},
        }
    VariablePages.routes['/pages/body-1'] = {
        'data': [{'intro': '上篇', 'text': '海风'}], 'links': {'next': 'more'}}
    VariablePages.routes['/pages/more'] = {'data': [{'text': '来信'}]}
    source, = run('import', sources=spec)['files']
    fields = dict(source=source, book_url=base + '/book')
    server.calls.clear()
    toc = run('toc', url=base + '/toc-1', **fields)
    assert [r['name'] for r in toc] == [name for name, _ in CHAPTERS], toc
    chapter = run('content', url=toc[0]['url'], next=toc[1]['url'], **fields)
    assert chapter['body'] == '上篇\n海风\n来信', chapter
    assert server.calls == ['/pages/toc-1', '/pages/toc-2', '/pages/body-1', '/pages/more'], server.calls
    print('Nested arrays, combined rules, catalog paging and chapter paging passed')

    VariablePages.routes['/pages/large'] = {'data': [{'directory': [
        {'meta': {'name': f'第{i}章'}, 'links': {'chapter': f'item-{i}'}}
        for i in range(100 * group, 100 * group + 100)]} for group in range(10)]}
    rows = run('toc', url=base + '/large', refresh=True, **fields)
    assert len(rows) == 1000, len(rows)
    for i, row in enumerate(rows):
        assert (row['name'], row['url']) == (f'第{i}章', f'{base}/item-{i}'), row
    print('All 1,000 catalog rows retained their title and URL')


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
