"""A catalog refresh can rediscover the same work without replacing its shelf identity."""
from argparse import ArgumentParser
import os
from pathlib import Path
from tempfile import TemporaryDirectory
from time import sleep
from urllib.parse import quote

from link_resolution_replay import site as replay
from source_replay import AUTHOR, BOOK, make_sources, request

SEARCH = '/find?name=' + quote(BOOK) + '&page=1'


def verify_deadlines(run, server, origin, calls, failure):
    # The worker limits rule execution to three seconds. Ordinary detail IO
    # has its own timeout, while repeated calls must not reset the rule clock.
    class Delayed(server.RequestHandlerClass):
        def do_GET(self):
            if self.path == '/slow':
                sleep(3.35)
            super().do_GET()

    server.RequestHandlerClass = Delayed
    server.routes['/slow'] = server.routes['/fast'] = dict(title=BOOK, writer=AUTHOR, toc='/list')
    server.routes['/list?k=100000'] = {'items': [{'title': '第一章', 'url': '/one'}]}
    spec = make_sources(origin)[1]
    spec['bookSourceUrl'] = origin + '/timeout'
    spec['ruleToc']['preUpdateJs'] = '''
        java.refreshTocUrl();
        var i = 0;
        while (i < 100000) i++;
        book.tocUrl += "?k=" + i;
    '''
    source, = run('import', sources=spec)['files']
    args = dict(source=source, url=origin + '/expired', refresh=True)
    assert len(run('toc', book_url=origin + '/slow', **args)) == 1
    calls('/slow', '/list?k=100000')
    spec['ruleToc']['preUpdateJs'] = 'for (;;) { java.refreshTocUrl(); }'
    assert run('import', sources=spec)['files'] == [source]
    failure('toc', 'SCRIPT_TIMEOUT', book_url=origin + '/fast', **args)
    calls('/fast')
    print('Slow network, script timeout and bounded duplicate requests passed')


def verify_shared_page(run, server, origin, calls):
    # A comic-style source links the work to a single detail + catalog page.
    # The script queries two independent documents without changing java's input.
    spec = make_sources(origin)[0]
    spec.update(bookSourceUrl=origin + '/comic', searchUrl=origin + '/comic-find',
                bookSourceComment='var linkPrefix = source.bookSourceUrl + "/read/";')
    spec['ruleSearch'] = dict(bookList='class.comic-list-item', name='class.comic-name@text',
                              author='class.comic-author@text', bookUrl='tag.a.0@href')
    spec['ruleBookInfo'] = dict(name='tag.h1@text', author='class.writer@text')
    spec['ruleToc'] = dict(preUpdateJs='java.reGetBook()', chapterName='title', chapterUrl='curl',
                           chapterList='''-@js:
        eval(String(source.bookSourceComment));
        var page = org.jsoup.Jsoup.parse(result);
        var links = page.select(".chapter-item a");
        var extra = org.jsoup.Jsoup.parse("<p>外部页面</p>");
        if (extra.selectFirst("p").text() !== "外部页面" || !java.getString("tag.h1@text"))
            throw Error("document scope");
        if (links.size() !== 2 || links.first().attr("href") !== links.get(0).attr("href"))
            throw Error("links");
        var chapters = [];
        for (var i in links) {
            chapters.push({title: links[i].text(), curl: linkPrefix + links[i].attr("href")});
        }
        chapters
    ''')
    server.routes['/comic-find'] = (
        f'<div class="comic-list-item"><a class="comic-name" href="/work">{BOOK}</a>'
        f'<span class="comic-author">{AUTHOR}</span></div>')
    server.routes['/work'] = (
        f'<h1>{BOOK}</h1><span class="writer">{AUTHOR}</span><div class="chapter-item">'
        '<a href="2">第二话</a><a href="1">第一话</a></div>')
    source, = run('import', sources=spec)['files']
    result = run('toc', source=source, book_url=origin + '/gone', url=origin + '/gone',
                 book_name=BOOK, book_author=AUTHOR, refresh=True)
    assert [(row['name'], row['url']) for row in result] == [
        ('第一话', origin + '/comic/read/1'), ('第二话', origin + '/comic/read/2')], result
    calls('/comic-find', '/work')
    print('Same-page HTML, source metadata, independent DOM selectors and reverse order passed')


