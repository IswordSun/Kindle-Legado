"""Check sibling links in a single HTML pager, including offline recovery."""
from argparse import ArgumentParser
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from rule_variables_replay import VariablePages, replay
from source_replay import AUTHOR, BOOK, KEYWORD, make_sources, request

CHAPTERS = [
    ('第一章 海风', '雾从海面升起。\n灯塔的灯依旧亮着。\n船只在黎明前靠岸。'),
    ('第二章 来信', '她拆开没有署名的信。'),
    ('第三章 回航', '海风吹起了白帆。'),
]
PAGES = ['/html/toc', '/html/toc2', '/html/toc3',
         '/html/chapter-1', '/html/chapter-1_2', '/html/chapter-1_3']


def source_rule(origin):
    spec = make_sources(origin)[0]
    spec['bookSourceName'] = '分页链接回放'
    spec['ruleToc']['nextTocUrl'] = '.showpage@a@href'
    spec['ruleContent']['nextContentUrl'] = '.chapterPages@a@href'
    routes = VariablePages.routes
    for i, (title, body) in enumerate(CHAPTERS, 1):
        routes['/html/toc' + (str(i) if i > 1 else '')] = (
            f'<div class="chapter"><a class="title" href="chapter-{i}">{title}</a></div>')
        for j, line in enumerate(body.splitlines(), 1):
            suffix = f'_{j}' if j > 1 else ''
            routes[f'/html/chapter-{i}{suffix}'] = f'<article>{line}</article>'
    routes['/html/toc'] += ('<div class="showpage"><a href="toc">1</a>'
                            '<a href="toc2">2</a><a href="toc3">3</a></div>')
    routes['/html/chapter-1'] += ('<div class="chapterPages"><a href="chapter-1">1</a>'
                                 '<a href="chapter-1_2">2</a><a href="chapter-1_3">3</a></div>')
    return spec


def verify(command, server, origin):
    def run(op, **fields):
        response = request(command, op, **fields)
        assert response['ok'], (op, response)
        return response['result']

    spec = source_rule(origin)
    source, = run('import', sources=spec)['files']
    hit, = run('search', source=source, key=KEYWORD, page=1)
    assert (hit['name'], hit['author']) == (BOOK, AUTHOR), hit
    detail = run('detail', source=source, url=hit['bookUrl'])
    fields = dict(source=source, book_url=hit['bookUrl'])
    server.calls.clear()
    toc = run('toc', url=detail['tocUrl'], **fields)
    read = dict(fields, url=toc[0]['url'], next=origin + '/html/chapter-2')
    content = run('content', **read)
    print(len(toc), 'chapters,', len(content['body'].splitlines()), 'paragraphs', server.calls)
    assert [item['name'] for item in toc] == [title for title, _ in CHAPTERS], toc
    assert content['body'] == CHAPTERS[0][1], content
    assert server.calls == PAGES, server.calls
    for chapter, (_, expected) in zip(toc[1:], CHAPTERS[1:]):
        assert run('content', url=chapter['url'], **fields)['body'] == expected
    for op, args, last, expected in [
        ('toc', dict(fields, url=detail['tocUrl']), '/html/toc3', toc),
        ('content', read, '/html/chapter-1_3', content),
    ]:
        del VariablePages.routes[last]
        server.calls.clear()
        failed = request(command, op, refresh=True, **args)
        assert not failed['ok'] and failed['errorCode'] == 'SOURCE_HTTP_FAILED', failed
        assert server.calls[-1] == last, server.calls
        server.calls.clear()
        assert run(op, **args) == expected and not server.calls, (op, server.calls)
    print('Missing third pages retained the complete catalog and chapter')
    verify_variants(run, server, origin)
    return read, content


def verify_variants(run, server, origin):
    spec = source_rule(origin)
    routes = VariablePages.routes
    routes['/html/toc'] += (
        '<div class="middle"><select><option value="toc">1</option>'
        '<option value="toc2">2</option><option value="toc3">3</option></select></div>')
    routes['/html/chapter-1'] += (
        '<div class="part"><a href="ignore">返回</a><a href="part_2">2</a></div>'
        '<div class="part"><a href="ignore">返回</a><a href="part_3">3</a></div>'
        '<div class="extra"><a href="chapter-1_2#again">重复</a>'
        '<a href="chapter-2">下一章</a></div>')
    for index, (catalog, pages) in enumerate([
        ('.showpage@a@href', '.chapterPages@tag.a!0@href'),
        ('class.middle@tag.select@tag.option@value', '.part@tag.a!0@href##^part##chapter-1'),
        ('.showpage@a@missing||.showpage@a@href', '.chapterPages@a@href&&.extra@a@href'),
        ('.showpage@a@href@js:result.slice(1)', '.chapterPages@a@href@js:result.slice(1)'),
        ('.showpage@a[0,2]@href%%.showpage@a.1@href',
         "@js:java.getStringList('@@.chapterPages@a@href').toArray()"),
    ]):
        spec['bookSourceUrl'] = f'{origin}/variant-{index}'
        spec['ruleToc']['nextTocUrl'] = catalog
        spec['ruleContent']['nextContentUrl'] = pages
        source, = run('import', sources=spec)['files']
        fields = dict(source=source, book_url=origin + '/html/book', refresh=True)
        server.calls.clear()
        toc = run('toc', url=origin + '/html/toc', **fields)
        assert [item['name'] for item in toc] == [title for title, _ in CHAPTERS], (catalog, toc)
        content = run('content', url=toc[0]['url'], next=toc[1]['url'], **fields)
        assert content['body'] == CHAPTERS[0][1], (pages, content)
        assert server.calls == PAGES, server.calls
        print('Passed', catalog, pages)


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
