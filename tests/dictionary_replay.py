"""Exercise local imports with the same native lookup and review code used on Kindle."""
from pathlib import Path
import argparse
import gzip
import os
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
from source_replay import request


def star_fixture(wide):
    # Main index sorted by term, definitions deliberately out of order.
    head = ("StarDict's dict ifo file\nversion=3.0.0\nwordcount=4\n"
            "synwordcount=6\nbookname=航海\nsametypesequence=h\n"
            f"idxoffsetbits={64 if wide else 32}\n").encode()
    words = [('a' * 81, '过长'), ('beacon', '<b>灯塔</b>'), ('light', '光亮'), ('torch', '火炬')]
    body = b''.join(s.encode() for _, s in reversed(words))
    idx = b''.join(w.encode() + b'\0' + struct.pack('>QI' if wide else '>II',
                   body.index(s.encode()), len(s.encode())) for w, s in words)
    # Word numbers in a .syn file are always 32-bit, even for wide .idx.
    aliases = [('BEACON', 1), ('coast', 0), ('flare', 1), ('flare', 3), ('lamp', 2), ('灯火', 3)]
    syn = b''.join(w.encode() + b'\0' + struct.pack('>I', i) for w, i in aliases)
    if wide:
        return {'ifo': head, 'idx.gz': gzip.compress(idx), 'dict.dz': gzip.compress(body), 'syn': syn}
    return {'ifo': head, 'idx': idx, 'dict': body, 'syn': syn}


def large_fixture(folder, aliases=True):
    folder.mkdir(parents=True, exist_ok=True)
    count = 400000
    (folder / 'Large.ifo').write_text(
        "StarDict's dict ifo file\nversion=3.0.0\nbookname=Large\nsametypesequence=m\n"
        f"wordcount={count}\nsynwordcount={100000 if aliases else 0}\n"
        f"idxoffsetbits={64 if aliases else 32}\n")
    with (folder / 'Large.idx').open('wb') as idx, (folder / 'Large.dict').open('wb') as data:
        for i in range(count):
            meaning = f'meaning{i:06d}'.encode()
            idx.write(f'word{i:06d}\0'.encode() + struct.pack('>QI' if aliases else '>II',
                      i * len(meaning), len(meaning)))
            data.write(meaning)
    if aliases:
        with (folder / 'Large.syn').open('wb') as syn:
            for i in range(100000):
                syn.write(f'alias{i:05d}\0'.encode() + struct.pack('>I', count - 1 - i * 4))