def verify(command, server, origin):
    def run(op, **args):
        reply = request(command, op, **args)
        assert reply['ok'], (op, reply, server.calls)
        return reply['result']

    def calls(*expected):
        assert server.calls == list(expected), server.calls
        server.calls.clear()

    def failure(op, expected, **args):
        reply = request(command, op, **args)
        assert reply.get('errorCode') == expected, (op, reply, server.calls)

    items = [{'title': BOOK, 'writer': '同名书作者', 'url': '/wrong'},
             {'title': BOOK + '续集', 'writer': AUTHOR, 'url': '/sequel'}]
    first = {'title': '第一章', 'url': '/one'}
    second = {'title': '第二章', 'url': '/two'}
    server.routes.update({
        SEARCH: {'items': items},
        '/original': {'items': [first]},
        '/new/detail': {'title': BOOK, 'writer': AUTHOR, 'toc': 'list'},
        '/new/list': {'items': [first], 'next': 'page-2'},
        '/new/page-2': {'items': [second]},
        '/two': {'body': '新章正文'},
    })
    spec = make_sources(origin)[1]
    spec['searchUrl'] = origin + '/find?name={{key}}&page={{page}}'
    spec['ruleSearch']['bookUrl'] = '$.url@put:{edition:"$.edition"}'
    spec['ruleToc'].update(preUpdateJs='java.reGetBook()', nextTocUrl='$.next')
    spec['ruleContent']['content'] = '''@js:
        if (!book.bookUrl.endsWith("/new/detail") || !book.tocUrl.endsWith("/new/list"))
            throw Error("lost updated book");
        java.get("edition") + JSON.parse(result).body
    '''
    source, = run('import', sources=spec)['files']
    binding = dict(source=source, bookUrl=origin + '/expired', tocUrl=origin + '/original')
    saved = run('add_book', book=dict(binding, name=BOOK, author=AUTHOR))
    ref = dict(id=saved['id'], binding=saved['bindingId'])
    fields = dict(source=source, url=binding['tocUrl'], book_url=binding['bookUrl'],
                  book_name=BOOK, book_author=AUTHOR)
    old = run('toc', **fields)
    del server.routes['/original']
    calls('/original')

    items.append({'title': BOOK, 'writer': AUTHOR, 'url': '/new/detail', 'edition': '乙版'})
    updated = run('refresh_shelf_catalog', batch=True, **ref)
    assert updated['added'] == updated['unread'] == 1 and updated['total'] == 2, updated
    rows = run('toc', **fields)
    assert rows[:1] == old and rows[1]['url'] == origin + '/two', rows
    calls(SEARCH, '/new/detail', '/new/list', '/new/page-2')
    print('Expired book rediscovered by exact title and author, pagination and new chapter passed')

    # A result with the same title, a conflicting detail or an incomplete
    # replacement must never be committed to the last good snapshot.
    items.pop()
    failure('refresh_shelf_catalog', 'SOURCE_PARSE_FAILED', **ref)
    calls(SEARCH)
    items.append({'title': BOOK, 'writer': AUTHOR, 'url': '/other', 'edition': '丙版'})
    server.routes['/other'] = {'title': BOOK, 'writer': '另一作者', 'toc': '/bad'}
    failure('toc', 'SOURCE_PARSE_FAILED', refresh=True, **fields)
    calls(SEARCH, '/other')
    server.routes['/other']['writer'] = AUTHOR
    server.routes['/bad'] = {'items': [first], 'next': 'gone'}
    failure('toc', 'SOURCE_HTTP_FAILED', refresh=True, **fields)
    calls(SEARCH, '/other', '/bad', '/gone')
    assert run('toc', **fields) == rows
    book, = run('shelf')
    assert all(book[k] == value for k, value in binding.items())
    assert book['bindingId'] == ref['binding'] and book['unreadChapters'] == 1
    chapter = run('content', source=source, book_url=binding['bookUrl'], toc_url=binding['tocUrl'],
                  url=rows[1]['url'])
    assert chapter['body'] == '乙版新章正文', chapter
    calls('/two')
    print('Conflicts, partial refresh rollback, old binding and chapter variables passed')

    # JavaScript must see the new address before returning, even when
    # search itself redirected to a detail page.
    spec['bookSourceUrl'] = origin + '/redirect-source'
    spec['bookUrlPattern'] = '.*/new/detail'
    spec['ruleToc'].update(preUpdateJs='''<js>
        java.reGetBook();
        if (!book.bookUrl.endsWith("/new/detail") || !book.tocUrl.endsWith("/new/list"))
            throw Error("stale address");
        book.setTocUrl(book.tocUrl + "?signed=1");
    </js>''', nextTocUrl='''@js:
        if (!book.tocUrl.endsWith("/new/list?signed=1")) throw Error("lost signature");
        JSON.parse(result).next || []
    ''')
    server.redirects[SEARCH] = '/new/detail'
    server.routes['/new/list?signed=1'] = server.routes['/new/list']
    direct, = run('import', sources=spec)['files']
    assert run('toc', refresh=True, **dict(fields, source=direct)) == rows
    calls(SEARCH, '/new/detail', '/new/list?signed=1', '/new/page-2')

    spec['bookSourceUrl'] = origin + '/detail-source'
    spec['ruleToc']['preUpdateJs'] = '''@js:
        java.refreshTocUrl();
        java.refreshTocUrl();
        if (!book.tocUrl.endsWith("/new/list")) throw Error("old catalog");
        book.tocUrl += "?signed=1";
    '''
    renewed, = run('import', sources=spec)['files']
    renewed_fields = dict(fields, source=renewed, book_url=origin + '/new/detail')
    assert run('toc', refresh=True, **renewed_fields) == rows
    calls('/new/detail', '/new/list?signed=1', '/new/page-2')
    print('Direct search detail, synchronous URL reads and duplicate refresh coalescing passed')
    verify_shared_page(run, server, origin, calls)
    verify_deadlines(run, server, origin, calls, failure)
    return fields, rows


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    with TemporaryDirectory() as tmp:
        os.environ['KL_SOURCE_CACHE'] = tmp + '/private'
        os.environ['KL_SOURCE_SESSION'] = tmp + '/session'
        command = [str(parser.parse_args().worker.resolve()), tmp + '/state']
        with replay() as (server, origin):
            fields, expected = verify(command, server, origin)
        assert request(command, 'toc', **fields)['result'] == expected
        print('Offline reopen after server shutdown passed')
