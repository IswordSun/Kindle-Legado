"""Exercise feed conflicts and both refresh paths with local HTTP fixtures."""
from argparse import ArgumentParser
from pathlib import Path
from tempfile import TemporaryDirectory
import json
import subprocess

from download_limit_replay import Pages, replay
from source_replay import make_sources, request
from webdav_edits_replay import Local, server as dav_server, sync


def require(command, op, **fields):
    response = request(command, op, **fields)
    assert response["ok"], (op, response)
    return response["result"]


def subscriptions(command, server, origin, make_due):
    def call(op, **args):
        return require(command, op, **args)

    server.calls, server.throttle = [], None
    source = make_sources(origin)[0]
    rules = [dict(source, bookSourceUrl=f"{origin}/source/{n}", bookSourceName=f"站点{n}")
             for n in range(5)]
    Pages.routes["/feed"] = rules[:4]
    url = origin + "/feed"
    first = call("import_sources_url", url=url, subscribe=True)
    assert first["added"] == 4
    a, b, c, d = first["files"]
    field = dict(source=a, field="bookSourceName")
    previous = call("source_edit", **field)
    call("source_edit", **field, revision=previous["revision"], value="自定义站名")
    call("delete_sources", sources=[b])
    call("set_source_group", sources=[c], group="推荐")
    call("set_source", source=d, enabled=False)
    record, = call("update_settings")["subscriptions"]
    assert origin not in json.dumps(record)
    Pages.routes["/feed"] = [dict(r, bookSourceName=f"新版{n}") for n, r in enumerate(rules)]
    make_due()
    result = call("update_tick")
    assert (result["protected"], result["added"], result["updated"]) == (3, 1, 1), result
    assert call("source_edit", **field)["value"] == "自定义站名"
    assert call("source_view", filter="推荐")[0]["source"] == c
    saved = {r["source"]: r for r in call("source_view")}
    assert len(saved) == 4 and b not in saved and not saved[d]["enabled"] and saved[d]["name"] == "新版3"
    for op, args in (("update_tick", dict(subscription=record["id"])),
                     ("import_sources_url", dict(url=url, subscribe=True))):
        reply = call(op, **args)
        assert reply["protected"] == 3 and not reply["updated"] and not reply["added"], reply
    assert call("update_settings")["subscriptions"][0]["protected"] == 3
    assert call("import", sources=rules[1])["files"] == [b]
    assert call("update_tick", subscription=record["id"])["protected"] == 3
    assert call("source_edit", source=b, field="bookSourceName")["value"] == "站点1"
    print("Subscription: change, group, delete, disabled rule, new rule, re-subscribe, explicit restore passed")


def synced_edits(worker, root, origin):
    with dav_server() as dav:
        first = Local(root / "a", worker, dav)
        other = Local(root / "b", worker, dav)
        rules = make_sources(origin)
        Pages.routes["/shared"] = rules
        a, b = first.require("import_sources_url", url=origin + "/shared", subscribe=True)["files"]
        sync(first)
        sync(other)
        other.require("set_source_group", sources=[a], group="来自另一台")
        other.require("delete_sources", sources=[b])
        sync(other)
        sync(first)
        Pages.routes["/shared"] = [dict(rule, bookSourceName="订阅方改名") for rule in rules]
        feed, = first.require("update_settings")["subscriptions"]
        reply = first.require("update_tick", subscription=feed["id"])
        assert reply["protected"] == 2 and reply["imported"] == 0, reply
        sync(first)
        sync(other)
        for device in (first, other):
            rule, = device.require("source_view")
            assert rule["source"] == a and rule["group"] == "来自另一台", rule
        print("WebDAV: peer grouping and deletion survived feed refresh and a second sync")


