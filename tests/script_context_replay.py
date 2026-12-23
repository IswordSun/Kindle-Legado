"""Replay source rules that use real book and chapter fields, including whole-chapter cleanup."""
import argparse
import json
import os
import subprocess
import sys
from contextlib import contextmanager
from http.server import ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Thread

from source_replay import AUTHOR, BOOK, CHAPTERS, KEYWORD, ReplayHandler, make_routes, make_sources, request

NAME = '章节信息回放'


class ContextPages(ReplayHandler):
    routes = {
        **make_routes(),
        '/shared': {'body': '共用地址'},
        '/html/notes': '<article>开头重复</article><a rel="next" href="more">下一页</a>',
        '/html/more': ('<article><p>第二章尾部甲段<a role="doc-noteref" href="#n">1</a>后文。</p></article>'
                       '<aside id="n" role="doc-footnote">脚注内容</aside>'),
    }

    def do_GET(self):
        self.server.calls.append(self.path)
        super().do_GET()


for index, (title, body) in enumerate(CHAPTERS):
    ContextPages.routes['/json/toc']['items'][index]['paid'] = bool(index)
    ContextPages.routes[f'/json/chapter-{index+1}'] = {
        'body': f'重复标题{title}广告{BOOK}作者{AUTHOR}完毕{body}',
        'title': title, 'index': index,
    }


@contextmanager
def replay():
    with ThreadingHTTPServer(('127.0.0.1', 0), ContextPages) as server:
        server.calls = []
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server, f'http://127.0.0.1:{server.server_port}'
        finally:
            server.shutdown()
            thread.join()


def source_rule(origin):
    spec = make_sources(origin)[1]
    spec['bookSourceName'] = NAME
    spec['ruleContent'] = {
        'content': """@js:(function(){
            var page = JSON.parse(result);
            if (page.title != chapter.title || title != chapter.title || page.index != chapter.index)
                return '章节信息不符 ' + [chapter.title,title,chapter.index].join('|');
            return page.body;
        })()""",
        'replaceRegex': '##重复标题{{chapter.title}}广告{{book.name}}作者{{book.author}}完毕',
    }
    return spec


def verify(command, server, origin):
    def run(op, **fields):
        response = request(command, op, **fields)
        assert response['ok'], (op, response)
        return response['result']

    spec = source_rule(origin)
    source, = run('import', sources=spec)['files']
    hit, = run('search', source=source, key=KEYWORD, page=1)
    book = run('detail', source=source, url=hit['bookUrl'])
    assert (book['name'], book['author']) == (BOOK, AUTHOR), book
    work = dict(source=source, book_url=hit['bookUrl'], book_name=BOOK, book_author=AUTHOR)
    toc = run('toc', **work, url=book['tocUrl'])
    assert [c['name'] for c in toc] == [title for title, _ in CHAPTERS], toc
    for i, chapter in enumerate(toc):
        fields = dict(**work, toc_url=book['tocUrl'], url=chapter['url'],
                      chapter_name=chapter['name'], chapter_index=i, next=toc[1-i]['url'])
        expected = {'body': CHAPTERS[i][1]}
        actual = run('content', **fields)
        assert actual == expected, actual
    print('Chapter name, title, index, book name, author and whole-chapter templates passed')
    assert '/json/chapter-1' in server.calls and '/json/chapter-2' in server.calls, server.calls
    diagnosis = run('test_source', source=source, key=KEYWORD)
    assert (diagnosis['passed'], diagnosis['failure']) == (4, None), diagnosis
    verify_isolation(run, origin)
    verify_notes(command, run, origin)
    return fields, expected


def verify_isolation(run, origin):
    spec = make_sources(origin)[1]
    spec['bookSourceName'] = '同名书回放'
    spec['bookSourceUrl'] = origin + '/shared-source'
    spec['ruleToc']['formatJs'] = 'book.name + "/" + book.author + "/" + title'
    spec['ruleContent'] = {'content': """@js:[book.name, book.author, chapter.title, title,
        chapter.index, chapter.isVip, chapter.url, nextChapterUrl, JSON.parse(result).body].join('|')"""}
    source, = run('import', sources=spec)['files']
    cases = []
    for i, author in enumerate((AUTHOR, '另一位作者')):
        work = dict(source=source, book_url=f'{origin}/work{i}', book_name=BOOK, book_author=author)
        toc = run('toc', url=origin + '/json/toc', **work)
        chapter = f'{BOOK}/{author}/{CHAPTERS[i][0]}'
        assert toc[i]['name'] == chapter, toc
        fields = dict(**work, toc_url=origin + '/json/toc', url=origin + '/shared', chapter_name=chapter,
                      chapter_index=i, chapter_vip=bool(i), next=toc[1-i]['url'])
        expected = '|'.join([BOOK, author, chapter, chapter, str(i), str(bool(i)).lower(),
                             fields['url'], fields['next'], '共用地址'])
        assert run('content', **fields)['body'] == expected
        cases.append((fields, expected))
    for fields, expected in cases:
        assert run('content', cached_read=True, **fields)['body'] == expected
    print('Catalog names, VIP flags, wrap-around URL and isolated caches for two authors passed')


