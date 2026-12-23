"""Exercise Jsoup attribute and text filters in common Legado HTML rules."""
from argparse import ArgumentParser
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from rule_variables_replay import VariablePages, replay
from source_replay import AUTHOR, BOOK, CHAPTERS, KEYWORD, make_sources, request


def source_rule(origin):
    spec = make_sources(origin)[0]
    spec['bookSourceName'] = '网页属性回放'
    spec['ruleSearch'].update(bookList='@css:div[data-id~=^book-[0-9]+$]',
                              author='@css:span:contains(作者：)@text##^作者：##')
    spec['ruleBookInfo'] = {
        'name': '[property=og:novel:book_name]@content',
        'author': '[property~=author$]@content',
        'intro': '[property~=category|status|update_time]@content',
        'lastChapter': '[property~=las?test_chapter_name]@content',
        'coverUrl': '[property=og:image]@content',
        'tocUrl': 'a[href~=(?i)catalog|toc]@href',
    }
    spec['ruleToc']['chapterList'] = '@css:ul[data-type~=novel] > li:has(a[href~=chapter-]):not(:contains(广告))'
    spec['ruleContent']['content'] = '@css:article p[class~=^line-]@text'
    routes = VariablePages.routes
    routes['/html/search'] = (
        '<div data-id="book-ad"><a class="name" href="ad">忽略</a></div>'
        f'<div data-id="book-42"><a class="name" href="book">{BOOK}</a>'
        f'<span>分类：小说</span><span>作者：{AUTHOR}</span></div>')
    routes['/html/book'] = (
        f'<meta property="og:novel:book_name" content="{BOOK}">'
        f'<meta property="og:novel:author" content="{AUTHOR}">'
        '<meta property="og:novel:category" content="悬疑">'
        '<meta property="og:novel:status" content="连载">'
        '<meta property="og:novel:update_time" content="昨日更新">'
        '<meta property="og:novel:latest_chapter_name" content="第二章 来信">'
        '<meta property="og:image" content="cover.jpg">'
        '<a href="extra">简介</a><a href="toc">目录</a>')
    routes['/html/toc'] = (
        '<ul data-type="my-novel"><li><a class="title" href="skip">其他</a></li>'
        '<li><a class="title" href="chapter-ad">广告</a></li>'
        + ''.join(f'<li><a class="title" href="chapter-{i}">{title}</a></li>'
                  for i, (title, _) in enumerate(CHAPTERS, 1)) + '</ul>')
    for i, (_, body) in enumerate(CHAPTERS, 1):
        routes[f'/html/chapter-{i}'] = (
            '<article><p class="not-line">无关内容</p>'
            + ''.join(f'<p class="line-{j}">{line}</p>' for j, line in enumerate(body.splitlines()))
            + '</article>')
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
    assert len(hits) == 1, hits
    hit, = hits
    assert (hit['name'], hit['author'], hit['bookUrl']) == (BOOK, AUTHOR, origin + '/html/book'), hit
    assert (detail['name'], detail['author'], detail['tocUrl']) == (BOOK, AUTHOR, origin + '/html/toc'), detail
    assert detail['intro'] == '悬疑\n连载\n昨日更新', detail
    assert detail['lastChapter'] == CHAPTERS[1][0], detail
    assert detail['coverUrl'] == origin + '/html/cover.jpg', detail
    fields = dict(source=source, book_url=hit['bookUrl'])
    toc = run('toc', url=detail['tocUrl'], **fields)
    assert [item['name'] for item in toc] == [title for title, _ in CHAPTERS], toc
    for chapter, (_, expected) in zip(toc, CHAPTERS):
        read = dict(fields, url=chapter['url'])
        content = run('content', **read)
        assert content['body'] == expected, content
    print('Search, metadata, chapter filtering and paragraphs passed')
    verify_filters(run, origin)
    verify_long_catalog(run, origin)
    return read, content


