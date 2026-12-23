#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
read -r -a freetype <<< "$(pkg-config --cflags --libs freetype2)"
flags=(-ffunction-sections -fdata-sections)
if [[ $(uname) == Darwin ]]; then flags+=(-Wl,-dead_strip); else flags+=(-Wl,--gc-sections); fi
"${CC:-cc}" -O1 -Inative -Inative/core "${flags[@]}" \
    tests/audit_document_limits.c native/core/chapter/document.c native/core/protocol/json_util.c \
    native/core/reader/layout.c -lm -o "$work/document-limits"
"$work/document-limits"
"${CC:-cc}" -O1 -Inative -Inative/core -Inative/core/eink -Inative/core/ui "${flags[@]}" \
    tests/reader_find.c tests/text_keyboard.c tests/reader_themes.c native/reader_find.c native/reader_chrome.c native/reader_script.c \
    native/book.c native/worker.c native/epub.c native/epub_document.c native/image.c native/core/eink/draw.c native/annotations.c native/text_projection.c \
    native/core/ui/{text_input,text_keyboard,clipboard}.c \
    native/core/reader/{reader,font,fontcatalog,layout,settings,footnotes,selection,epub_hyphen}.c \
    native/core/vendor/liblinebreak/{linebreak,linebreakdata,linebreakdef}.c \
    native/core/chapter/document.c native/core/protocol/json_util.c \
    "${freetype[@]}" -lm -o "$work/reader-find"
"${CC:-cc}" -O1 -Inative -Inative/core -Inative/core/eink -Inative/core/ui "${flags[@]}" \
    tests/review_layout.c native/image.c native/core/protocol/json_util.c "${freetype[@]}" -lm -o "$work/review-layout"
"$work/review-layout"
"$work/reader-find" "${1:-.build/native-deps/LXGWWenKai-Regular.ttf}" "$work/position"
python3 - "$work/exports" <<'PY'
import json
from pathlib import Path
import sys

directory = Path(sys.argv[1])
[backup] = directory.parent.glob("position.annotations.json.bak-*")
assert len(json.loads(backup.read_bytes())["items"]) == 3
assert json.loads(backup.read_bytes())["webdavObserved"]["ids"] == ["lost"]
preview = (directory / "预览-阅读笔记-1.md").read_text()
assert "完好的笔记" in preview and "海浪" in preview and "错误" not in preview
markdown = (directory / "海岸_夜-阅读笔记-1.md").read_text()
assert (directory / "海岸_夜-阅读笔记-2.md").read_text() == markdown
assert markdown.count("### ") == 80 and markdown.index("## 序章") < markdown.index("## 歸途")
assert markdown.count("> 夜航") == 289
notes = (directory / "海岸_夜-阅读笔记-1.txt").read_text()
assert "笔记 · 1 条" in notes and "Harbour 807" in notes and "记录" not in notes
PY
if [[ -n "${KL_TEST_WORKER:-}" ]]; then
    python3 tests/webdav_annotations_replay.py "$KL_TEST_WORKER" --reader "$work/reader-find"
    python3 tests/reader_scan_replay.py "$work/reader-find" "$KL_TEST_WORKER"
fi
