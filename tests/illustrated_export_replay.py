"""Export an illustrated serial offline, then read the EPUB as a new local book."""
import argparse
from base64 import b64decode
from io import BytesIO
import json
from pathlib import Path
from random import Random
from struct import pack
import subprocess
from tempfile import TemporaryDirectory
from xml.etree import ElementTree as ET
from zipfile import ZipFile
from zlib import compress, crc32, decompress

from shared_illustrations_replay import art_server, large_map, prepare_shared, run
from source_chapter_art_replay import art_source, make_art


def seed(command, server, origin):
    book, first, ref = prepare_shared(command, server, origin)
    server.images['/art/panel.png'] = large_map()
    server.routes['/art/first'] = (
        f'<h2>海图{origin}/art/heading.png</h2>' + server.routes['/art/first'])
    server.routes['/art/embedded'] = (
        '<article><p>原文写着〔插图〕。</p><img src="absent.png">'
        '<p>灯塔下。</p><img src="panel.png"><p>船又起航。</p></article>')
    second = dict(first, url=first['next'], next=first['url'])
    one, two = [run(command, 'content', **key, accept_image_refs=True) for key in (first, second)]
    assert 'chapterTitleImageBase64' in one and len(one['chapterImages']) == 4
    assert len(one['footnotes']['references']) == 1
    assert two['body'].count('〔插图〕') == 3 and len(two['chapterImages']) == 1
    return ref, first, second


def check_zip(data, repaired):
    with ZipFile(BytesIO(data)) as archive:
        assert archive.testzip() is None
        package = ET.fromstring(archive.read('book.opf'))
        resources = {item.get('href'): item.get('media-type')
                     for item in package.findall('.//{*}item') if item.get('media-type').startswith('image/')}
        chapters = [archive.read(f'chapter-{i}.xhtml').decode() for i in range(2)]
        paths = [[img.get('src') for img in ET.fromstring(html).findall('.//{*}img')] for html in chapters]
        assert [len(row) for row in paths] == [5, 1 + int(repaired)], paths
        heading, panel, light, repeat, again = paths[0]
        assert panel == repeat == again == paths[1][-1]
        assert len(resources) == 3 + int(repaired) and set(resources) == set(paths[0] + paths[1])
        assert archive.read(heading) == make_art() and archive.read(panel) == large_map()
        converted = archive.read(light)
        assert resources[light] == 'image/png' and converted.startswith(b'\x89PNG')
        # The source BMP is bottom-up. Compare all RGBA pixels, including the border.
        assert converted[16:26] == pack('>IIBB', 360, 96, 8, 6)
        gray = decompress(make_art(86)[41:-16])
        rgba = decompress(converted[41:-16])
        assert rgba == b''.join(b'\0' + b''.join(bytes((v, v, v, 255)) for v in gray[i+1:i+361])
                               for i in range(0, len(gray), 361))
        if repaired:
            assert archive.read(paths[1][0]) == make_art(49)
        first, second = chapters
        assert first.index(heading) < first.index('雨停了') < first.index(panel) < first.index('港口')
        assert first.index('noteref') < first.index('海面') < first.index(light) < first.index('小船')
        assert first.rindex(panel) < first.index('船上的人') and '〔插图〕' not in first
        assert '原文写着〔插图〕。' in second and second.count('〔插图〕') == (1 if repaired else 2)
        assert '避风的港湾' in archive.read('notes-0.xhtml').decode()
        for path in archive.namelist():
            if path.endswith(('.xhtml', '.opf')):
                text = archive.read(path).decode()
                assert '127.0.0.1' not in text and 'X-Title-Fixture' not in text and 'base64,' not in text


def check_result(result, repaired):
    assert result['exported'] == result['total'] == 2
    assert result['images'] == 6 + int(repaired) and result['missingImages'] == int(not repaired), result