def exercise(worker, root, maximum=False):
    command = [worker, root / 'data/source-state']
    command[1].mkdir(parents=True)
    inbox = root / 'inbox/dictionaries'
    inbox.mkdir(parents=True)
    builtin = root / 'cedict.tsv'
    builtin.write_text('海风\tsea breeze\n长句的\tlong sentence\n')
    probe = root / 'read'
    native = Path(__file__).resolve().parents[1] / 'native'
    units = ['dictionary.c', 'book.c', 'reader_script.c', 'core/reader/reader.c',
             'core/reader/layout.c', 'core/protocol/json_util.c']
    subprocess.run([os.getenv('CC', 'cc'), '-std=c11', '-D_POSIX_C_SOURCE=200809L',
                    '-O1', '-ffunction-sections', '-fdata-sections',
                    '-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections',
                    '-I', native, '-I', native/'core', Path(__file__).with_name('dictionary.c'),
                    *[native/name for name in units], '-o', probe], check=True)

    def call(action, key=None, good=True):
        reply = request(command, 'dictionary', action=action, id=key)
        assert reply['ok'] == good, reply
        return reply.get('result')

    def read(mode):
        subprocess.run([probe, command[1], builtin, mode], check=True)

    assert not call('list')['items']
    (inbox / '词.tsv').write_text('\ufeff海风\t第一义\r\nOne word\t词语\n海风\t第二义\n坏行\n')
    (inbox / '汉语.u8').write_text('# comments\n辭典 词典 [ci2 dian3] /dictionary/\n')
    (inbox / '.hidden.txt').write_text('ignored')
    (inbox / 'ignore.txt').symlink_to(builtin)
    (inbox / 'English.ifo').write_text("StarDict's dict ifo file\nwordcount=1\nbookname=English\nsametypesequence=th\n")
    body = 'phonetic\x00<b>灯塔</b>'.encode()
    idx = b'lighthouse\0' + struct.pack('>II', 0, len(body))
    (inbox / 'English.idx.gz').write_bytes(gzip.compress(idx))
    (inbox / 'English.dict.dz').write_bytes(gzip.compress(body))
    names = {r['name']: r['id'] for r in call('browse')['items']}
    assert names.keys() == {'词.tsv', '汉语.u8', 'English.ifo'}
    call('import', '../', False)
    tsv = names['词.tsv']
    r = call('import', tsv)
    assert r['skipped'] == 1 and r['items'][0]['count'] == 3
    for key in ['汉语.u8', 'English.ifo']:
        call('import', names[key])
    entries = call('prefer', tsv)['items']
    assert len(entries) == 3 and entries[0]['id'] == tsv
    (inbox / '词.tsv').write_bytes(b'\xff\x00')
    call('import', tsv, False)
    (inbox / 'English.dict.dz').write_bytes(gzip.compress(b'short'))
    call('import', names['English.ifo'], False)
    assert call('list')['items'] == entries
    read('auto')
    assert call('auto')['manual']
    read('manual')
    assert not call('enable', tsv)['items'][0]['enabled']
    read('disabled')
    assert request(command, 'storage', action='backup')['ok']
    assert len(call('remove', tsv)['items']) == 2
    assert (inbox / '词.tsv').exists()
    read('removed')
    vocabulary = command[1] / 'vocabulary'
    saved = {word.name: word.read_bytes() for word in vocabulary.glob('*.json')}
    assert len(saved) == 4
    for name in saved:
        (vocabulary / name).unlink()
    assert request(command, 'storage', action='restore')['ok']
    assert saved == {word.name: word.read_bytes() for word in vocabulary.glob('*.json')}
    assert call('list')['manual'] and call('enable', tsv)['items'] == entries
    read('restored')
    print('StarDict, CC-CEDICT, TSV, damaged replacement, priority, deduplication, auto/manual saves, review and restore passed')

    def find(name):
        return next(r['id'] for r in call('browse')['items'] if r['name'] == name)

    for wide in (False, True):
        for path in inbox.glob('Star.*'):
            path.unlink()
        files = star_fixture(wide)
        for ext, data in files.items():
            (inbox / ('Star.' + ext)).write_bytes(data)
        key = find('Star.ifo')
        result = call('import', key)
        assert result['skipped'] == 2 and result['items'][0]['count'] == 7, result
        read('aliases')
    dictionary_dir = command[1] / 'dictionaries'
    before = {file.name: file.read_bytes() for file in dictionary_dir.iterdir()}
    for ext, invalid in [
        ('syn', None),
        ('syn', files['syn'][:-1]),
        ('syn', files['syn'] + b'new\0' + bytes(4)),
        ('syn', files['syn'][:-4] + struct.pack('>I', 4)),
        ('syn', b'\xff' + files['syn'][1:]),
        ('ifo', files['ifo'].replace(b'synwordcount=6', b'synwordcount=500000')),
        ('ifo', files['ifo'].replace(b'bits=64', b'bits=128')),
        ('idx.gz', gzip.compress(gzip.decompress(files['idx.gz'])[:-12] + b'\xff' * 8 + struct.pack('>I', 3))),
    ]:
        path = inbox / ('Star.' + ext)
        if invalid is None:
            path.unlink()
        else:
            path.write_bytes(invalid)
        reply = request(command, 'dictionary', action='import', id=key)
        assert not reply['ok'], reply
        if ext == 'syn':
            assert reply['errorCode'] == ('DICTIONARY_SYN_MISSING' if invalid is None else 'DICTIONARY_SYN_INVALID')
        if ext == 'ifo' and b'synwordcount=500000' in invalid:
            assert reply['errorCode'] == 'DICTIONARY_ENTRY_LIMIT'
        path.write_bytes(files[ext])
        assert {f.name: f.read_bytes() for f in dictionary_dir.iterdir()} == before
    assert request(command, 'storage', action='backup')['ok']
    call('remove', key)
    for path in inbox.glob('Star.*'):
        path.unlink()
    assert request(command, 'storage', action='restore')['ok']
    read('alias-saved')
    print('StarDict 32/64-bit offsets, aliases, skipped ordinals, multiple senses, invalid updates and restore passed')
    if maximum:
        large_fixture(inbox)
        result = call('import', find('Large.ifo'))
        assert result['items'][0]['count'] == 500000 and not result['skipped']
        # Check every definition, including aliases that point backwards
        # across the full data file, without buffering the entire index.
        with (dictionary_dir / result['items'][0]['file']).open('rb') as data:
            magic, table, count = struct.unpack('<4sII', data.read(12))
            assert magic == b'KLD1' and count == 500000
            for i in range(400000):
                row = f'word{i:06d}\tmeaning{i:06d}'.encode()
                assert data.read(len(row)) == row, i
            for i in range(100000):
                row = f'alias{i:05d}\tmeaning{399999 - 4*i:06d}'.encode()
                assert data.read(len(row)) == row, i
            assert data.tell() == table
            # Independently verify the sorted KLD1 lookup table. Both generated
            # keys are ten bytes long, making every record exactly 24 bytes.
            seen = bytearray(count)
            previous = (0, 0, 0)
            for _ in range(count):
                entry = struct.unpack('<QII', data.read(16))
                assert entry >= previous, entry
                previous = entry
                digest, offset, length = entry
                i, within = divmod(offset - 12, 24)
                assert length == 24 and within == 0 and 0 <= i < count and not seen[i], entry
                seen[i] = 1
                key = f'word{i:06d}' if i < 400000 else f'alias{i - 400000:05d}'
                expected = 14695981039346656037
                for byte in key.encode():
                    expected = (expected ^ byte) * 1099511628211 & 0xffffffffffffffff
                assert digest == expected, (key, entry)
            assert not data.read(1)
        read('maximum')
        print('400,000 headwords and 100,000 aliases passed')

        # A sparse input tests the last permitted bytes without generating a
        # half-gigabyte fixture. A high offset bit must never wrap back here.
        limit = 512 * 1024 * 1024
        (inbox / 'Edge.ifo').write_text(
            "StarDict's dict ifo file\nversion=3.0.0\nwordcount=1\n"
            "idxoffsetbits=64\nsametypesequence=m\n")
        edge = inbox / 'Edge.dict'
        with edge.open('wb') as data:
            data.seek(limit - 3)
            data.write(b'end')
        index = inbox / 'Edge.idx'
        index.write_bytes(b'edge\0' + struct.pack('>QI', limit - 3, 3))
        key = find('Edge.ifo')
        installed = call('import', key)['items']
        assert (dictionary_dir / installed[0]['file']).read_bytes()[12:20] == b'edge\tend'
        index.write_bytes(b'edge\0' + struct.pack('>QI', (1 << 32) + limit - 3, 3))
        call('import', key, False)
        index.write_bytes(b'edge\0' + struct.pack('>QI', limit - 3, 3))
        with edge.open('ab') as data:
            data.write(b'!')
        call('import', key, False)
        assert call('list')['items'] == installed
        print('512 MiB sparse data boundary, oversized file and 64-bit offset rejection passed')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('worker', type=Path)
    parser.add_argument('--maximum', action='store_true', help='test 500,000 StarDict index records')
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        exercise(args.worker.resolve(), Path(tmp), args.maximum)
