"""Exercise folder moves and group pins through the background WebDAV path."""

import argparse
from pathlib import Path
from tempfile import TemporaryDirectory

from source_replay import request
from webdav_annotations_replay import server
from webdav_edits_replay import Local, ref, sync
from webdav_replay import ONLINE


def edit(device, action, **fields):
    return device.require("shelf_edit", edit=dict(action=action, **fields))


def verify(device, expected, pins=()):
    view = device.require("shelf_view")
    actual = {g["name"]: ({r["name"] for r in view["books"] if r["groupMask"] & (1 << i)}, g["pinned"])
              for i, g in enumerate(view["groups"])}
    assert actual == expected, actual
    assert {row["name"] for row in view["books"] if row["pinned"]} == set(pins)
    assert len(view["books"]) == 3
    return {r["name"]: ref(r) for r in view["books"]}


def roundtrip(a, b, http):
    for n in ("A", "B", "C"):
        a.require("add_book", book=dict(ONLINE, name=n, bookUrl=ONLINE["bookUrl"] + n, tocUrl=ONLINE["tocUrl"] + n))
    books = verify(a, {})
    pair = [books["A"], books["B"]]
    if isinstance(a, Local):
        stale = [books["A"], dict(books["B"], binding="0" * 32)]
        assert not request(a.worker, "shelf_edit", edit=dict(action="create", name="中断", books=stale))["ok"]
        verify(a, {})
    first = edit(a, "create", name="旅行", books=pair)["movedTo"]
    verify(a, {"旅行": ({"A", "B"}, False)})
    edit(a, "set_pinned", pinned=True, books=[books["C"]])
    sync(a)
    assert sync(b)["changed"]
    peer = verify(b, {"旅行": ({"A", "B"}, False)}, ["C"])
    edit(b, "set_group_pinned", group=first, pinned=True)
    sync(b)
    assert sync(a)["changed"]
    verify(a, {"旅行": ({"A", "B"}, True)}, ["C"])
    edit(a, "rename", group=first, name="随笔")
    second = edit(b, "create", name="纪实", books=[peer["B"]])["movedTo"]
    sync(a)
    sync(b)
    sync(a)
    for device in a, b:
        verify(device, {"随笔": ({"A"}, True), "纪实": ({"B"}, False)}, ["C"])
    edit(a, "move_to_group", group=first, books=[books["B"]])
    edit(a, "set_group_pinned", group=first, pinned=False)
    sync(a)
    assert sync(b)["changed"]
    verify(b, {"随笔": ({"A", "B"}, False), "纪实": (set(), False)}, ["C"])
    edit(b, "move_to_group", group=None, books=[peer["A"]])
    edit(b, "delete", group=second)
    sync(b)
    sync(a)
    verify(a, {"随笔": ({"B"}, False)}, ["C"])
    edit(a, "delete", group=first)
    sync(a)
    sync(b)
    sync(a)
    for device in a, b:
        verify(device, {}, ["C"])
    print("Group creation, move, independent pin, unpin, rename, return and delete passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=lambda path: Path(path).resolve())
    args = parser.parse_args()
    with TemporaryDirectory() as tmp, server() as http:
        roundtrip(Local(Path(tmp) / "a", args.worker, http), Local(Path(tmp) / "b", args.worker, http), http)
