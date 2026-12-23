"""Exercise Jsoup navigation, edits and generated links through the chapter cache."""
from argparse import ArgumentParser
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from link_resolution_replay import site as replay
from source_replay import make_sources, request


def verify(command, server, origin):
    def run(op, **args):
        reply = request(command, op, **args)
        assert reply['ok'], (op, reply, server.calls)
        return reply['result']

    spec = make_sources(origin)[0]
    spec['ruleContent'] = dict(
        nextContentUrl='@css:a.next@href',
        content=r'''@js:
            var doc = org.jsoup.Jsoup.parse(result);
            var article = doc.select('article');
            var box = article.first();
            var body = doc.body();
            doc.select('h1, .notice').remove();
            var scripts = box.select('script,style,iframe');
            for (var i = 0; i < scripts.size(); ++i) scripts.get(i).remove();
            article.select('aside').remove();
            if (article.html().includes('干扰') || body.text().includes('干扰') ||
                doc.select('aside b').size() || doc.html().includes('干扰') ||
                String(box).includes('干扰') || doc.select('h1').first() !== null)
                throw Error('stale content');
            if (!java.getString('h1@text')) throw Error('modified original');
            article.select('p').map(p => p.text()).join('\n')
        ''')
    server.routes['/first'] = (
        '<h1>干扰</h1><article><p>一盏灯。<span class="notice">干扰</span></p>'
        '<script>干扰</script><style>干扰</style><aside><b>干扰</b></aside>'
        '<p>两封信。</p><script>干扰</script></article><a class="next" href="/tail">下页</a>')
    server.routes['/tail'] = (
        '<h1>干扰</h1><article><iframe>干扰</iframe><p>船进港了。</p></article>')
    source, = run('import', sources=spec)['files']
    fields = dict(source=source, book_url=origin + '/book', url=origin + '/first', next=origin + '/chapter-2')
    chapter = run('content', **fields)
    assert chapter['body'] == '一盏灯。\n两封信。\n船进港了。', (chapter, server.calls)
    assert server.calls == ['/first', '/tail'], server.calls
    print('Document, element and batch cleanup across chapter pages passed')

    def check(path, markup, script, expected):
        server.routes[path] = markup
        spec['ruleContent'] = {'content': '@js:var doc = org.jsoup.Jsoup.parse(result);\n' + script}
        assert run('import', sources=spec)['files'] == [source]
        body = run('content', source=source, url=origin + path)['body']
        assert body == expected, (path, body, expected)

    check('/same', '<section><i>同文</i><i>同文</i></section><footer><i>同文</i></footer>', '''
        var other = org.jsoup.Jsoup.parse(result);
        var section = doc.selectFirst('section');
        var copy = section.select('i').last();
        copy.remove();
        copy.remove();
        section.select('.missing').select('i').remove();
        if (section.html() !== '<i>同文</i>') throw Error('unexpected markup');
        [section.text(), doc.select('footer i').text(), doc.select('i').size(),
         other.select('i').size(), copy.text(), java.getStringList('i@text').size()].join('|')
    ''', '同文|同文|2|3|同文|3')
    check('/scopes', '<main><div><b data-x="1">甲</b><b data-x="2">乙</b></div></main>', '''
        var all = doc.select('main,div').select('b');
        if (all.size() !== 2 || all.last().attr('DATA-X') !== '2') throw Error('overlap');
        all.eq(0).remove();
        var kept = doc.selectFirst('main').select('b:first-child');
        [kept.attr('data-x'), kept.text(), doc.select('b').size(), doc.body().text()].join('|')
    ''', '2|乙|1|乙')
    print('Identical siblings, independent documents, detached nodes and live CSS passed')

    check('/family', '<div><section><b>甲</b>空白<!--间隔--><b>甲</b><i>尾</i></section></div>', '''
        var nodes = doc.select('section b'), first = nodes.first(), second = nodes.last();
        var parent = second.parent(), ancestors = second.parents();
        if (parent !== doc.selectFirst('section') || ancestors.first() !== parent ||
            ancestors.last() !== doc.body() || !ancestors.contains(doc.selectFirst('div')) ||
            ancestors.contains(org.jsoup.Jsoup.parse(result).selectFirst('div')) ||
            parent.children().get(second.elementSiblingIndex() - 1) !== first ||
            first.previousElementSibling() !== null || first.nextElementSibling() !== second ||
            second.previousElementSibling() !== first || parent.child(1) !== second ||
            second.siblingElements().size() !== 2) throw Error('tree navigation');
        first.remove();
        if (first.parent() !== null || first.parents().size() || second.elementSiblingIndex() !== 0 ||
            second.previousElementSibling() !== null) throw Error('stale sibling');
        parent.text('新<文>&字');
        [parent.html(), second.text(), parent.children().size(), second.parents().size()].join('|')
    ''', '新&lt;文&gt;&amp;字|甲|0|0')
    print('Parents, sibling positions, node identity and text replacement passed')

    check('/nested', '<article><p>潮来</p><p>潮去</p></article><p>归航</p>', '''
        var rows = doc.select('article,p');
        for (var prev = rows.first(), i = 1; i < rows.size(); i++) {
            if (rows.get(i).parents().contains(prev)) rows.remove(i--);
            else prev = rows.get(i);
        }
        [rows.size(), rows.last().text(), doc.select('article p').size()].join('|')
    ''', '2|归航|2')
    print('Removing nested matches from a result list leaves the original children intact')

    check('/attributes', '<article><img id="old" class="lazy" src="/blank" data-src="/art">'
          '<img src="/other"><a href="/next">下页</a></article>', '''
        var other = org.jsoup.Jsoup.parse(result);
        var images = doc.select('img'), first = doc.selectFirst('#old.lazy');
        first.attr('SRC', first.attr('data-src')).removeAttr('data-SRC')
             .attr('class', 'ready').attr('id', 'cover');
        if (images.attr('src') !== '/art' || doc.select('#old,.lazy,[data-src]').size() ||
            doc.select('#cover.ready[src="/art"]').size() !== 1) throw Error('stale selector');
        images.attr('alt', '山&"海').attr('hidden', true).removeAttr('src');
        if (images.hasAttr('src') || !images.hasAttr('hidden') ||
            doc.select('article img[alt][hidden]').size() !== 2 ||
            !doc.html().includes('山&amp;&quot;海')) throw Error('batch update');
        images.attr('hidden', false);
        if (doc.select('[hidden]').size() || doc.select('aside').attr('x','y').size())
            throw Error('boolean or empty selection');
        var link = doc.selectFirst('a');
        link.attr('href', '/fixed');
        [java.getString('href', link), other.select('a').attr('href'), java.getString('a@href'),
         images.last().attr('alt')].join('|')
    ''', '/fixed|/next|/next|山&"海')
    print('Lazy image attributes, batch changes, selectors, escaping and isolation passed')

    # Search returns an Elements collection. The TOC returns a normal JS
    # array holding the same nodes after rewriting their chapter addresses.
    catalog = make_sources(origin)[0]
    catalog.update(bookSourceUrl=origin + '/rewrite', searchUrl=origin + '/rewrite-find')
    catalog['ruleSearch'] = dict(
        bookList='''@js:var list = org.jsoup.Jsoup.parse(result).select("a");
            list.attr("href", "/rewrite-book")''', name='@text', bookUrl='@href')
    catalog['ruleToc'] = dict(
        chapterList='''@js:var links = org.jsoup.Jsoup.parse(result).select('li a'), rows = [];
            for (var i = 0; i < links.size(); i++) {
                var link = links.get(i);
                link.attr("href", "../read/" + link.attr("data-id") + ".html");
                rows.push(link);
            }
            rows''', chapterName='@text', chapterUrl='@href')
    server.routes['/rewrite-find'] = '<a href="/expired">潮汐</a>'
    server.routes['/rewrite-book'] = '<h1>潮汐</h1><a class="toc" href="/catalog/list">目录</a>'
    server.routes['/catalog/list'] = (
        '<ul><li><a href="/old" data-id="17">第一章</a></li>'
        '<li><a href="/old" data-id="19">第二章</a></li></ul>')
    server.routes['/read/17.html'] = '<article>第一章正文。</article>'
    rewritten, = run('import', sources=catalog)['files']
    hit, = run('search', source=rewritten, key='潮汐', page=1)
    assert hit['name'] == '潮汐' and hit['bookUrl'] == origin + '/rewrite-book', hit
    info = run('detail', source=rewritten, url=hit['bookUrl'])
    entries = run('toc', source=rewritten, url=info['tocUrl'], book_url=hit['bookUrl'])
    assert [(v['name'], v['url']) for v in entries] == [
        ('第一章', origin + '/read/17.html'), ('第二章', origin + '/read/19.html')], entries
    assert run('content', source=rewritten, url=entries[0]['url'])['body'] == '第一章正文。'
    assert server.calls[-4:] == ['/rewrite-find', '/rewrite-book', '/catalog/list', '/read/17.html']
    print('Node collections and edited TOC links through search, detail and reading passed')

    catalog['ruleToc']['chapterList'] = '''@js:
        var links = org.jsoup.Jsoup.parseBodyFragment(result).select('li span');
        links.sort((a,b) => a.parent().attr('data-id') - b.parent().attr('data-id'));
        var rows = new org.jsoup.select.Elements();
        for (var i = 0; i < links.size(); ++i) {
            var item = links.get(i), a = new org.jsoup.nodes.Element('a');
            a.attr('href', '../read/' + item.parent().attr('data-id') + '.html').text(item.text());
            if (a.parent() !== null || !rows.add(a)) throw Error('new link');
        }
        rows'''
    server.routes['/catalog/cards'] = (
        '<ul><li data-id="19"><span>第二章</span></li>'
        '<li data-id="17"><span>第一章</span></li></ul>')
    assert run('import', sources=catalog)['files'] == [rewritten]
    rebuilt = run('toc', source=rewritten, url=origin + '/catalog/cards', book_url=hit['bookUrl'])
    assert [(v['name'], v['url']) for v in rebuilt] == [(v['name'], v['url']) for v in entries], rebuilt
    print('Sorting fragments by parent attributes and constructing chapter links passed')

    check('/generated', '<p>目录</p>', '''
        var rows = new org.jsoup.select.Elements();
        for (var i = 0; i < 4096; ++i) {
            var link = new org.jsoup.nodes.Element("a");
            rows.add(link.attr("href", "/read/" + i).text("第" + i + "章"));
        }
        var detached = doc.createElement("A").text("额外条目");
        if (doc.select("a").size() || detached.parent() || rows.contains(detached) ||
            rows.first().attr("href") !== "/read/0") throw Error("mixed documents");
        [rows.size(), rows.last().text(), detached.tagName()].join("|")
    ''', '4096|第4095章|a')
    print('4,096 independent chapter links within one script budget passed')

    check('/attribute-limits', '<p>正文</p>', '''
        var p = doc.selectFirst('p'), chunk = 'a'.repeat(262144), count = 0;
        try {
            for (; count < 65; ++count) p.attr('data-' + count, chunk);
        } catch (e) {
            if (!String(e).includes('parsed document budget exceeded')) throw e;
        }
        if (!count || count === 65 || p.hasAttr('data-' + count)) throw Error('budget');
        p.removeAttr('data-0').attr('data-test', 'OK');
        try { p.attr('invalid name', 'bad'); } catch (e) {}
        if (p.hasAttr('invalid name')) throw Error('invalid key');
        p.attr('data-test')
    ''', 'OK')
    print('Native attribute budget and rejected edits passed')

    check('/table', '<div id="article"><p>夜色。</p><p>关闭阅读模式</p>'
          '<table><tbody><tr><td>提示</td></tr></tbody></table>'
          '<p>内容未加载完成</p><p>归人。</p></div>', '''
        var box = org.jsoup.Jsoup.parse(result).selectFirst('#article');
        box.select("tbody").remove();
        box.select("p:matchesOwn(内容未加载完成|关闭阅读模式)").remove();
        box.html()
    ''', '夜色。\n归人。')
    print('Table and text filters with HTML chapter output passed')

    check('/long', '<article>' + '<span>提示</span>' * 1200 + '<p>正文。</p></article>', '''
        var a = doc.selectFirst('article');
        var hints = a.select('span');
        if (hints.size() !== 1200) throw Error('missing nodes');
        hints.remove();
        [a.text(), a.select('span').size()].join('|')
    ''', '正文。|0')
    print('Large batch cleanup passed')

    check('/budget', '<p>原始页面</p>', '''
        var docs = [], denied = false, data = '<p>' + 'x'.repeat(262144) + '</p>';
        try {
            for (var i = 0; i < 65; ++i) docs.push(org.jsoup.Jsoup.parse(data));
        } catch (e) {
            if (!String(e).includes('parsed document budget exceeded')) throw e;
            denied = true;
        }
        if (!denied || !docs.length) throw Error('unexpected document budget');
        docs.length = 0;
        var nextDoc = org.jsoup.Jsoup.parse(data);
        [doc.text(), nextDoc.selectFirst('p').text().length].join('|')
    ''', '原始页面|262144')
    print('Live document budget and recovery passed')
    return fields, chapter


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
        print('Offline reopen after server shutdown passed')