def verify_notes(command, run, origin):
    spec = make_sources(origin)[0]
    spec['ruleContent'].update(content='@css:article@text', nextContentUrl='@css:a[rel=next]@href',
                               replaceRegex=r'##开头重复\s*{{chapter.title + "尾部"}}')
    source, = run('import', sources=spec)['files']
    fields = dict(source=source, book_url=origin + '/html/book', url=origin + '/html/notes',
                  chapter_name='第二章', chapter_index=1, next=origin + '/html/notes')
    chapter = run('content', **fields)
    assert 'footnotes' in chapter, chapter
    ref, = chapter['footnotes']['references']
    assert chapter['body'].startswith('甲段1后文'), chapter
    assert chapter['body'].encode()[ref['start']:ref['end']] == b'1' and '脚注内容' in ref['text'], ref
    spec['ruleContent']['replaceRegex'] = '##{{throw new Error("invalid cleanup")}}'
    assert run('import', sources=spec)['files'] == [source]
    failed = request(command, 'content', refresh=True, **fields)
    assert failed.get('errorCode') == 'SOURCE_SCRIPT_FAILED', failed
    assert run('content', cached_read=True, **fields) == chapter
    print('Two-page cleanup, footnote offsets and failed refresh preserving the cache passed')


def native_rule(origin):
    spec = source_rule(origin)
    spec['ruleToc'].update(isVip='$.paid', formatJs=f"""
        if (book.name != '{BOOK}' || book.author != '{AUTHOR}') throw new Error("missing work");
        title
    """)
    spec['ruleContent']['content'] = spec['ruleContent']['content'].replace(
        'return page.body;', """
            var next = '/json/chapter-' + (page.index === 0 ? 2 : 1);
            if (chapter.isVip !== (page.index === 1) || !nextChapterUrl.endsWith(next))
                throw new Error("missing chapter fields");
            return page.body;
        """)
    return spec


def verify_native(worker, program, font=None):
    with TemporaryDirectory() as tmp, replay() as (server, origin):
        root = Path(tmp)
        state = str(root / 'state')
        command = [worker, state]
        spec = native_rule(origin)
        source, = request(command, 'import', sources=spec)['result']['files']
        diagnosis = request(command, 'test_source', source=source, key=KEYWORD)['result']
        assert diagnosis['passed'] == 4 and diagnosis['chapter'] == CHAPTERS[0][0], diagnosis
        server.calls.clear()
        book_url, toc_url = origin + '/json/book', origin + '/json/toc'
        if font:
            manifest = root / 'book.json'
            manifest.write_text(json.dumps(dict(source=source, bookUrl=book_url, tocUrl=toc_url,
                                                name=BOOK, author=AUTHOR)))
            args = [program, '--book', font, manifest, worker, state, root / 'position.json', root / 'page.pgm']
        else:
            args = [program, worker, state, root, source, book_url, toc_url, BOOK, AUTHOR]
        result = subprocess.run(args, text=True, capture_output=True, timeout=45)
        assert not result.returncode, (result.stdout, result.stderr)
        if font:
            assert (root / 'page.pgm').stat().st_size > 100
        for i, (_, body) in enumerate(CHAPTERS[:1] if font else CHAPTERS, start=1):
            path = f'/json/chapter-{i}'
            assert path in server.calls, server.calls
            cached = request(command, 'content', source=source, book_url=book_url, toc_url=toc_url,
                             url=origin + path, cached_read=True)
            assert cached.get('result') == {'body': body}, cached
        print('Native reader passed' if font else 'Native background queue passed')


def verify_queue(worker):
    repo = Path(__file__).resolve().parents[1]
    with TemporaryDirectory() as tmp:
        program = Path(tmp) / 'queue'
        link = '-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections'
        subprocess.run([os.environ.get('CC', 'cc'), '-O1', '-Inative', '-Inative/core',
                        '-ffunction-sections', '-fdata-sections', link, 'tests/script_context_download.c',
                        'native/book.c', 'native/worker.c', 'native/downloads.c',
                        'native/core/protocol/json_util.c', 'native/core/reader/reader.c', '-o', program],
                       cwd=repo, check=True)
        verify_native(worker, program)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    parser.add_argument('--reader', type=Path)
    parser.add_argument('--font', type=Path)
    args = parser.parse_args()
    if bool(args.reader) != bool(args.font):
        parser.error('--reader and --font are used together')
    if args.reader:
        verify_native(args.worker.resolve(), args.reader.resolve(), args.font.resolve())
        verify_queue(args.worker.resolve())
    with TemporaryDirectory() as tmp:
        command = [str(args.worker.resolve()), tmp]
        with replay() as (server, origin):
            fields, expected = verify(command, server, origin)
        assert request(command, 'content', cached_read=True, **fields)['result'] == expected
        print('Offline reopening passed')