def verify_filters(run, origin):
    VariablePages.routes['/filters'] = (
        '<h1>灯塔上的信</h1>'
        '<meta property="og:novel:category" content="悬疑">'
        '<meta property="og:novel:status" content="连载">'
        '<ul><li>分类：<b>作者：甲</b></li><li>作者：乙</li><li>更新：昨日</li></ul>'
        '<a href="toc-1" data-kind="book-01">目录甲</a>'
        '<a href="toc-2" data-kind="BOOK-22">目录乙</a>'
        '<a href="wrong" data-kind="not-book-01">忽略</a>'
        '<p class="some words" data-info="x@z[0]">保留</p>')
    spec = make_sources(origin)[0]
    spec['bookSourceUrl'] = origin + '/filters'
    spec['ruleBookInfo'] = {
        'name': 'h1@text', 'author': 'li:containsOwn(作者：)@text##^作者：##',
        'kind': '[property~=category|status]@content',
        'tocUrl': r'a[data-kind~=(?i)^book-\d{2}$]@href',
    }
    cases = [
        ('@css:li:contains(作者：)@text', '分类：作者：甲\n作者：乙'),
        (r'@css:li:matchesOwn(^作者：.)@text', '作者：乙'),
        ('@css:ul > li:gt(0):lt(2)@text', '作者：乙'),
        ('ul > li:eq(2)@text', '更新：昨日'),
        ('@css:li:lt(0)@text||li:eq(1)@text', '作者：乙'),
        (r'@css:a[data-kind~=(?i)^book-[0-9]+$]:matches(录[甲乙])@text', '目录甲\n目录乙'),
        ('@css:li:contains(昨日),a[data-kind~=^book]@text', '更新：昨日\n目录甲'),
        ('@css:p[class~="words"][data-info="x@z[0]"]@text', '保留'),
        ('@css:a[data-kind~=*]@text||h1@text', BOOK),
        ('@css:a[missing~=^$]@text||h1@text', BOOK),
        ('[property$=category|status]@content||h1@text', BOOK),
        ('[property=og:novel:category]@content<js>result+"尾"</js>##尾', '悬疑'),
        ('[property=og:novel:category]@content<js>result</js>分类{{result}}', '分类悬疑'),
        ('[property~=category|status]@content##连载##更新中@js:result.split("\\n").join("/")',
         '悬疑/更新中'),
        ("""@js:java.getStringList('a[data-kind~=(?i)^book]@text').toArray().join('/')""",
         '目录甲/目录乙'),
    ]
    for rule, expected in cases:
        spec['ruleBookInfo']['intro'] = rule
        source, = run('import', sources=spec)['files']
        detail = run('detail', source=source, url=origin + '/filters')
        assert detail['intro'] == expected, (rule, detail)
        assert detail['kind'] == '悬疑\n连载' and detail['author'] == '乙', detail
        assert detail['tocUrl'] == origin + '/toc-1', detail
    print(len(cases), 'filter cases, multiline metadata and single URL passed')
    spec['ruleSearch']['author'] = 'span:contains(作者：)@text##^作者：##@js:result+"著"'
    spec['ruleSearch']['bookList'] = '@css:div[data-id~=^book-[0-9]+$]'
    source, = run('import', sources=spec)['files']
    hit, = run('search', source=source, key=KEYWORD, page=1)
    assert hit['author'] == AUTHOR + '著', hit


def verify_long_catalog(run, origin):
    spec = make_sources(origin)[0]
    spec['bookSourceUrl'] = origin + '/long'
    spec['ruleToc'] = {
        'chapterList': '@css:li[data-row~=^chapter-[0-9]+$]',
        'chapterName': '@css:a:matchesOwn(^第[0-9]+章$)@text',
        'chapterUrl': '@css:a@href',
    }
    VariablePages.routes['/catalog'] = '<ul>' + ''.join(
        f'<li data-row="chapter-{i}"><a href="c/{i}">第{i}章</a></li>'
        '<li data-row="chapter-ad"><a href="skip">推广</a></li>'
        for i in range(1, 1001)) + '</ul>'
    source, = run('import', sources=spec)['files']
    rows = run('toc', source=source, url=origin + '/catalog')
    assert len(rows) == 1000, len(rows)
    for i, row in enumerate(rows, 1):
        assert (row['name'], row['url']) == (f'第{i}章', f'{origin}/c/{i}'), (i, row)
    print('1000 chapters and links in order, 1000 unrelated rows excluded')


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
