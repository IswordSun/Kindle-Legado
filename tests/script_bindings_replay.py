"""Read a two-book source that mixes Legado @put/@get with JavaScript variables."""
from argparse import ArgumentParser
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from rule_variables_replay import VariablePages, replay
from source_replay import BOOK, CHAPTERS, KEYWORD, make_sources, request


def source_rule(origin):
    spec = make_sources(origin)[1]
    spec.update(bookSourceName='脚本变量回放', bookSourceUrl=origin + '/bindings',
                searchUrl=origin + '/paired/search?q={{key}}&page={{page}}')
    spec['ruleSearch'].update(
        name="""$.title@put:{raw:$.id}@js:java.put('bid',java.get('raw')); result""",
        author='$.writer@put:{by:$.writer}', bookUrl='/paired/info?work=@get:{bid}')
    spec['ruleBookInfo'].update(
        name="""$.title@js:java.put('code',java.get('bid') + '-ok'); result""",
        author="@js:java.get('by')", intro='@get:{code}', tocUrl='/paired/toc?book=@get:{bid}')
    spec['ruleToc'].update(
        chapterList="""@js:java.put('tocKey',java.get('code')+'-toc'); JSON.parse(result).items""",
        chapterName='$.title@put:{seq:$.id}',
        chapterUrl="""@js:'/json/chapter-'+java.get('seq')+'?book='+java.get('code')""")
    spec['ruleContent'].update(content="""@js:(function(){
        if (java.get('tocKey') != java.get('bid') + '-ok-toc') return 'missing catalog key';
        return JSON.parse(result).body;
    })()""")
    return spec


def verify(command, server, origin):
    def run(op, **fields):
        response = request(command, op, **fields)
        assert response['ok'], (op, response)
        return response['result']

    spec = source_rule(origin)
    source, = run('import', sources=spec)['files']
    hits = run('search', source=source, key=KEYWORD, page=1)
    ids = ('one', 'two')
    urls = [origin + '/paired/info?work=' + work for work in ids]
    assert [hit['bookUrl'] for hit in hits] == urls, hits
    print('Two independent search bindings passed')
    for url, work, writer in reversed(list(zip(urls, ids, ('甲', '乙')))):
        book = run('detail', source=source, url=url)
        assert (book['name'], book['author'], book['intro']) == (BOOK, writer, work + '-ok'), book
        assert book['tocUrl'] == origin + '/paired/toc?book=' + work, book
    print('Reversed detail requests and JS/selector interchange passed')
    works = []
    for url, work in zip(urls, ids):
        fields = dict(source=source, book_url=url, book_name=BOOK)
        toc_url = origin + '/paired/toc?book=' + work
        toc = run('toc', url=toc_url, **fields)
        assert [item['url'] for item in toc] == [
            f'{origin}/json/chapter-{i}?book={work}-ok' for i in (1, 2)], toc
        works.append((dict(fields, toc_url=toc_url), toc))
    print('Independent IDs for both catalogs and each row passed')
    for fields, toc in reversed(works):
        for i, chapter in enumerate(toc):
            read = dict(fields, url=chapter['url'], next=toc[1-i]['url'])
            content = run('content', **read)
            assert content['body'] == CHAPTERS[i][1], content
    print('Fresh worker for each of four chapter reads passed')
    verify_chapters(command, run, server, origin)
    verify_large_catalog(run, origin)
    return read, content


def verify_chapters(command, run, server, origin):
    spec = make_sources(origin)[1]
    spec['bookSourceUrl'] = origin + '/scope'
    spec['ruleBookInfo']['intro'] = """@js:source.put('fallback','全源'); java.put('scope','作品')"""
    spec['ruleToc'].update(
        init='@put:{edition:$.edition}$',
        chapterName='$.title@put:{number:$.number}',
        chapterUrl="""$.url@js:java.put('scope','单章'+java.get('number')); result""",
        formatJs="""title + '-' + java.get('number')""",
        nextTocUrl='$.next',
    )
    spec['ruleContent']['content'] = """@js:[
        java.get('scope'), chapter.getVariable('number'), book.getVariable('scope'),
        java.get('edition'), java.get('fallback'), java.get('bookName'), java.get('title')
    ].join('|')"""
    source, = run('import', sources=spec)['files']
    book_url = origin + '/paired/info'
    toc_url = origin + '/scope/page1'
    fields = dict(source=source, book_url=book_url, book_name=BOOK)
    run('detail', source=source, url=book_url)
    routes = VariablePages.routes

    def pages(label):
        for index in (1, 2):
            routes[f'/scope/page{index}'] = {
                'items': [{'title': '节', 'number': label + str(index), 'url': f'/json/chapter-{index}'}],
                'edition': label, 'next': '/scope/page2' if index == 1 else '',
            }

    def refresh():
        return run('toc', url=toc_url, refresh=True, **fields)

    def chapter(index):
        return run('content', url=origin + f'/json/chapter-{index}', toc_url=toc_url,
                   chapter_name='原章名', refresh=True, **fields)['body']

    pages('甲')
    assert [c['name'] for c in refresh()] == ['节-甲1', '节-甲2']
    for i in (2, 1):
        body = chapter(i)
        assert body == f'单章甲{i}|甲{i}|作品|甲|全源|{BOOK}|原章名', body
    pages('乙')
    del routes['/scope/page2']
    failed = request(command, 'toc', url=toc_url, refresh=True, **fields)
    assert not failed['ok'] and server.calls[-1] == '/scope/page2', failed
    body = chapter(1)
    assert body.startswith('单章甲1|甲1|作品|甲|'), body
    pages('乙')
    assert [c['name'] for c in refresh()] == ['节-乙1', '节-乙2']
    body = chapter(1)
    assert body.startswith('单章乙1|乙1|作品|乙|'), body
    spec['ruleToc']['chapterName'] = '$.title'
    fields['source'], = run('import', sources=spec)['files']
    body = chapter(1)
    assert body == f'||||全源|{BOOK}|原章名', body
    print('Chapter precedence, second-page failure, recovery and revision isolation passed')


def verify_large_catalog(run, origin):
    spec = make_sources(origin)[1]
    spec['bookSourceUrl'] = origin + '/long'
    spec['ruleToc']['chapterName'] = '$.title@put:{payload:$.proof,number:$.id}'
    spec['ruleContent']['content'] = """@js:java.get('number')+'|'+chapter.getVariable('payload').length"""
    source, = run('import', sources=spec)['files']
    fields = dict(source=source, book_url=origin + '/long/info')
    toc_url = origin + '/long/catalog'
    VariablePages.routes['/long/catalog'] = {'items': [
        dict(id=str(i), title=f'第{i}章', url=f'/json/chapter-1?id={i}', proof='x' * 1700)
        for i in range(1, 1001)
    ]}
    toc = run('toc', url=toc_url, refresh=True, **fields)
    assert len(toc) == 1000, len(toc)
    for i in (1, 500, 1000):
        body = run('content', url=toc[i-1]['url'], toc_url=toc_url, refresh=True, **fields)['body']
        assert body == f'{i}|1700', body
    body = run('content', source=source, book_url=origin + '/long/other',
               toc_url=toc_url, url=toc[0]['url'], refresh=True)['body']
    assert body == '|0', body
    print('1000 chapters, large variable file and same chapter URL in another book passed')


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
