"""Exercise large distinct illustrations sharing a chapter with a small bitmap."""
import argparse
from base64 import b64encode
import json
import os
from pathlib import Path
from struct import pack
import subprocess
import sys
from tempfile import TemporaryDirectory
from zlib import compress, crc32

from shared_illustrations_replay import prepare_shared
from source_illustrations_replay import art_server, document_id, original_text, preview, run


def png(gray, width=800, height=900, alpha=255, *, stripes=False):
    def chunk(tag, data):
        return pack(">I", len(data)) + tag + data + pack(">I", crc32(tag + data))
    header = pack(">IIBBBBB", width, height, 8, 4, 0, 0, 0)
    pixels = bytes([gray, alpha]) * width
    if stripes:
        pixels = bytes([0, 255, 255, 255]) * (width // 2)
    row = b"\0" + pixels
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", compress(row * height))
            + chunk(b"IEND", b""))


def maps(server, count):
    server.images["/art/panel.png"] = png(30)
    tail = server.routes["/art/part/tail"]
    for i in range(2, count + 1):
        name = f"map-{i}.png"
        server.images["/art/" + name] = png(30 * i)
        if i <= 3:
            tail = tail.replace("../panel.png", "../" + name, 1)
        else:
            tail = tail.replace("</article>", f'<p>第{i}座灯塔。</p><img src="../{name}"></article>')
    server.routes["/art/part/tail"] = tail


def replay(worker, reader, font, root):
    with art_server() as (server, origin):
        book, key, ref = prepare_shared(worker, server, origin)
        (root / "book.json").write_text(json.dumps(book))
        tail = server.routes["/art/part/tail"]
        for count in (3, 7):
            server.routes["/art/part/tail"] = tail
            maps(server, count)
            chapter = run(worker, "content", **key, refresh=True, accept_image_refs=True)
            assert len(chapter["chapterImages"]) == count + 1
            assert not run(worker, "shelf_details", **ref, full_art=True).get("missingImages")
            assert len(chapter["footnotes"]["references"]) == 1
            assert "〔插图〕" not in original_text(chapter)
            preview(reader, font, root, worker, images=count + 1, planes=count + 1)
            print(f"All {count + 1} placements rendered, including the small bitmap")
    assert run(worker, "content", **key, cached_read=True, accept_image_refs=True) == chapter
    before = json.loads((root / "position.json").read_bytes())
    first = preview(reader, font, root, worker, images=8, planes=8)
    assert first == preview(reader, font, root, worker, images=8, planes=8)
    after = json.loads((root / "position.json").read_bytes())
    assert before["document"] == after["document"] == document_id(original_text(chapter))
    assert before["offset"] == after["offset"]
    print("Two offline opens preserved the original text, footnote, position and first page")


def check_pixels(root):
    repo = Path(__file__).resolve().parents[1]
    probe = root / "chapter-images"
    linker = "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections"
    subprocess.run([os.environ.get("CC", "cc"), "-O2", "-ffunction-sections", "-fdata-sections",
                    linker, "-Inative", "-Inative/core", "tests/chapter_images.c", "native/chapter_images.c",
                    "native/image.c", "native/text_projection.c", "native/book.c", "native/core/reader/layout.c",
                    "native/core/reader/epub_hyphen.c", "native/core/vendor/liblinebreak/linebreak.c",
                    "native/core/vendor/liblinebreak/linebreakdata.c", "native/core/vendor/liblinebreak/linebreakdef.c",
                    "native/core/protocol/json_util.c", "-lm", "-o", probe], check=True, cwd=repo)

    def inspect(*items):
        label = "〔插图〕"
        step = len(label.encode()) + 1
        result = dict(body="\n".join([label] * len(items)), chapterImages=[])
        for i, data in enumerate(items):
            slot = dict(start=i * step, end=(i + 1) * step - 1)
            if isinstance(data, int):
                slot["reuse"] = data
            else:
                slot["base64"] = b64encode(data).decode()
            result["chapterImages"].append(slot)
        reply = json.dumps(dict(result=result), ensure_ascii=False).encode()
        lines = subprocess.check_output([probe], input=reply).splitlines()
        return [tuple(map(int, line.split())) for line in lines]

    large = [png(20 * i, 1024, 1024) for i in range(1, 9)]
    eight = inspect(*large)
    assert len(eight) == 8 and len({item[1] for item in eight}) == 8
    for i, item in enumerate(eight, 1):
        assert item[2:] == (1024, 1024, 512, 512, 20 * i, 20 * i)
    # One-pixel black/white lines should still contribute equally after
    # scaling. Picking the nearest pixel would make the whole image solid.
    stripes = inspect(png(0, 1024, 1024, stripes=True), *large[1:])
    assert stripes[0][2:] == (1024, 1024, 512, 512, 128, 128)
    small = png(0, 64, 128, 127)
    tall = png(192, 256, 4096)
    mixed = inspect(large[0], tall, small, 1, 0, png(0, 3000, 300, 0))
    assert len(mixed) == 6 and len({item[1] for item in mixed}) == 4
    assert mixed[1][1:] == mixed[3][1:] and mixed[0][1:] == mixed[4][1:]
    assert mixed[2][2:] == (64, 128, 64, 128, 128, 128)
    assert mixed[-1][-2:] == (255, 255)
    for _, _, sw, sh, w, h, _, _ in mixed:
        assert abs(sw * h - sh * w) <= max(sw, sh)
    broken = png(33)[:50]
    limit = inspect(broken, 0, png(55, 1025, 1024), 2, large[1], 4, 6, -1)
    assert len(limit) == 2 and limit[0][1:] == limit[1][1:]
    assert limit[0][2:] == (1024, 1024, 1024, 1024, 40, 40)
    print("Eight full-size maps fit in 2097152 pixels. Alpha, fine lines, aspect, reuse and invalid images passed")
    print("All image placements fit on nine screen profiles in portrait and landscape")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument("--reader", required=True, type=Path)
    parser.add_argument("--font", required=True, type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kl-multi-art-") as folder:
        root = Path(folder)
        check_pixels(root)
        os.environ.update(KL_SOURCE_CACHE=str(root / "cache"), KL_SOURCE_SESSION=str(root / "session"))
        replay([args.worker.resolve(), root / "state"], args.reader, args.font, root)
