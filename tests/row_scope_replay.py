"""Replay Legado CSS paths and relative lookups on the selected result itself."""
from argparse import ArgumentParser
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from rule_variables_replay import VariablePages, replay
from source_replay import AUTHOR, BOOK, CHAPTERS, KEYWORD, make_sources, request


def source_rule(origin):
    spec = make_sources(origin)[0]
    spec['bookSourceName'] = '行内选择回放'
    spec['ruleSearch'].update(bookList='tbody tr!0', name='h3 a@text',
                              bookUrl='h3 a@href', author='td span.writer@text')
    spec['ruleToc'].update(chapterList='dd a', chapterName='a@text', chapterUrl='tag.a@href')
    spec['ruleContent']['content'] = 'article p@text'
    routes = VariablePages.routes
    routes['/html/search'] = (
        '<table><tbody><tr><td><h3><a href="skip">排行</a></h3></td></tr>'
        f'<tr><td><h3><a href="book">{BOOK}</a></h3></td>'
        f'<td><span class="writer">{AUTHOR}</span></td></tr></tbody></table>')
    routes['/html/toc'] = (
        '<dl><dt><a href="skip">推荐</a></dt>'
        + ''.join(f'<dd><a href="chapter-{i}">{title}</a></dd>'
                  for i, (title, _) in enumerate(CHAPTERS, 1)) + '</dl>')
    for i, (_, body) in enumerate(CHAPTERS, 1):
        routes[f'/html/chapter-{i}'] = (
            '<aside><p>推荐</p></aside><article>'
            + ''.join(f'<p>{line}</p>' for line in body.splitlines()) + '</article>')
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
    fields = dict(source=source, book_url=origin + '/html/book')
    toc = run('toc', url=detail['tocUrl'], **fields)
    assert len(hits) == 1, (hits, toc)
    hit, = hits
    assert (hit['name'], hit['author'], hit['bookUrl']) == (BOOK, AUTHOR, fields['book_url']), hit
    assert [(item['name'], item['url']) for item in toc] == [
        (title, origin + f'/html/chapter-{i}') for i, (title, _) in enumerate(CHAPTERS, 1)], toc
    for chapter, (_, expected) in zip(toc, CHAPTERS):
        read = dict(fields, url=chapter['url'])
        content = run('content', **read)
        assert content['body'] == expected, content
    print('Table results, chapter links and paragraph selection passed')
    verify_scopes(run, origin)
    verify_long_catalog(run, origin)
    return read, content


def verify_scopes(run, origin):
    # The first link of EACH section is a header. An unrelated element has
    # both tag names as classes, which must not match a descendant selector.
    VariablePages.routes['/sections'] = (
        '<a class="li a" href="skip">忽略</a>'
        + ''.join(f'<section class="part"><ul><li><a href="head-{i}">标题</a></li>'
                  f'<li><a class="item link" href="c/{i}"><b>第{i}章</b></a></li></ul></section>'
                  for i in (1, 2)))
    spec = make_sources(origin)[0]
    spec['bookSourceUrl'] = origin + '/sections'
    cases = [
        ('class.part@li a!0', 'a@text', 'a@href'),
        ('section@ul li a[-1]', 'tag.a@tag.b@text', 'tag.a@href'),
        ('ul li a.item', 'b@text', 'class.item link@href'),
        ('class.item link', 'a:has(b)@text', 'a[href~=^c/]@href'),
        ('@css:li > a.link', '@css:a@text', '@css:a@href'),
        ('li a.link', 'a.missing@text||b@text', 'a.missing@href||href'),
    ]
    for selector, name, url in cases:
        spec['ruleToc'].update(chapterList=selector, chapterName=name, chapterUrl=url)
        source, = run('import', sources=spec)['files']
        rows = run('toc', source=source, url=origin + '/sections')
        assert [(r['name'], r['url']) for r in rows] == [
            (f'第{i}章', f'{origin}/c/{i}') for i in (1, 2)], (selector, rows)
    print(len(cases), 'scoped selectors, per-parent indices and fallback rules passed')


def verify_long_catalog(run, origin):
    spec = make_sources(origin)[0]
    spec['bookSourceUrl'] = origin + '/long'
    spec['ruleToc'].update(chapterList='ul.chapter li a', chapterName='a@text', chapterUrl='a@href')
    VariablePages.routes['/long'] = (
        '<ul><li><a href="ad">广告</a></li></ul><ul class="chapter">'
        + ''.join(f'<li><a href="c/{i}">第{i}章</a></li>' for i in range(1, 1001)) + '</ul>')
    source, = run('import', sources=spec)['files']
    rows = run('toc', source=source, url=origin + '/long')
    assert len(rows) == 1000, len(rows)
    for i, row in enumerate(rows, 1):
        assert (row['name'], row['url']) == (f'第{i}章', f'{origin}/c/{i}'), (i, row)
    print('1000 chapter names and links in order')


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
