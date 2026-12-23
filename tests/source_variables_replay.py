"""Exercise named, default and legacy source variables in separate workers."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
from tempfile import TemporaryDirectory

from script_cache_replay import detail, replay
from source_replay import request


def source(origin, label):
    base = f"{origin}/{label}"
    search = f"""@js:(function() {{
        if (source.put('selection', {json.dumps(label)}) !== {json.dumps(label)}) throw Error('source.put failed');
        source.putVariable('default ' + {json.dumps(label)});
        source.setVariable('legacy', 'legacy ' + {json.dumps(label)});
        cache.put('selection', 'cache value');
        return {json.dumps(base + '/search')};
    }})()"""
    info = """@js:(function() {
        const action = JSON.parse(result).action;
        if (action === 'named') {
            source.put('__default', 'literal key');
            source.put('', 'empty key');
            source.putVariable('legacy', 'updated');
        }
        if (action.startsWith('parallel-')) source.put(action, 'saved');
        if (action === 'delete-cache') cache.delete('selection');
        if (action === 'clear') {
            source.putVariable(null);
            source.setVariable('legacy', null);
        }
        if (action === 'capacity') {
            const text = 'a'.repeat(60000);
            return JSON.stringify(Array.from({length: 5}, (_, i) => source.put('bulk' + i, text).length));
        }
        return JSON.stringify({
            selection: source.get('selection'), value: source.getVariable(),
            legacy: source.getVariable('legacy'), fromBook: book.getVariable('legacy'),
            cache: cache.get('selection') ?? null, literalKey: source.get('__default'), emptyKey: source.get(''),
            first: source.get('parallel-first'), second: source.get('parallel-second'),
        });
    })()"""
    return {
        "bookSourceName": label,
        "bookSourceUrl": base,
        "bookSourceType": 0,
        "searchUrl": search,
        "ruleSearch": {"bookList": "$.items", "name": "$.title", "bookUrl": "$.url"},
        "ruleBookInfo": {"name": "$.title", "tocUrl": "$.toc", "intro": info},
        "ruleToc": {
            "chapterList": "$.chapters", "chapterUrl": "$.url",
            "chapterName": "@js:JSON.parse(result).name + ' ' + book.getVariable('legacy')",
        },
        "ruleContent": {"content": "@js:JSON.parse(result).title + '：' + source.get('selection') + ' 正文。'"},
    }


def check(call, origin, *, capacity=False):
    alpha, beta = call("import", sources=[source(origin, label) for label in ("alpha", "beta")])["files"]
    initial = call("search", source=alpha, key="变量", page=1)
    assert len(initial) == 1, initial
    state = detail(call, origin, alpha, "book")
    assert (state["selection"], state["value"], state["legacy"], state["fromBook"], state["cache"]) == (
        "alpha", "default alpha", "legacy alpha", "legacy alpha", "cache value"), state
    other = detail(call, origin, beta, "book", "beta")
    assert (other["selection"], other["value"], other["legacy"], other["cache"]) == ("", "", "", None), other
    state = detail(call, origin, alpha, "named")
    assert (state["value"], state["legacy"], state["fromBook"], state["literalKey"], state["emptyKey"]) == (
        "default alpha", "updated", "updated", "literal key", "empty key"), state
    chapters = call("toc", source=alpha, url=f"{origin}/alpha/toc")
    assert [item["name"] for item in chapters] == ["缓存数据 updated"], chapters
    assert "alpha 正文" in call("content", source=alpha, url=chapters[0]["url"])["body"]

    with ThreadPoolExecutor(max_workers=2) as pool:
        results = [pool.submit(detail, call, origin, alpha, "parallel-" + name) for name in ("first", "second")]
        for item in results:
            item.result()
    if capacity:
        assert detail(call, origin, alpha, "capacity") == [60000, 60000, 60000, 60000, 0]
    state = detail(call, origin, alpha, "delete-cache")
    assert (state["selection"], state["first"], state["second"], state["cache"]) == ("alpha", "saved", "saved", None), state

    revision = source(origin, "alpha")
    revision["bookSourceName"] = "同一书源的新版"
    assert call("import", sources=revision)["files"] == [alpha]
    assert detail(call, origin, alpha, "read")["value"] == "default alpha"
    cleared = detail(call, origin, alpha, "clear")
    assert (cleared["value"], cleared["legacy"], cleared["literalKey"], cleared["emptyKey"]) == (
        "", "", "literal key", "empty key"), cleared
    call("search", source=alpha, key="变量", page=1)
    return alpha


def check_restart(call, origin, alpha):
    state = detail(call, origin, alpha, "read")
    assert (state["selection"], state["value"], state["legacy"], state["literalKey"], state["first"]) == (
        "alpha", "default alpha", "legacy alpha", "literal key", "saved"), state


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="kindle-source-vars-") as tmp, replay() as port:
        root = Path(tmp)
        origin = f"http://127.0.0.1:{port}"

        def call(op, *, session=root / "memory", **fields):
            command = ["env", f"KL_SOURCE_CACHE={root / 'private'}", f"KL_SOURCE_MEMORY={session}",
                       str(args.worker.resolve()), str(root / "library")]
            result = request(command, op, **fields)
            assert result["ok"], (op, result)
            return result["result"]

        alpha = check(call, origin, capacity=True)
        assert not list((root / "library").rglob("variables-*.json"))
        files = list((root / "private").glob("variables-*.json"))
        assert len(files) == 1 and files[0].stat().st_mode & 0o777 == 0o600, files
        check_restart(lambda op, **fields: call(op, session=root / "fresh-memory", **fields), origin, alpha)
        print("named/default/legacy source variables, same-source updates, concurrent writes, isolation and restart passed")


if __name__ == "__main__":
    main()
