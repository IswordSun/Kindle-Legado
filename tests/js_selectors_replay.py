"""Replay Legado's java.* document lookups through the actual worker."""
import argparse
from pathlib import Path
from tempfile import TemporaryDirectory

from source_chapter_title_replay import BOOK, html_source, title_server
from source_replay import KEYWORD, request


def verify(call, origin, routes):
    def result(op, **args):
        reply = call(op, **args)
        assert reply['ok'], (op, reply)
        return reply['result']

    spec = html_source(origin)
    routes['/title/search'] += (
        '<div class="result"><a class="name" href="another">另一封信</a>'
        '<span class="author">另一位作者</span></div>')
    spec['ruleSearch']['name'] = '@js:java.getString("@@a.name@text##另一封##第二封")'
    spec['ruleSearch']['author'] = (
        "@js:java.setContent(src); java.getElement('span.author').text()")
    spec['ruleBookInfo']['author'] = '@js:java.getElement(".author").first().text()'
    spec['ruleToc']['chapterName'] = (
        r'@css:.title@text@js:result.replace(/\[|。/g, "")'
        '.replace(/第.+?章/, java.toNumChapter(result))\n'
        r'##(章)(\S+)##$1 $2'
    )
    routes['/title/toc'] = ''.join(
        f'<div class="chapter"><a class="title" href="{url}">{title}</a></div>'
        for url, title in [('first', '第十二章远航。'), ('other', '第一千零二章 海风')])
    routes['/title/first'] = (
        '<h2>海上</h2><dl id="txt"><dd data-id="2">浪花<b>来了</b></dd>'
        '<dd data-id="1">海风</dd></dl><a class="next" href="tail">下页</a>')
    routes['/title/tail'] = '<h2>次页</h2><dl id="txt"><dd data-id="3">潮落</dd></dl>'
    spec['ruleContent'] = {
        'content': """@js:java.getElements('@@id.txt@dd').toArray()
            .sort((a,b) => a.attr('data-id') - b.attr('data-id'))
            .map(row => row.text()).join('\\n')""",
        'nextContentUrl': "@js:java.getElement('a.next').attr('href')",
        'title': "@css:h2@text@js:result + java.getStringList('#txt@dd@data-id').size()",
    }
    source, = result('import', sources=spec)['files']
    book, other = result('search', source=source, key=KEYWORD, page=1)
    assert book['name'] == BOOK and book['bookUrl'] == origin + '/title/book', book
    assert other['name'] == '第二封信' and other['author'] == '另一位作者', other
    info = result('detail', source=source, url=book['bookUrl'])
    assert info['author'] == '测试作者', info
    toc = result('toc', source=source, url=info['tocUrl'])
    assert [row['name'] for row in toc] == ['第12章 远航', '第1002章 海风'], toc
    first = dict(source=source, url=toc[0]['url'], next=toc[1]['url'])
    chapter = result('content', **first)
    assert chapter == {'body': '海风\n浪花来了\n潮落', 'chapterPageTitle': '海上2'}, chapter
    print('HTML search, detail, numbered TOC, sorted paragraphs, page links and title passed')

    cases = [
        ("""const a = java.getElement('#txt dd');
            [a.length, a.size(), a.get(0).ownText(), a.last().text(),
             a.select('b').text(), a.first().select('b').html(),
             a.first().tagName(), a.first().hasAttr('missing'),
             java.getElements('missing').isEmpty(), java.getString('text',a.last()),
             java.getString('data-id',a.first())].join('|')""",
         '2|2|浪花|海风|来了|来了|dd|false|true|海风|2'),
        ("""const doc = java.setContent('<a href="../book">甲</a><a href="../book">乙</a>', 'https://books.invalid/a/b');
            const links = doc.getStringList('a@href', null, true);
            [links.size(), links.get(0), doc.getString('a@href', null, true),
             doc.getString('a@text').split('\\n').join('-')].join('|')""",
         '1|https://books.invalid/book|https://books.invalid/book|甲-乙'),
        ("""const p = java.getStringList('@@id.txt@dd@data-id##2##二');
            [p.toArray().join(','), java.getString('@XPath://h2/text()'),
             java.getString('h2@text','<h2>临时</h2>'), java.getString('h2@text')].join('|')""",
         '二,1|海上|临时|海上'),
        ("""java.setContent({a:[{name:'灯塔'},{name:'落日'}],key:'帆'});
            [java.getString('key'), java.getString('$.a[0].name'),
             java.getStringList('$.a[*].name').join('-'), java.getElements('$.a')[1].name,
             java.getElement('$.a[0]').name, java.getString('$.key', '{"key":"岛"}'),
             java.getString('$.key'), java.getElement('$.a')[1].name].join('|')""",
         '帆|灯塔|灯塔-落日|落日|灯塔|岛|帆|落日'),
        ("""['前传 第两百三十章 入海', '第 ００９ 章', '第二〇二五章', '第壹仟零伍章',
             '第十章 尾声', '卷二', '第一千二章', '第十二万零三章'].map(java.toNumChapter).join('|')""",
         '第230章|第9章|第2025章|第1005章|第10章|卷二|第1200章|第120003章'),
    ]
    for i, (script, expected) in enumerate(cases):
        path = f'/title/probe-{i}'
        routes[path] = routes['/title/first']
        spec['ruleContent'] = {'content': '@js:' + script}
        assert result('import', sources=spec)['files'] == [source]
        body = result('content', source=source, url=origin + path)['body']
        assert body == expected, (i, body, expected)
    print('Element lists, XPath, scoped setContent, JSON, absolute URLs and chapter numbers passed')
    return first, chapter


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        command = [args.worker.resolve(), tmp]
        with title_server() as server:
            fields, expected = verify(lambda op, **kw: request(command, op, **kw),
                                      f'http://127.0.0.1:{server.server_port}', server.routes)
        assert request(command, 'content', cached_read=True, **fields)['result'] == expected
        print('Offline chapter and title passed')