def upgrade(previous, current, origin):
    spec = make_sources(origin)[1]
    rules = [dict(spec, bookSourceName=f"规则{i}", bookSourceUrl=f"{origin}/rule/{i}") for i in range(4)]
    Pages.routes["/upgrade"] = rules[:3]
    a, b, c = require(previous, "import_sources_url", url=origin + "/upgrade", subscribe=True)["files"]
    require(previous, "set_source_group", sources=[a], group="我的分组")
    require(previous, "delete_sources", sources=[b])
    require(previous, "set_source", source=c, enabled=False)
    feed, = require(previous, "update_settings")["subscriptions"]
    Pages.routes["/upgrade"] = [dict(rules[0], bookSourceName="冲突"), *rules[1:]]
    migrated = require(current, "update_tick", subscription=feed["id"])
    assert migrated["protected"] == 2 and migrated["added"] == 1 and migrated["unchanged"] == 1, migrated
    Pages.routes["/upgrade"][2] = dict(rules[2], bookSourceName="新版规则")
    reply = require(current, "update_tick", subscription=feed["id"])
    assert reply["protected"] == 2 and reply["updated"] == 1, reply
    for client in (current, previous, current):
        items = {s["source"]: s for s in require(client, "source_view")}
        assert len(items) == 3 and b not in items and items[a]["group"] == "我的分组", items
        assert not items[c]["enabled"] and items[c]["name"] == "新版规则"
        assert require(client, "update_settings")["subscriptions"][0]["id"] == feed["id"]
    print("Upgrade, rollback read and re-upgrade read passed")


def catalog(command, server, origin, run_native=None):
    def call(op, **args):
        return require(command, op, **args)

    server.calls, server.delay, server.throttle = [], 120, "/0/toc"
    spec = make_sources(origin)[0]
    limited, independent = call("import", sources=[dict(spec, bookSourceUrl=origin + "/" + name,
        bookSourceName=name) for name in ("limited", "independent")])["files"]
    # New books go to the front. Only the first and last share a source.
    books = []
    for i in (2, 1, 0):
        toc = f"{origin}/{i}/toc"
        book = call("add_book", book=dict(name=f"书{i}", author="作者",
                    source=independent if i == 1 else limited, bookUrl=toc, tocUrl=toc))
        books.insert(0, book)
    if run_native:
        run_native(*[b[k] for b in books for k in ("source", "id", "bindingId")])
        paths = [path for path, _ in server.calls]
        assert paths == ["/0/toc", "/1/toc", "/1/toc"], paths
    else:
        call("update_settings", hours=1)
        replies = [call("update_tick") for _ in books]
        assert [v.get("status") for v in replies] == ["limited", "refreshed", None], replies
        assert replies[0]["limitedSource"] == limited and 0 < replies[0]["retryAfterSeconds"] <= 120
        assert replies[-1]["limitedSkipped"] == 1 and not replies[-1]["more"]
        assert [path for path, _ in server.calls] == ["/0/toc", "/1/toc"], server.calls
        print("Scheduled refresh skipped the limited book and refreshed the independent book")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument("--previous-worker", type=Path, help="Use a previous build to create and reopen a subscription")
    parser.add_argument("--catalog", type=Path, help="Native catalog_limit harness on Linux")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp, replay() as (http, origin):
        state = Path(tmp) / "feeds"

        def due():
            path = state / "kindle-updates.json"
            settings = json.loads(path.read_text())
            settings["subscriptions"][0]["checked"] = 0
            path.write_text(json.dumps(settings))

        subscriptions([args.worker, state], http, origin, due)
        # Simulate an older installation with a full-feed checksum only.
        for baseline in state.glob("kindle-feed-*.json"):
            baseline.unlink()
        due()
        migrated = require([args.worker, state], "update_tick")
        assert migrated["protected"] == 3 and migrated["unchanged"] == 2, migrated
        print("Old subscription adopted only identical rules")
        synced_edits(args.worker.resolve(), Path(tmp), origin)
        if args.previous_worker:
            shared = Path(tmp) / "upgrade"
            upgrade([args.previous_worker, shared], [args.worker, shared], origin)
        catalog([args.worker, Path(tmp) / "scheduled"], http, origin)
        if args.catalog:
            cmd = [args.worker, Path(tmp) / "manual"]
            catalog(cmd, http, origin, lambda *items: subprocess.run([args.catalog, *cmd, *items], check=True))