def large_export(worker, root):
    def chunk(kind, data):
        return pack('>I', len(data)) + kind + data + pack('>I', crc32(kind + data))

    def picture(i):
        rng = Random(i)
        raw = b''.join(b'\0' + rng.randbytes(512) for _ in range(352))
        header = pack('>IIBBBBB', 512, 352, 8, 0, 0, 0, 0)
        return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', header) +
                chunk(b'IDAT', compress(raw, 1)) + chunk(b'IEND', b''))

    command = [str(worker), str(root / 'large')]
    with art_server() as (server, origin):
        spec = art_source(origin)
        spec['ruleContent']['content'] = '@css:article@html'
        server.routes['/art/toc'] = ''.join(
            f'<div class="chapter"><a class="title" href="c{i}">第{i+1}章</a></div>'
            for i in range(96))
        source, = run(command, 'import', sources=spec)['files']
        book = dict(name='图集', author='青禾', source=source, bookUrl=origin+'/art/book', tocUrl=origin+'/art/toc')
        saved = run(command, 'add_book', book=book)
        toc = run(command, 'toc', source=source, url=book['tocUrl'], book_url=book['bookUrl'])
        assert len(toc) == 96
        for i, chapter in enumerate(toc):
            server.routes[f'/art/c{i}'] = (
                f'<article>图说第{i}章<img src="a{i}.png">上图<img src="b{i}.png">下图</article>')
            server.images = {f'/art/a{i}.png': picture(i*2), f'/art/b{i}.png': picture(i*2+1)}
            run(command, 'content', source=source, url=chapter['url'], cache_only=True,
                book_url=book['bookUrl'], toc_url=book['tocUrl'])
    result = run(command, 'export_cached_book', id=saved['id'], binding=saved['bindingId'],
                 inbox=str(root / 'inbox'), format='epub')
    assert result['images'] == 192 and not result['missingImages'], result
    path = root / 'exports' / result['file']
    with ZipFile(path) as archive:
        assert sum(row.file_size for row in archive.infolist() if row.filename.endswith('.png')) > 32 * 1024**2
        for i in range(192):
            assert archive.read(f'image-{i}.png') == picture(i)
    print(f'Offline export of 96 chapters preserved all 192 distinct PNGs ({path.stat().st_size} bytes)')


def verify(worker, root, reader, font):
    inbox = root / 'inbox'
    (inbox / 'books').mkdir(parents=True)
    exports = root / 'exports'
    command = [str(worker), str(root / 'online')]
    progress = root / 'progress'
    progress.mkdir()

    def export(fmt):
        return run(command, 'export_cached_book', **ref, inbox=str(inbox), format=fmt)

    with art_server() as (server, origin):
        ref, first, second = seed(command, server, origin)
        position = progress / (ref['id'] + '.json')
        position.write_text(json.dumps(dict(version=1, source=first['source'], toc=first['toc_url'],
                                            chapter=first['url'], offset=12, px=42)))
        before = position.read_bytes()
        visits = server.visits.copy()
        partial = export('epub')
        partial_data = (exports / partial['file']).read_bytes()
        check_zip(partial_data, False)
        check_result(partial, False)
        assert visits == server.visits
        print('Missing illustration retained as text without suppressing later artwork')
        info = run(command, 'shelf_details', **ref, progress=str(progress), full_art=True)
        target, = info['artTargets']
        server.images['/art/absent.png'] = make_art(49)
        assert run(command, 'repair_illustrations', **ref, **target)['status'] == 'repaired'

    def snapshot():
        return {path: path.read_bytes() for path in (root / 'online').rglob('*')
                if path.suffix in ('.txt', '.notes', '.provenance')}

    original = snapshot()
    assert original
    text = (exports / export('txt')['file']).read_text()
    assert text.count('〔插图〕') == 7 and '避风的港湾' in text and '船又起航' in text
    complete = export('epub')
    full_data = (exports / complete['file']).read_bytes()
    check_zip(full_data, True)
    check_result(complete, True)
    assert (exports / partial['file']).read_bytes() == partial_data
    assert position.read_bytes() == before and snapshot() == original
    print('Offline re-export after repair preserved text, footnote, progress and previous file')

    (inbox / 'books' / 'offline.epub').write_bytes(full_data)
    local = [str(worker), str(root / 'offline')]
    assert run(local, 'import_local_books', inbox=str(inbox))['added'] == 1
    book, = run(local, 'shelf')
    toc = run(local, 'toc', source=book['source'], url=book['tocUrl'])
    contents = [run(local, 'content', source=book['source'], url=chapter['url'])
                for chapter in toc['chapters'][:2]]
    assert [len(page['images']) for page in contents] == [3, 2]
    assert '避风的港湾' in contents[0]['epubNotes'][0]['text']
    assert '船又起航' in b64decode(contents[1]['bodyBase64']).decode()
    print('EPUB imported offline with all distinct images and a working note')
    if reader:
        manifest = root / 'book.json'
        manifest.write_text(json.dumps(book))
        rendered = subprocess.run([str(reader), '--book', str(font), str(manifest), *local,
                                   str(root / 'position.json'), str(root / 'rendered.pgm')],
                                  text=True, capture_output=True, check=True, timeout=35)
        assert ' images=5\n' in rendered.stdout, rendered.stdout
        print('Native reader rendered five image placements in chapter one')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    parser.add_argument('--reader', type=Path)
    parser.add_argument('--font', type=Path)
    parser.add_argument('--large', action='store_true', help='export more than 32 MiB of distinct pictures')
    args = parser.parse_args()
    with TemporaryDirectory() as folder:
        verify(args.worker.resolve(), Path(folder), args.reader, args.font)
        if args.large:
            large_export(args.worker.resolve(), Path(folder))
