"""Compare book-source Java time helpers with Android's millisecond semantics."""
from argparse import ArgumentParser
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from rule_variables_replay import VariablePages, replay
from source_replay import AUTHOR, BOOK, KEYWORD, make_sources, request


# 2024-02-29 17:00:00.123 UTC. The same instant falls in March at UTC+8.
STAMP = 1709226000123
CHAPTERS = [
    ('第一章 海风', '2024-02-29 17:00:00.131\n2024-03-01 01:00:00.123\n2024-02-29 11:30:00.123'),
    ('第二章 来信', '2000/01/01 08:00\n2024/03/01 01:00\n2024-2-29T17:00:00.123Z'),
]
SCRIPT = """@js:
    var row = JSON.parse(result), time = row.time;
    var pattern = 'yyyy-MM-dd HH:mm:ss.SSS';
    (row.part == 1 ? [
        java.timeFormatUTC(time, pattern, 8),
        java.timeFormatUTC(time, pattern, 28800000),
        java.timeFormatUTC(time, pattern, -19800000)
    ] : [
        java.timeFormat(946684800000),
        java.timeFormat(time),
        java.timeFormatUTC(time, "yyyy-M-d'T'HH:mm:ss.SSS'Z'", 0)
    ]).join('\\n')"""

# Captured from the Chinese UI of Android 阅读 3.26101819.
FORMAT_SCRIPT = """@js:
var row=JSON.parse(result),t=row.time;
(row.part==1?[
java.timeFormatUTC(t,"EEE EEEE MMM MMMM a h:mm",0),
java.timeFormatUTC(t,"S SS SSS SSSS",0),
java.timeFormatUTC(t,"yy/M/d HH:mm:ss'' 100%",0),
java.timeFormatUTC(t,"HH:mm Z ZZZZ ZZZZZ",19800000)
]:[
java.timeFormatUTC(t,"X XX XXX Z ZZZZ ZZZZZ",0),
java.timeFormatUTC(t,"X XX XXX Z ZZZZ ZZZZZ",-19800000),
java.timeFormatUTC(String(t),"yyyyMMdd HH:mm",8),
java.timeFormatUTC(-1,"yyyy-MM-dd HH:mm:ss.SSS",0)
]).join('\\n')"""
FORMAT_LINES = [
    ['周四 星期四 2月 二月 下午 5:00', '1 12 123 1230', "24/2/29 17:00:00' 100%",
     '22:30 +0530 GMT+05:30 +05:30'],
    ['Z Z Z +0000 GMT+00:00 +00:00', '-05 -0530 -05:30 -0530 GMT-05:30 -05:30',
     '20240229 17:00', '1969-12-31 23:59:59.999'],
]


def source_rule(origin):
    spec = make_sources(origin)[1]
    spec['bookSourceName'] = '时间规则回放'
    spec['ruleContent']['content'] = SCRIPT
    for index, _ in enumerate(CHAPTERS, 1):
        VariablePages.routes[f'/json/chapter-{index}'] = {'time': STAMP, 'part': index}
    return spec


def verify(command, server, origin):
    def run(op, **fields):
        reply = request(command, op, **fields)
        assert reply['ok'], (op, reply)
        return reply['result']

    source, = run('import', sources=source_rule(origin))['files']
    hit, = run('search', source=source, key=KEYWORD, page=1)
    assert (hit['name'], hit['author']) == (BOOK, AUTHOR), hit
    book = run('detail', source=source, url=hit['bookUrl'])
    fields = dict(source=source, book_url=hit['bookUrl'])
    toc = run('toc', url=book['tocUrl'], **fields)
    assert [r['name'] for r in toc] == [name for name, _ in CHAPTERS], toc
    for row, (_, expected) in zip(toc, CHAPTERS):
        read = dict(fields, url=row['url'])
        result = run('content', **read)
        assert result['body'] == expected, result
    print('Android timestamps, local dates, offsets and quoted literals passed')
    verify_formats(run, origin)
    verify_metadata(run, origin)
    return read, result


def verify_formats(run, origin):
    spec = make_sources(origin)[1]
    base = origin + '/date'
    spec['bookSourceUrl'] = base
    spec['ruleContent']['content'] = FORMAT_SCRIPT
    source, = run('import', sources=spec)['files']
    for i, expected in enumerate(FORMAT_LINES, 1):
        VariablePages.routes[f'/date/part-{i}'] = {'time': STAMP, 'part': i}
        chapter = run('content', source=source, url=f'{base}/part-{i}', book_url=base + '/book')
        assert chapter['body'].splitlines() == expected, chapter
    print('Localized labels, fractional seconds, literal percent, numeric strings and time zones passed')

    spec['bookSourceUrl'] = origin + '/edges'
    spec['ruleContent']['content'] = """@js:
        [java.timeFormatUTC(new Date(1709226000123), "yyyyMMdd", 28800000),
         java.timeFormatUTC(0),
         java.timeFormatUTC(0, "'未闭合", 0) || '无效',
         java.timeFormatUTC(NaN, 'yyyy', 0) || '无效',
         java.timeFormatUTC(1e22, 'HH', 0) || '无效',
         java.timeFormatUTC(0, 'yyyy-MM-dd HH:mm:ss.SSS', 288000000)
        ].join('|')"""
    VariablePages.routes['/edges/first'] = {'time': STAMP}
    source, = run('import', sources=spec)['files']
    chapter = run('content', source=source, url=origin + '/edges/first', book_url=origin + '/edges/book')
    assert chapter['body'] == ('20240301|1970-01-01T00:00:00|无效|无效|无效|'
                               '1970-01-04 08:00:00.000'), chapter
    print('Date objects, default ISO time, malformed patterns and out-of-range input passed')


def verify_metadata(run, origin):
    # Real rules use both numeric strings in milliseconds and seconds * 1000.
    spec = make_sources(origin)[1]
    spec['bookSourceUrl'] = origin + '/dates'
    spec['ruleBookInfo'].update(
        kind="{{java.timeFormatUTC(java.getString('$.lastChapter.updateTime'),'yyyy-MM-dd',8)}}",
        intro="{{java.timeFormatUTC(java.getString('$.firstChapter.updateTime')*1000,'yyyy-MM-dd',8)}}")
    VariablePages.routes['/dates/book'] = {
        'title': BOOK, 'writer': AUTHOR, 'toc': 'toc',
        'lastChapter': {'updateTime': str(STAMP)},
        'firstChapter': {'updateTime': STAMP // 1000},
    }
    source, = run('import', sources=spec)['files']
    book = run('detail', source=source, url=origin + '/dates/book')
    assert book['kind'] == book['intro'] == '2024-02-29', book
    print('Book details with both styles of source timestamp passed')


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    with TemporaryDirectory() as tmp:
        os.environ['KL_SOURCE_CACHE'] = tmp + '/private'
        os.environ['KL_SOURCE_SESSION'] = tmp + '/session'
        command = ['env', 'TZ=CST-8', str(parser.parse_args().worker.resolve()), tmp + '/state']
        with replay() as (server, origin):
            fields, expected = verify(command, server, origin)
        assert request(command, 'content', cached_read=True, **fields)['result'] == expected
        print('Offline chapter passed')
